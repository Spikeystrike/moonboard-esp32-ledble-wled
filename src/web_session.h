#pragma once

#include <stdint.h>
#include <string>

enum class SessionState { Valid, Missing, Mismatch, Expired, NotStarted };

// The same authenticated session protects the OTA and BoardSesh pages.
class WebSession
{
public:
    static constexpr uint32_t TIMEOUT_MS = 30UL * 60UL * 1000UL;
    void start(const std::string &token, uint32_t now);
    void clear();
    SessionState check(const std::string &cookies, uint32_t now, bool refresh = true);
    std::string setCookieHeader() const;
    static const char *clearCookieHeader();

private:
    std::string token_;
    uint32_t lastSeen_ = 0;
};
