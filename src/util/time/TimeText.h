#pragma once

#include <chrono>
#include <string>

/**
 * @return the local time as YYYYMMDD_HHMMSS, the form used in folder and file names
 */
std::string formatFileTime(std::chrono::system_clock::time_point time);
