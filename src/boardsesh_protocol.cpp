#include "boardsesh_protocol.h"

#include <array>

uint8_t boardseshRowsForLayout(int layoutId)
{
    if (layoutId == 6 || layoutId == 7) return 12;
    if (layoutId >= 1 && layoutId <= 5) return 18;
    return 0;
}

BoardSeshOperatingMode boardseshBootMode(bool hasSavedMode, bool savedNetworkMode,
                                       bool savedHybridMode, bool keyValid)
{
    if (!hasSavedMode) return keyValid ? BoardSeshOperatingMode::Network : BoardSeshOperatingMode::Bluetooth;
    if (!savedNetworkMode) return BoardSeshOperatingMode::Bluetooth;
    return savedHybridMode ? BoardSeshOperatingMode::Hybrid : BoardSeshOperatingMode::Network;
}

bool boardseshTlsMemoryReady(uint32_t freeHeap, uint32_t largestBlock)
{
    // Reserve space for the two 16 KiB record buffers, socket task and
    // certificate/handshake state before attempting a TLS connection.
    return freeHeap >= 60U * 1024U && largestBlock >= 17U * 1024U;
}

namespace
{
bool jsonWhitespace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

size_t skipWhitespace(const std::string &text, size_t pos)
{
    while (pos < text.size() && jsonWhitespace(text[pos])) ++pos;
    return pos;
}

// Scan structural boundaries without constructing a JSON tree. The actual
// message is still validated by cJSON after assembly. Strings may contain
// escaped quotes, brackets, commas and braces.
enum class JsonBoundary { Incomplete, Complete, Invalid };
JsonBoundary scanContainer(const std::string &text, size_t start, size_t &end, size_t &firstComma)
{
    char stack[64];
    size_t depth = 0;
    bool quoted = false, escaped = false;
    firstComma = std::string::npos;
    for (size_t i = start; i < text.size(); ++i)
    {
        const char c = text[i];
        if (quoted)
        {
            if (static_cast<unsigned char>(c) < 0x20) return JsonBoundary::Invalid;
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
            continue;
        }
        if (c == '"') quoted = true;
        else if (c == '{' || c == '[')
        {
            if (depth == sizeof(stack)) return JsonBoundary::Invalid;
            stack[depth++] = c == '{' ? '}' : ']';
        }
        else if (c == '}' || c == ']')
        {
            if (!depth || stack[--depth] != c) return JsonBoundary::Invalid;
            if (!depth) { end = i; return JsonBoundary::Complete; }
        }
        else if (c == ',' && depth == 1 && firstComma == std::string::npos) firstComma = i;
        else if (static_cast<unsigned char>(c) < 0x20 && !jsonWhitespace(c)) return JsonBoundary::Invalid;
    }
    return JsonBoundary::Incomplete;
}

size_t endOfString(const std::string &text, size_t start)
{
    for (size_t i = start + 1; i < text.size(); ++i)
    {
        if (text[i] == '\\') ++i;
        else if (text[i] == '"') return i;
    }
    return std::string::npos;
}

bool readNumber(const std::string &input, size_t &offset, unsigned &value)
{
    const size_t start = offset;
    value = 0;
    while (offset < input.size() && input[offset] >= '0' && input[offset] <= '9')
    {
        value = value * 10 + input[offset++] - '0';
        if (value > 65535) return false;
    }
    return offset != start;
}
}

void BoardSeshFrameAssembler::reset()
{
    std::string().swap(text_);
    frameLength_ = frameReceived_ = 0;
    frameOpcode_ = 0;
}

