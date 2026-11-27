#include "web_session.h"

#include <algorithm>

namespace
{
constexpr char COOKIE_PREFIX[] = "moonboard_session=";
bool whitespace(char value) { return value == ' ' || value == '\t'; }

bool equal(const std::string &cookies, size_t start, size_t length, const std::string &token)
{
    if (length != token.size()) return false;
    uint8_t difference = 0;
    for (size_t index = 0; index < length; ++index)
        difference |= cookies[start + index] ^ token[index];
    return difference == 0;
}
}

void WebSession::start(const std::string &token, uint32_t now)
{
    token_ = token;
    lastSeen_ = now;
}

void WebSession::clear()
{
    std::fill(token_.begin(), token_.end(), '\0');
    token_.clear();
    lastSeen_ = 0;
}

SessionState WebSession::check(const std::string &cookies, uint32_t now, bool refresh)
{
    if (token_.empty()) return SessionState::NotStarted;
    if (now - lastSeen_ >= TIMEOUT_MS)
    {
        clear();
        return SessionState::Expired;
    }
    bool found = false, matches = false;
    for (size_t start = 0; start < cookies.size();)
    {
        size_t separator = cookies.find(';', start);
        if (separator == std::string::npos) separator = cookies.size();
        size_t end = separator;
        while (start < end && whitespace(cookies[start])) ++start;
        while (end > start && whitespace(cookies[end - 1])) --end;
        constexpr size_t prefixLength = sizeof(COOKIE_PREFIX) - 1;
        if (end - start >= prefixLength && cookies.compare(start, prefixLength, COOKIE_PREFIX) == 0)
        {
            // Reject ambiguous duplicate session cookies.
            if (found) return SessionState::Mismatch;
            found = true;
            matches = equal(cookies, start + prefixLength, end - start - prefixLength, token_);
        }
        start = separator + 1;
    }
    if (!found) return SessionState::Missing;
    if (!matches) return SessionState::Mismatch;
    if (refresh) lastSeen_ = now;
    return SessionState::Valid;
}

std::string WebSession::setCookieHeader() const
{
    if (token_.empty()) return {};
    return std::string(COOKIE_PREFIX) + token_ + "; Path=/; HttpOnly; SameSite=Lax";
}

const char *WebSession::clearCookieHeader()
{
    return "moonboard_session=; Path=/; Max-Age=0; HttpOnly; SameSite=Lax";
}
