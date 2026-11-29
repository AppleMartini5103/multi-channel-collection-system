#pragma once

#include <string>

struct send_result {
    bool ok = false;
    std::string error;  // why the status did not arrive; empty on success
};

/**
 * @brief delivers one status document to a receiver
 *
 * send() may block up to the timeouts of the implementation: call it from a thread that is
 * allowed to block, never from a capture, encode or store thread (P2)
 */
class IStatusSender {
public:
    virtual ~IStatusSender() = default;

    virtual const char* get_name() const = 0;
    virtual send_result send(const std::string& body) = 0;
};
