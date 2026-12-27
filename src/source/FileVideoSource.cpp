#include "source/FileVideoSource.h"

#include "util/log/Logger.h"

namespace {

ffmpeg_reader_config makeReaderConfig(const file_video_config& config) {
    ffmpeg_reader_config reader;
    reader.url = config.path;
    reader.decoderThreads = config.decoderThreads;
    reader.idleBufferLimit = config.idleBufferLimit;
    return reader;
}

}  // namespace

FileVideoSource::FileVideoSource(const file_video_config& config)
    : _config(config)
    , _reader(makeReaderConfig(config))
    , _loopTotal(0)
    , _deliveredSinceRewind(false) {
}

const char* FileVideoSource::get_name() const {
    return "file_video";
}

bool FileVideoSource::open() {
    _loopTotal = 0;
    _deliveredSinceRewind = false;
    return _reader.open();
}

std::optional<video_source_info> FileVideoSource::get_info() const {
    return _reader.get_info();
}

video_read_result FileVideoSource::read() {
    video_read_result result = _reader.read();
    if (result.status == video_read_status::ok) {
        _deliveredSinceRewind = true;
        return result;
    }
    if (result.status != video_read_status::end_of_stream || !_config.loop) {
        return result;
    }
    // a file without a single picture would spin here forever
    if (!_deliveredSinceRewind) {
        LOG_ERROR(capture, prot, "loop stopped reason=no_picture_in_file path={}", _config.path);
        return result;
    }
    if (!_reader.rewind()) {
        return result;
    }
    _loopTotal += 1;
    _deliveredSinceRewind = false;
    LOG_INFO(capture, life, "file restarted path={} loops={}", _config.path, _loopTotal);
    result = _reader.read();
    if (result.status == video_read_status::ok) {
        _deliveredSinceRewind = true;
    }
    return result;
}

void FileVideoSource::close() {
    _reader.close();
}

uint64_t FileVideoSource::get_loop_total() const {
    return _loopTotal;
}

buffer_pool_stats FileVideoSource::get_buffer_stats() const {
    return _reader.get_buffer_stats();
}
