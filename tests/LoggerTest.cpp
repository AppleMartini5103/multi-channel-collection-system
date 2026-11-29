#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "util/log/Logger.h"

namespace {

std::vector<std::string> readLines(const std::filesystem::path& path) {
    std::vector<std::string> lines;
    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line)) {
        lines.push_back(line);
    }
    return lines;
}

// the other tests log to the console: put the logger back the way they expect it
void restoreConsoleLogger() {
    Logger::shutdown();
    Logger::initialize(log_level::info);
}

}  // namespace

TEST_CASE("Logger writes every record to the file as well, with the date") {
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "collector_logger_file";
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    const std::filesystem::path file = directory / "nested" / "collector.log";

    Logger::shutdown();
    Logger::initialize(log_level::info, file);
    LOG_INFO(test, test, "first value={}", 7);
    LOG_DEBUG(test, test, "below the level");
    LOG_WARN(test, test, "second");
    Logger::shutdown();

    // the folder was created, the debug record was discarded, the two others are there
    const std::vector<std::string> lines = readLines(file);
    REQUIRE(lines.size() == 2);
    REQUIRE(lines[0].find("[test   ][TEST] first value=7") != std::string::npos);
    REQUIRE(lines[1].find("second") != std::string::npos);
    // [I][YYYY-MM-DD HH:MM:SS.mmm][thread]: the date is the difference to the console form
    REQUIRE(lines[0].rfind("[I][20", 0) == 0);
    REQUIRE(lines[0][8] == '-');
    REQUIRE(lines[0][11] == '-');
    REQUIRE(lines[1].rfind("[W][20", 0) == 0);

    std::filesystem::remove_all(directory, ignored);
    restoreConsoleLogger();
}

TEST_CASE("Logger goes on with the console when the file cannot be opened") {
    // a file where a folder would have to be: nothing can be created underneath it
    const std::filesystem::path blocker = std::filesystem::temp_directory_path() / "collector_logger_blocker";
    {
        std::ofstream file(blocker, std::ios::trunc);
        file << "not a folder";
    }
    Logger::shutdown();
    Logger::initialize(log_level::info, blocker / "collector.log");
    REQUIRE(Logger::isEnabled(log_level::info));
    LOG_INFO(test, test, "still logging");

    std::error_code ignored;
    std::filesystem::remove(blocker, ignored);
    restoreConsoleLogger();
}
