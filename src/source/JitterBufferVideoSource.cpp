#include "source/JitterBufferVideoSource.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include "util/log/Logger.h"

namespace {

// how long read() waits for a picture before it answers "retry". the caller looks at its stop
// request between two calls, so this bounds how long a stop waits for an empty buffer.
// implementation value, not from the assignment
constexpr std::chrono::milliseconds READ_WAIT(20);
// pause after the inner source asked to be called again, so that a source without a connection
// is not asked in a tight loop. implementation value
constexpr std::chrono::milliseconds RETRY_PAUSE(5);

// refills are logged at most this often. implementation value
constexpr std::chrono::seconds REFILL_LOG_STEP(1);

bool isFinal(video_read_status status) {
    return status == video_read_status::end_of_stream || status == video_read_status::failed;
}

}  // namespace

JitterBufferVideoSource::JitterBufferVideoSource(std::unique_ptr<IVideoSource> inner, size_t depth)
    : _inner(std::move(inner))
    , _depth(std::max<size_t>(depth, 1))
    , _filling(true)
    , _refillTotal(0)
    , _stopRequested(false) {
}

JitterBufferVideoSource::~JitterBufferVideoSource() {
    try {
        close();
    } catch (...) {
        reportDestructorFailure("JitterBufferVideoSource");
    }
}

const char* JitterBufferVideoSource::get_name() const {
    return _inner->get_name();
}

bool JitterBufferVideoSource::is_live() const {
    return _inner->is_live();
}

bool JitterBufferVideoSource::open() {
    close();
    if (!_inner->open()) {
        return false;
    }
    _info = _inner->get_info();
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        _queue.clear();
        _final.reset();
        _filling = true;
        _refillTotal = 0;
    }
    _lastRefillLog = std::chrono::steady_clock::time_point{};
    _stopRequested.store(false);
    _thread = std::thread([this]() {
        run();
    });
    LOG_INFO(capture, life, "jitter buffer started source={} depth={}", _inner->get_name(), _depth);
    return true;
}

std::optional<video_source_info> JitterBufferVideoSource::get_info() const {
    return _info;
}

video_read_result JitterBufferVideoSource::read() {
    if (!_thread.joinable()) {
        // not open: nothing will ever fill the queue, so there is nothing to wait for
        return video_read_result{};
    }
    video_read_result result;
    uint64_t refillTotal = 0;
    {
        std::unique_lock<std::mutex> lock(_mutex);
        if (!_filling && _queue.empty() && !_final.has_value()) {
            // ran empty: one picture would be handed out at once and the next late one would cost
            // a tick again. the depth is gathered first
            _filling = true;
            _refillTotal += 1;
            refillTotal = _refillTotal;
        }
        _changed.wait_for(lock, READ_WAIT, [this]() {
            return (!_filling && !_queue.empty()) || _final.has_value() || _stopRequested.load();
        });
        bool taken = false;
        if (!_queue.empty() && (!_filling || _final.has_value())) {
            result = std::move(_queue.front());
            _queue.pop_front();
            taken = true;
        } else if (_final.has_value()) {
            result = *_final;
        } else {
            result.status = video_read_status::retry;
        }
        if (taken) {
            // room for the reading thread
            _changed.notify_all();
        }
    }
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    if (refillTotal > 0 && now - _lastRefillLog >= REFILL_LOG_STEP) {
        // the ticks until the depth is held again have no frame of this channel. the total tells how
        // many refills a line stands for: a run that waits for its start reads the buffer empty at once
        _lastRefillLog = now;
        LOG_WARN(capture, stat, "jitter buffer empty source={} depth={} refill_total={}", _inner->get_name(), _depth,
                 refillTotal);
    }
    return result;
}

void JitterBufferVideoSource::close() {
    if (_thread.joinable()) {
        _stopRequested.store(true);
        {
            // taken so that the thread between its check and its wait cannot miss the wake-up
            const std::lock_guard<std::mutex> lock(_mutex);
        }
        _changed.notify_all();
        _thread.join();
        _inner->close();
        const std::lock_guard<std::mutex> lock(_mutex);
        LOG_INFO(capture, life, "jitter buffer stopped source={} refill_total={}", _inner->get_name(), _refillTotal);
    }
    const std::lock_guard<std::mutex> lock(_mutex);
    _queue.clear();
    _final.reset();
    _filling = true;
    _info.reset();
}

uint64_t JitterBufferVideoSource::get_refillTotal() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _refillTotal;
}

void JitterBufferVideoSource::run() {
    while (!_stopRequested.load()) {
        {
            // room first, then the read: a picture is never taken from the source without a place for it
            std::unique_lock<std::mutex> lock(_mutex);
            _changed.wait(lock, [this]() {
                return _queue.size() <= _depth || _stopRequested.load();
            });
        }
        if (_stopRequested.load()) {
            break;
        }
        video_read_result result = _inner->read();
        if (result.status == video_read_status::retry) {
            std::this_thread::sleep_for(RETRY_PAUSE);
            continue;
        }
        const bool last = isFinal(result.status);
        {
            const std::lock_guard<std::mutex> lock(_mutex);
            if (last) {
                // kept apart from the queue: it is answered again and again, after the pictures before it
                _final = std::move(result);
            } else {
                _queue.push_back(std::move(result));
                if (_filling && _queue.size() >= _depth) {
                    _filling = false;
                }
            }
        }
        _changed.notify_all();
        if (last) {
            break;
        }
    }
}
