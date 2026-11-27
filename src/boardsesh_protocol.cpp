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
