#include "ble_identity.h"

BleDeviceIdentity makeBleDeviceIdentity(
    const std::string &namePrefix,
    const uint8_t (&factoryMac)[6])
{
    // Encode every factory MAC byte in its original order. Keeping all 48
    // bits and leading zeros avoids collisions introduced by truncation or
    // hashing. BoardSesh reads the serial from the suffix after '#'.
    constexpr char HEX[] = "0123456789ABCDEF";
    std::string serial(12, '0');
    for (size_t index = 0; index < 6; ++index)
    {
        serial[index * 2] = HEX[factoryMac[index] >> 4];
        serial[index * 2 + 1] = HEX[factoryMac[index] & 0x0F];
    }
    return {serial, namePrefix + "#" + serial};
}
