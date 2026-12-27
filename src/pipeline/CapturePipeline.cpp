#include "pipeline/CapturePipeline.h"

#include <exception>
#include <utility>

#include "model/CaptureLimits.h"
#include "util/log/Logger.h"

CapturePipeline::CapturePipeline(const pipeline_config& config, std::vector<std::unique_ptr<IVideoSource>> sources,
                                 encoder_factory_t encoderFactory)
    : _sources(std::move(sources))
    , _channelCount(_sources.size())
    , _hasEncoderFactory(static_cast<bool>(encoderFactory))
    , _context(config, _sources.size())
    , _encodeStage(_context, std::move(encoderFactory))
    , _storeStage(_context)
    , _activeCaptures(0)
    , _started(false) {
}

CapturePipeline::~CapturePipeline() {
    requestStop();
    for (std::thread& thread : _threads) {
        if (thread.joinable()) {
            thread.join();
        }
    }
}

bool CapturePipeline::start() {
    const pipeline_config& config = _context.get_config();
    if (_started) {
        LOG_ERROR(app, cfg, "pipeline start refused reason=already_started");
        return false;
    }
    if (!isValidChannelCount(_channelCount) || !isValidCaptureFps(config.fps)) {
        LOG_ERROR(app, cfg, "pipeline start refused reason=out_of_range channels={} fps={}", _channelCount, config.fps);
        return false;
    }
    if (config.frameQueueCapacity < _channelCount || config.packetQueueCapacity == 0 || config.segmentSeconds == 0 ||
        config.outputRoot.empty() || !_hasEncoderFactory) {
        LOG_ERROR(app, cfg, "pipeline start refused reason=bad_config frame_queue={} packet_queue={} segment_s={}",
                  config.frameQueueCapacity, config.packetQueueCapacity, config.segmentSeconds);
        return false;
    }
    for (const std::unique_ptr<IVideoSource>& source : _sources) {
        if (source == nullptr) {
            LOG_ERROR(app, cfg, "pipeline start refused reason=missing_source");
            return false;
        }
    }

    _context.prepare();
    _captureStages.reserve(_channelCount);
    for (size_t channel = 0; channel < _channelCount; ++channel) {
        _captureStages.emplace_back(_context, channel, *_sources[channel]);
    }

    const size_t threadCount = _channelCount + 2;
    _promises.resize(threadCount);
    _futures.reserve(threadCount);
    for (std::promise<void>& promise : _promises) {
        _futures.push_back(promise.get_future());
    }
    _activeCaptures.store(_channelCount);
    _started = true;

    _threads.reserve(threadCount);
    for (size_t channel = 0; channel < _channelCount; ++channel) {
        _threads.emplace_back([this, channel]() {
            runStage(_promises[channel], "capture", [this, channel]() {
                _captureStages[channel].run();
            });
            onCaptureEnded();
        });
    }
    _threads.emplace_back([this]() {
        runStage(_promises[_channelCount], "encode", [this]() {
            _encodeStage.run();
        });
        // whatever ended the encode stage, the store stage must see the end of its input
        _context.get_packet_queue().close();
    });
    _threads.emplace_back([this]() {
        runStage(_promises[_channelCount + 1], "store", [this]() {
            _storeStage.run();
        });
        // whatever ended the store stage, the encode stage must not wait for it any longer
        _context.markStoreEnded();
    });
    LOG_INFO(app, life, "pipeline started channels={} fps={} segment_s={} cut_mode={}", _channelCount, config.fps,
             config.segmentSeconds, toText(config.cutMode));
    return true;
}

void CapturePipeline::requestStop() {
    _context.requestStop();
}

pipeline_result CapturePipeline::wait() {
    pipeline_result result;
    if (!_started) {
        result.error = "not started";
        return result;
    }
    for (std::thread& thread : _threads) {
        if (thread.joinable()) {
            thread.join();
        }
    }
    result.ok = true;
    for (std::future<void>& future : _futures) {
        if (!future.valid()) {
            continue;
        }
        try {
            future.get();
        } catch (const std::exception& error) {
            if (result.ok) {
                result.ok = false;
                result.error = error.what();
            }
        } catch (...) {
            if (result.ok) {
                result.ok = false;
                result.error = "unknown exception";
            }
        }
    }
    LOG_INFO(app, life, "pipeline ended ok={} error={}", result.ok, result.error.empty() ? "none" : result.error);
    return result;
}

pipeline_status CapturePipeline::get_status() const {
    return _context.get_status();
}

std::chrono::nanoseconds CapturePipeline::takePeriodWorstOffset() {
    return _context.takePeriodWorstOffset();
}

template <typename Body>
void CapturePipeline::runStage(std::promise<void>& done, const char* name, Body body) {
    try {
        body();
        done.set_value();
    } catch (const std::exception& error) {
        LOG_ERROR(app, sys, "stage failed stage={} reason={}", name, error.what());
        done.set_exception(std::current_exception());
        _context.requestStop();
    } catch (...) {
        LOG_ERROR(app, sys, "stage failed stage={} reason=unknown_exception", name);
        done.set_exception(std::current_exception());
        _context.requestStop();
    }
}

void CapturePipeline::onCaptureEnded() {
    if (_activeCaptures.fetch_sub(1) == 1) {
        // the last capture thread is gone: the encode stage may finish what is queued and end
        _context.get_frame_queue().close();
    }
}
