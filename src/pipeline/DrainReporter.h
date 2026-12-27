#pragma once

#include <chrono>
#include <cstddef>

/**
 * @brief logs how far the saving of the queued items has got after a stop request
 *
 * the first call logs the start, later calls log the progress at most once per second.
 * used by one stage thread only
 */
class DrainReporter {
public:
    explicit DrainReporter(const char* stage);

    /**
     * @param remaining items still queued behind the one in hand
     */
    void report(size_t remaining);

private:
    const char* _stage;
    size_t _total;
    bool _started;
    std::chrono::steady_clock::time_point _lastReport;
};
