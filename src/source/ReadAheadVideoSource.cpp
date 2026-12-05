#include "source/ReadAheadVideoSource.h"

#include <algorithm>
#include <utility>

#include "util/log/Logger.h"

namespace {

bool isFinal(video_read_status status) {
    return status == video_read_status::end_of_stream || status == video_read_status::failed;
}

}  // namespace

ReadAheadVideoSource::ReadAheadVideoSource(std::unique_ptr<IVideoSource> inner, size_t capacity)
    : _inner(std::move(inner))
    , _capacity(std::max<size_t>(capacity, 1))
    , _highWater(0)
    , _stopRequested(false) {
}

ReadAheadVideoSource::~ReadAheadVideoSource() {
    try {
        close();
    } catch (...) {
        reportDestructorFailure("ReadAheadVideoSource");
    }
}

const char* ReadAheadVideoSource::get_name() const {
    return _inner->get_name();
}

bool ReadAheadVideoSource::is_live() const {
    return _inner->is_live();
}

bool ReadAheadVideoSource::open() {
    close();
    if (!_inner->open()) {
        return false;
    }
    _info = _inner->get_info();
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        _queue.clear();
        _final.reset();
        _highWater = 0;
    }
    _stopRequested.store(false);
    _thread = std::thread([this]() {
        run();
    });
    LOG_INFO(capture, life, "read ahead started source={} capacity={}", _inner->get_name(), _capacity);
    return true;
}

std::optional<video_source_info> ReadAheadVideoSource::get_info() const {
    return _info;
}

video_read_result ReadAheadVideoSource::read() {
    if (!_thread.joinable()) {
        // not open: nothing will ever fill the queue, so there is nothing to wait for
        return video_read_result{};
    }
    std::unique_lock<std::mutex> lock(_mutex);
    _filled.wait(lock, [this]() {
        return !_queue.empty() || _final.has_value() || _stopRequested.load();
    });
    if (!_queue.empty()) {
        video_read_result result = std::move(_queue.front());
        _queue.pop_front();
        lock.unlock();
        _taken.notify_one();
        return result;
    }
    if (_final.has_value()) {
        return *_final;
    }
    // closed, or never opened
    return video_read_result{};
}

void ReadAheadVideoSource::close() {
    if (_thread.joinable()) {
        _stopRequested.store(true);
        {
            // taken so that the thread between its check and its wait cannot miss the wake-up
            const std::lock_guard<std::mutex> lock(_mutex);
        }
        _taken.notify_all();
        _filled.notify_all();
        _thread.join();
        _inner->close();
    }
    const std::lock_guard<std::mutex> lock(_mutex);
    _queue.clear();
    _final.reset();
    _info.reset();
}

size_t ReadAheadVideoSource::get_high_water() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _highWater;
}

void ReadAheadVideoSource::run() {
    while (!_stopRequested.load()) {
        {
            // room first, then the read: a picture is never decoded without a place to put it
            std::unique_lock<std::mutex> lock(_mutex);
            _taken.wait(lock, [this]() {
                return _queue.size() < _capacity || _stopRequested.load();
            });
        }
        if (_stopRequested.load()) {
            break;
        }
        video_read_result result = _inner->read();
        const bool last = isFinal(result.status);
        {
            const std::lock_guard<std::mutex> lock(_mutex);
            if (last) {
                // kept apart from the queue: it is answered again and again, after the pictures before it
                _final = std::move(result);
            } else {
                _queue.push_back(std::move(result));
                _highWater = std::max(_highWater, _queue.size());
            }
        }
        _filled.notify_one();
        if (last) {
            break;
        }
    }
}
