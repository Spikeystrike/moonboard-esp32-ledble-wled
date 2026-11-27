#pragma once

#include <stddef.h>
#include <stdint.h>

#include <string>

struct BleDeviceIdentity
{
    std::string serial;
    std::string name;
};

BleDeviceIdentity makeBleDeviceIdentity(
    const std::string &namePrefix,
    const uint8_t (&factoryMac)[6]);
