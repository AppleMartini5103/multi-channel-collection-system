#include "sensor/SensorCollector.h"

#include <utility>

#include "model/CollectorStatus.h"
#include "storage/SensorFileWriter.h"
#include "util/log/Logger.h"

SensorCollector::SensorCollector(const sensor_collector_config& config, std::unique_ptr<ISensorSource> source,
                                 sensor_session_provider_t sessionProvider)
    : _config(config)
    , _source(std::move(source))
    , _sessionProvider(std::move(sessionProvider))
    , _stopRequested(false) {
}

SensorCollector::~SensorCollector() {
    stop();
}

bool SensorCollector::start() {
    if (_thread.joinable()) {
        return false;
    }
    if (_source == nullptr || !_sessionProvider || _config.period.count() <= 0 || _config.segmentSeconds == 0) {
        LOG_ERROR(sensor, cfg, "sensor collector refused reason=bad_configuration");
        return false;
    }
    if (!_source->open()) {
        return false;
    }
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        _stopRequested = false;
    }
    _thread = std::thread([this]() {
        run();
    });
    LOG_INFO(sensor, life, "sensor collector started source={} period_ms={}", _source->get_name(),
             _config.period.count());
    return true;
}

void SensorCollector::stop() {
    if (!_thread.joinable()) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        _stopRequested = true;
    }
    _wake.notify_all();
    _thread.join();
    _source->close();
    const sensor_collector_stats stats = get_stats();
    LOG_INFO(sensor, life, "sensor collector stopped read_total={} written_total={} write_failures={} unsaved_total={}",
             stats.readTotal, stats.writtenTotal, stats.writeFailureTotal, stats.unsavedTotal);
}

std::optional<sensor_sample> SensorCollector::get_latest() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _latest;
}

sensor_collector_stats SensorCollector::get_stats() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _stats;
}

std::vector<std::string> SensorCollector::get_closed_files() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _closedFiles;
}

void SensorCollector::run() {
    std::unique_ptr<SensorFileWriter> writer;
    std::string sessionFolder;
    std::vector<std::string> closed;
    std::chrono::steady_clock::time_point next = std::chrono::steady_clock::now();
    while (waitUntil(next)) {
        next += _config.period;
        const std::optional<sensor_sample> sample = _source->read();
        if (!sample.has_value()) {
            // the source is finished: the latest reading stays, nothing more is recorded
            {
                const std::lock_guard<std::mutex> lock(_mutex);
                _stats.sourceEnded = true;
            }
            LOG_WARN(sensor, hw, "sensor source ended source={}", _source->get_name());
            break;
        }
        const std::chrono::system_clock::time_point time = std::chrono::system_clock::now();

        if (writer == nullptr) {
            const std::optional<sensor_session> session = _sessionProvider();
            if (session.has_value()) {
                sensor_file_config fileConfig;
                fileConfig.directory = session->directory;
                fileConfig.sessionStart = session->start;
                fileConfig.segmentSeconds = _config.segmentSeconds;
                fileConfig.diskGuard = _config.diskGuard;
                writer = std::make_unique<SensorFileWriter>(fileConfig);
                sessionFolder = session->directory.filename().string();
            }
        }
        const bool written = writer != nullptr && writer->write(*sample, time, closed);
        for (std::string& name : closed) {
            name = sessionFolder + "/" + name;
        }
        recordClosed(closed);
        closed.clear();

        const std::lock_guard<std::mutex> lock(_mutex);
        _latest = sample;
        _stats.readTotal += 1;
        if (written) {
            _stats.writtenTotal += 1;
        } else if (writer == nullptr) {
            _stats.unsavedTotal += 1;
        } else {
            _stats.writeFailureTotal += 1;
        }
    }

    if (writer != nullptr) {
        writer->close(closed);
        for (std::string& name : closed) {
            name = sessionFolder + "/" + name;
        }
        recordClosed(closed);
    }
}

bool SensorCollector::waitUntil(std::chrono::steady_clock::time_point deadline) {
    std::unique_lock<std::mutex> lock(_mutex);
    return !_wake.wait_until(lock, deadline, [this]() {
        return _stopRequested;
    });
}

void SensorCollector::recordClosed(const std::vector<std::string>& closed) {
    const std::lock_guard<std::mutex> lock(_mutex);
    for (const std::string& name : closed) {
        // the status names the latest files only: the list must not grow with the run (P5)
        if (_closedFiles.size() >= MAX_REPORTED_FILES) {
            _closedFiles.erase(_closedFiles.begin());
        }
        _closedFiles.push_back(name);
    }
}
