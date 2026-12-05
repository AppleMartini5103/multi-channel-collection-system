#pragma once

#include <cstddef>

#include <optional>
#include <string>
#include <vector>

// one status as the server received it
struct history_record {
    std::string receivedAt;   // local time of the server, YYYY-MM-DD HH:MM:SS.mmm
    std::string collectorId;  // who sent it
    std::string body;         // the status as JSON text, as GET /status hands it out
};

/**
 * @brief every status the server received, kept beyond the latest one (user decision 2026-12-06)
 *
 * the server only sees this interface, so the tests can put a history without a file behind it.
 * thread-safe: the request threads of the server call it
 */
class IStatusHistory {
public:
    virtual ~IStatusHistory() = default;

    /**
     * @return false when the record could not be stored. the reason is logged
     */
    virtual bool add(const history_record& record) = 0;

    /**
     * @param limit the most records wanted
     * @return the newest records, newest first, or nullopt when they could not be read
     */
    virtual std::optional<std::vector<history_record>> get_latest(size_t limit) = 0;
};
