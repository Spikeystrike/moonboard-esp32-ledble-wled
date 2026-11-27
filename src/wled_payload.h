#pragma once

#include <stddef.h>
#include <stdint.h>

#include <string>

#include "bridge_types.h"
#include "sparse_led_buffer.h"

std::string buildWledClearPayload(
    const WledControllerConfig &controller);

std::string buildWledStatePayload(
    SparseLedView leds,
    size_t physicalLedCount,
    const WledControllerConfig &controller,
    uint8_t brightnessPercent,
    size_t &litLedCount);
