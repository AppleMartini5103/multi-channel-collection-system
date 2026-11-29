#pragma once

#include <chrono>
#include <string>

/**
 * @return the local time as YYYYMMDD_HHMMSS, the form used in folder and file names
 */
std::string formatFileTime(std::chrono::system_clock::time_point time);

/**
 * @return the local time as YYYY-MM-DD HH:MM:SS.mmm, the form used inside status and sensor data
 *         (user
 * decision 2026-11-29)
 */
std::string formatMilliTime(std::chrono::system_clock::time_point time);
