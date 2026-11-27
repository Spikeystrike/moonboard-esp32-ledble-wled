#pragma once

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
