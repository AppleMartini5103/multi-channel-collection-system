#include "util/time/TimeText.h"

#include <cstdio>
#include <ctime>

#include <array>

namespace {

constexpr size_t TEXT_CAPACITY = 32;
constexpr size_t FRACTION_CAPACITY = 8;
constexpr long long MILLIS_PER_SECOND = 1000;

}  // namespace

std::string formatFileTime(std::chrono::system_clock::time_point time) {
    const std::time_t seconds = std::chrono::system_clock::to_time_t(time);
    std::tm parts{};
#ifdef _WIN32
    localtime_s(&parts, &seconds);
#else
    localtime_r(&seconds, &parts);
#endif
    std::array<char, TEXT_CAPACITY> text{};
    const size_t length = std::strftime(text.data(), text.size(), "%Y%m%d_%H%M%S", &parts);
    return std::string(text.data(), length);
}

std::string formatMilliTime(std::chrono::system_clock::time_point time) {
    const std::time_t seconds = std::chrono::system_clock::to_time_t(time);
    std::tm parts{};
#ifdef _WIN32
    localtime_s(&parts, &seconds);
#else
    localtime_r(&seconds, &parts);
#endif
    const auto sinceSecond = time - std::chrono::system_clock::from_time_t(seconds);
    const long long millis = std::chrono::duration_cast<std::chrono::milliseconds>(sinceSecond).count();
    std::array<char, TEXT_CAPACITY> text{};
    const size_t length = std::strftime(text.data(), text.size(), "%Y-%m-%d %H:%M:%S", &parts);
    std::array<char, FRACTION_CAPACITY> fraction{};
    std::snprintf(fraction.data(), fraction.size(), ".%03lld", millis < 0 ? 0 : millis % MILLIS_PER_SECOND);
    return std::string(text.data(), length) + fraction.data();
}
