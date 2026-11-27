#pragma once

#include <stdint.h>
#include <string>
#include <vector>

// BoardSesh layout IDs are independent of the MoonBoard BLE position count.
uint8_t boardseshRowsForLayout(int layoutId);
bool boardseshFramesToProblem(const std::string &frames, uint8_t rows, std::string &problem);
bool boardseshAllowsKicker(const std::vector<std::string> &characteristics);
// Old configuration records have no explicit transport preference.
bool boardseshBootNetworkMode(bool hasSavedMode, bool savedNetworkMode, bool keyValid);
bool boardseshTlsMemoryReady(uint32_t freeHeap, uint32_t largestBlock);
