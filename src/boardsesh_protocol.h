#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

// BoardSesh layout IDs are independent of the MoonBoard BLE position count.
uint8_t boardseshRowsForLayout(int layoutId);
bool boardseshFramesToProblem(const std::string &frames, uint8_t rows, std::string &problem);
bool boardseshAllowsKicker(const std::vector<std::string> &characteristics);
enum class BoardSeshOperatingMode : uint8_t { Bluetooth = 0, Network = 1, Hybrid = 2 };
// Old configuration records have no explicit hybrid transport preference.
BoardSeshOperatingMode boardseshBootMode(bool hasSavedMode, bool savedNetworkMode,
                                       bool savedHybridMode, bool keyValid);
bool boardseshTlsMemoryReady(uint32_t freeHeap, uint32_t largestBlock);

// ESP-IDF 4.4 reports chunks of individual WebSocket frames, but does not
// expose FIN. GraphQL transport messages are always JSON objects. Assemble
// the object's text across continuation frames before parsing it.
enum class BoardSeshFrameResult { Pending, Complete, Invalid, TooLarge };
class BoardSeshFrameAssembler
{
public:
    static constexpr size_t MAX_MESSAGE = 16384;
    BoardSeshFrameResult append(uint8_t opcode, int frameLength, int frameOffset,
                                const char *data, int length, std::string &completed);
    void reset();

private:
    std::string text_;
    size_t frameLength_ = 0, frameReceived_ = 0;
    uint8_t frameOpcode_ = 0;
};

// The history API returns up to 50 entries; only the newest is used by the
// bridge. Prune subsequent entries from the JSON array before cJSON builds
// its tree. Returns true when the history field was recognized.
bool boardseshKeepNewestHistoryEntry(std::string &message);