BoardSeshFrameResult BoardSeshFrameAssembler::append(uint8_t opcode, int frameLength, int frameOffset,
                                                     const char *data, int length, std::string &completed)
{
    using Result = BoardSeshFrameResult;
    // Ignore transport control events and empty data callbacks.
    if (opcode != 0x01 && opcode != 0x00) return Result::Pending;
    if (frameLength < 0 || frameOffset < 0 || length < 0 || frameOffset > frameLength ||
        length > frameLength - frameOffset || (!data && length)) return Result::Invalid;
    if (!length) return Result::Pending;
    if (!frameOffset)
    {
        if (frameReceived_ != frameLength_) return Result::Invalid;
        if ((opcode == 0x01 && !text_.empty()) || (opcode == 0x00 && text_.empty())) return Result::Invalid;
        frameLength_ = static_cast<size_t>(frameLength);
        frameReceived_ = 0;
        frameOpcode_ = opcode;
        if (frameLength_ > MAX_MESSAGE - text_.size()) return Result::TooLarge;
    }
    if (frameLength_ != static_cast<size_t>(frameLength) || frameReceived_ != static_cast<size_t>(frameOffset) ||
        frameOpcode_ != opcode) return Result::Invalid;
    if (length) text_.append(data, static_cast<size_t>(length));
    frameReceived_ += static_cast<size_t>(length);
    if (frameReceived_ != frameLength_) return Result::Pending;

    const size_t start = skipWhitespace(text_, 0);
    if (start == text_.size()) return Result::Pending;
    if (text_[start] != '{') return Result::Invalid;
    size_t end = 0, comma = 0;
    const JsonBoundary boundary = scanContainer(text_, start, end, comma);
    if (boundary == JsonBoundary::Incomplete) return Result::Pending;
    if (boundary == JsonBoundary::Invalid || skipWhitespace(text_, end + 1) != text_.size()) return Result::Invalid;
    completed.swap(text_);
    reset();
    return Result::Complete;
}

bool boardseshKeepNewestHistoryEntry(std::string &message)
{
    constexpr char historyKey[] = "\"boardRecentClimbs\"";
    for (size_t i = 0; i < message.size(); ++i)
    {
        if (message[i] != '"') continue;
        const size_t end = endOfString(message, i);
        if (end == std::string::npos) return false;
        const size_t next = skipWhitespace(message, end + 1);
        if (end - i + 1 == sizeof(historyKey) - 1 && message.compare(i, sizeof(historyKey) - 1, historyKey) == 0 &&
            next < message.size() && message[next] == ':')
        {
            const size_t array = skipWhitespace(message, next + 1);
            if (array >= message.size() || message[array] != '[') return false;
            size_t close = 0, comma = 0;
            if (scanContainer(message, array, close, comma) != JsonBoundary::Complete) return false;
            if (comma != std::string::npos) message.erase(comma, close - comma);
            return true;
        }
        i = end;
    }
    return false;
}

bool boardseshFramesToProblem(const std::string &frames, uint8_t rows, std::string &problem)
{
    problem.clear();
    if ((rows != 12 && rows != 18) || frames.empty()) return false;
    std::array<char, 198> roles{};
    size_t offset = 0;
    while (offset < frames.size())
    {
        unsigned hold, role;
        if (frames[offset++] != 'p' || !readNumber(frames, offset, hold) ||
            offset >= frames.size() || frames[offset++] != 'r' ||
            !readNumber(frames, offset, role) || hold < 1 || hold > 11u * rows)
            return false;
        const char type = role == 42 ? 'S' : role == 43 ? 'P' : role == 44 ? 'E' : '\0';
        if (!type) return false;
        const unsigned col = (hold - 1) % 11;
        const unsigned row = (hold - 1) / 11;
        const unsigned pos = col * rows + (col % 2 ? rows - 1 - row : row);
        if (roles[pos] && roles[pos] != type) return false;
        roles[pos] = type;
    }
    for (unsigned pos = 0; pos < 11u * rows; ++pos)
    {
        if (!roles[pos]) continue;
        if (!problem.empty()) problem += ',';
        problem += roles[pos];
        problem += std::to_string(pos);
    }
    return !problem.empty();
}

bool boardseshAllowsKicker(const std::vector<std::string> &characteristics)
{
    for (const auto &rule : characteristics)
        if (rule == "no_kickboard" || rule == "method_no_kickboard" ||
            rule == "campus" || rule == "method_footless")
            return false;
    return true;
}
