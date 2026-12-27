#include "pipeline/EncoderGroup.h"

#include <exception>
#include <utility>

#include "util/log/Logger.h"

EncoderGroup::EncoderGroup(std::vector<std::unique_ptr<IEncoder>> encoders)
    : _encoders(std::move(encoders))
    , _generation(0)
    , _assigned(_encoders.size(), nullptr)
    , _outputs(nullptr)
    , _pending(0)
    , _failed(false)
    , _stopping(false)
    , _stopped(false) {
    _threads.reserve(_encoders.size());
    for (size_t channel = 0; channel < _encoders.size(); ++channel) {
        _threads.emplace_back([this, channel]() {
            runWorker(channel);
        });
    }
}

EncoderGroup::~EncoderGroup() {
    stop();
}

size_t EncoderGroup::get_channel_count() const {
    return _encoders.size();
}

bool EncoderGroup::encodeSet(const std::vector<encode_job>& jobs, std::vector<std::vector<encoded_packet>>& outputs) {
    outputs.assign(_encoders.size(), {});
    if (_stopped) {
        return false;
    }
    // P3: the channel of a job is an index into the encoders. checked for every job before any is handed out
    std::vector<const encode_job*> assigned(_encoders.size(), nullptr);
    for (const encode_job& job : jobs) {
        if (job.channel >= assigned.size() || assigned[job.channel] != nullptr) {
            LOG_ERROR(encode, prot, "set refused reason=bad_channel channel={} tick={}", job.channel, job.tick);
            return false;
        }
        assigned[job.channel] = &job;
    }
    if (jobs.empty()) {
        return true;
    }

    std::unique_lock<std::mutex> lock(_mutex);
    _assigned = std::move(assigned);
    _outputs = &outputs;
    _pending = jobs.size();
    _failed = false;
    _generation += 1;
    _workReady.notify_all();
    // join: the jobs and the outputs belong to the caller, so nothing of this set may still run on return
    _workDone.wait(lock, [this]() {
        return _pending == 0;
    });
    _outputs = nullptr;
    return !_failed;
}

void EncoderGroup::stop() {
    if (_stopped) {
        return;
    }
    _stopped = true;
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        _stopping = true;
    }
    _workReady.notify_all();
    for (std::thread& thread : _threads) {
        if (thread.joinable()) {
            thread.join();
        }
    }
}

bool EncoderGroup::flush(size_t channel, std::vector<encoded_packet>& output) {
    // before stop() the encoder belongs to its thread
    if (!_stopped || channel >= _encoders.size()) {
        return false;
    }
    return _encoders[channel]->flush(output);
}

void EncoderGroup::closeAll() {
    if (!_stopped) {
        return;
    }
    for (const std::unique_ptr<IEncoder>& encoder : _encoders) {
        encoder->close();
    }
}

void EncoderGroup::runWorker(size_t channel) {
    uint64_t seen = 0;
    for (;;) {
        const encode_job* job = nullptr;
        std::vector<encoded_packet>* output = nullptr;
        {
            std::unique_lock<std::mutex> lock(_mutex);
            _workReady.wait(lock, [this, seen]() {
                return _stopping || _generation != seen;
            });
            if (_stopping) {
                return;
            }
            seen = _generation;
            job = _assigned[channel];
            if (job == nullptr) {
                continue;  // this set has no picture of this channel
            }
            output = &(*_outputs)[channel];
        }

        // outside the lock: the other channels encode at the same time. the job and the output
        // entry are touched by this thread only until the count below reaches the caller
        bool ok = false;
        try {
            ok = _encoders[channel]->encode(job->picture, job->tick, job->forceKeyframe, *output);
            if (!ok) {
                LOG_ERROR(encode, sys, "encode failed channel={} tick={}", channel, job->tick);
            }
        } catch (const std::exception& error) {
            // an exception must not leave the thread: it becomes a failed set
            LOG_ERROR(encode, sys, "encode failed channel={} tick={} reason={}", channel, job->tick, error.what());
        } catch (...) {
            LOG_ERROR(encode, sys, "encode failed channel={} tick={} reason=unknown_exception", channel, job->tick);
        }

        const std::lock_guard<std::mutex> lock(_mutex);
        if (!ok) {
            _failed = true;
        }
        _pending -= 1;
        if (_pending == 0) {
            _workDone.notify_one();
        }
    }
}
