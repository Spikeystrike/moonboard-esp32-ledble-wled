#include "live_log.h"

#include <cstdio>
#include <cstring>

namespace
{
size_t escapedJsonLength(const char *value)
{
    size_t length = 0;
    for (; *value; ++value)
    {
        const unsigned char c = static_cast<unsigned char>(*value);
        if (c == '"' || c == '\\' || c == '\b' || c == '\f' || c == '\n' || c == '\r' || c == '\t') length += 2;
        else length += c < 0x20 ? 6 : 1;
    }
    return length;
}

void appendJsonString(std::string &json, const char *value)
{
    json += '"';
    if (value != nullptr)
    {
        while (*value != '\0')
        {
            const unsigned char character =
                static_cast<unsigned char>(*value++);
            switch (character)
            {
            case '"':
                json += "\\\"";
                break;
            case '\\':
                json += "\\\\";
                break;
            case '\b':
                json += "\\b";
                break;
            case '\f':
                json += "\\f";
                break;
            case '\n':
                json += "\\n";
                break;
            case '\r':
                json += "\\r";
                break;
            case '\t':
                json += "\\t";
                break;
            default:
                if (character < 0x20)
                {
                    char escaped[7];
                    std::snprintf(
                        escaped,
                        sizeof(escaped),
                        "\\u%04X",
                        static_cast<unsigned int>(character));
                    json += escaped;
                }
                else
                {
                    json += static_cast<char>(character);
                }
            }
        }
    }
    json += '"';
}
} // namespace

LiveLogBuffer::LiveLogBuffer()
#if defined(ARDUINO)
    : mutex_(xSemaphoreCreateMutex()),
      firstEntry_(0),
#else
    : firstEntry_(0),
#endif
      entryCount_(0),
      nextSequence_(1)
{
    std::memset(entries_, 0, sizeof(entries_));
}

void LiveLogBuffer::append(uint32_t timestampMs, const char *message)
{
    lock();
    size_t entryIndex = 0;
    if (entryCount_ < LIVE_LOG_ENTRY_CAPACITY)
    {
        entryIndex = (firstEntry_ + entryCount_) % LIVE_LOG_ENTRY_CAPACITY;
        ++entryCount_;
    }
    else
    {
        entryIndex = firstEntry_;
        firstEntry_ = (firstEntry_ + 1) % LIVE_LOG_ENTRY_CAPACITY;
    }

    LiveLogEntry &entry = entries_[entryIndex];
    entry.sequence = nextSequence_++;
    if (nextSequence_ == 0)
        nextSequence_ = 1;
    entry.timestampMs = timestampMs;
    std::strncpy(
        entry.message,
        message == nullptr ? "" : message,
        sizeof(entry.message));
    entry.message[sizeof(entry.message) - 1] = '\0';
    unlock();
}

size_t LiveLogBuffer::size() const
{
    lock();
    const size_t result = entryCount_;
    unlock();
    return result;
}

uint32_t LiveLogBuffer::latestSequence() const
{
    lock();
    const uint32_t result = latestSequenceUnlocked();
    unlock();
    return result;
}

uint32_t LiveLogBuffer::latestSequenceUnlocked() const
{
    if (entryCount_ == 0)
        return 0;
    const size_t index =
        (firstEntry_ + entryCount_ - 1) % LIVE_LOG_ENTRY_CAPACITY;
    return entries_[index].sequence;
}

std::string LiveLogBuffer::jsonSince(uint32_t afterSequence, size_t maxEntries) const
{
    lock();
    const uint32_t latest = latestSequenceUnlocked();
    if (afterSequence > latest)
        afterSequence = 0;

    // Determine the last entry in this page, without reserving for the
    // entire ring when a poll has only one or zero new messages.
    size_t count = 0, reserveBytes = 64;
    uint32_t next = afterSequence;
    for (size_t offset = 0; offset < entryCount_ && count < maxEntries; ++offset)
    {
        const LiveLogEntry &entry = entries_[(firstEntry_ + offset) % LIVE_LOG_ENTRY_CAPACITY];
        if (entry.sequence <= afterSequence) continue;
        ++count;
        next = entry.sequence;
        reserveBytes += 56 + escapedJsonLength(entry.message);
    }
    std::string json;
    json.reserve(reserveBytes);
    json = "{\"next\":";
    json += std::to_string(next);
    json += next < latest ? ",\"more\":true,\"entries\":[" : ",\"more\":false,\"entries\":[";
    bool first = true;
    for (size_t offset = 0; offset < entryCount_ && count > 0; ++offset)
    {
        const LiveLogEntry &entry = entries_[
            (firstEntry_ + offset) % LIVE_LOG_ENTRY_CAPACITY];
        if (entry.sequence <= afterSequence)
            continue;
        --count;

        if (!first)
            json += ',';
        first = false;
        json += "{\"seq\":" + std::to_string(entry.sequence);
        json += ",\"ms\":" + std::to_string(entry.timestampMs);
        json += ",\"text\":";
        appendJsonString(json, entry.message);
        json += '}';
    }
    json += "]}";
    unlock();
    return json;
}

void LiveLogBuffer::lock() const
{
#if defined(ARDUINO)
    if (mutex_ != nullptr)
        xSemaphoreTake(mutex_, portMAX_DELAY);
#endif
}

void LiveLogBuffer::unlock() const
{
#if defined(ARDUINO)
    if (mutex_ != nullptr)
        xSemaphoreGive(mutex_);
#endif
}
