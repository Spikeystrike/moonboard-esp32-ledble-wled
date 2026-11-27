#include "wled_payload.h"

#include <algorithm>
#include <cstdio>

namespace
{
uint8_t scaleChannel(uint8_t value, uint8_t brightnessPercent)
{
    const uint16_t percent = std::min<uint16_t>(brightnessPercent, 100);
    return static_cast<uint8_t>((value * percent + 50) / 100);
}
} // namespace

std::string buildWledClearPayload(
    const WledControllerConfig &controller)
{
    if (controller.lastGlobalLed < controller.firstGlobalLed)
        return std::string();

    const uint16_t localLedCount = static_cast<uint16_t>(
        controller.lastGlobalLed - controller.firstGlobalLed + 1);
    char payload[160];
    std::snprintf(
        payload,
        sizeof(payload),
        "{\"seg\":{\"id\":%u,\"start\":0,\"stop\":%u,"
        "\"fx\":0,\"i\":[0,%u,\"000000\"]}}",
        controller.segmentId,
        localLedCount,
        localLedCount);
    return std::string(payload);
}

std::string buildWledStatePayload(
    SparseLedView leds,
    size_t physicalLedCount,
    const WledControllerConfig &controller,
    uint8_t brightnessPercent,
    size_t &litLedCount)
{
    litLedCount = 0;
    if (
        (leds.count && (!leds.ids || !leds.colors)) ||
        physicalLedCount == 0 ||
        controller.lastGlobalLed < controller.firstGlobalLed ||
        controller.firstGlobalLed >= physicalLedCount)
    {
        return std::string();
    }

    const size_t lastLed = std::min<size_t>(
        controller.lastGlobalLed,
        physicalLedCount - 1);
    const uint16_t localLedCount = static_cast<uint16_t>(
        lastLed - controller.firstGlobalLed + 1);
    // Count only the sparse, illuminated pixels. A long physical LED strip
    // does not need a large JSON buffer when just a few holds are lit.
    for (size_t i = 0; i < leds.count; ++i)
        if (leds.ids[i] >= controller.firstGlobalLed && leds.ids[i] <= lastLed && !leds.colors[i].isBlack())
            ++litLedCount;

    char prefix[96];
    std::snprintf(
        prefix,
        sizeof(prefix),
        "{\"seg\":{\"id\":%u,\"start\":0,\"stop\":%u,"
        "\"fx\":0,\"i\":[",
        controller.segmentId,
        localLedCount);
    std::string payload;
    payload.reserve(96 + litLedCount * 14);
    payload = prefix;

    // Clear the complete local controller range first. Later entries in the
    // same WLED individual-pixel array overwrite only route and kicker LEDs.
    char clearRange[32];
    std::snprintf(
        clearRange,
        sizeof(clearRange),
        "0,%u,\"000000\"",
        localLedCount);
    payload += clearRange;

    char item[32];
    for (size_t i = 0; i < leds.count; ++i)
    {
        const uint16_t globalLed = leds.ids[i];
        const RgbColor &color = leds.colors[i];
        if (globalLed < controller.firstGlobalLed || globalLed > lastLed || color.isBlack())
            continue;

        const uint16_t localLed = static_cast<uint16_t>(
            globalLed - controller.firstGlobalLed);
        std::snprintf(
            item,
            sizeof(item),
            ",%u,\"%02X%02X%02X\"",
            localLed,
            scaleChannel(color.red, brightnessPercent),
            scaleChannel(color.green, brightnessPercent),
            scaleChannel(color.blue, brightnessPercent));
        payload += item;
    }

    payload += "]}}";
    return payload;
}
