#pragma once

#include <stddef.h>
#include <stdint.h>

#include <string>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "ble_identity.h"

class NimBLECharacteristic;
class NimBLEServer;
class MoonboardBleCharacteristicCallbacks;
class MoonboardBleServerCallbacks;

struct MoonboardBleReceiveStats
{
    uint32_t writeCount;
    uint32_t byteCount;
    size_t lastWriteLength;
    size_t maximumWriteLength;
};

class MoonboardBleServer
{
public:
    MoonboardBleServer();

    bool prepareIdentity(const char *localName);
    bool begin(const char *localName);
    const BleDeviceIdentity &identity() const;
    bool connected() const;
    int available() const;
    int read();
    bool consumeOverflow();
    bool takeReceiveStats(MoonboardBleReceiveStats &stats);

private:
    static constexpr size_t RECEIVE_CAPACITY = 4096;

    void appendReceived(const uint8_t *value, size_t length);

    NimBLEServer *server_;
    NimBLECharacteristic *txCharacteristic_;
    SemaphoreHandle_t receiveMutex_;
    char receiveBuffer_[RECEIVE_CAPACITY];
    size_t receiveHead_;
    size_t receiveSize_;
    bool receiveOverflow_;
    MoonboardBleReceiveStats receiveStats_;
    BleDeviceIdentity identity_;

    friend class MoonboardBleCharacteristicCallbacks;
    friend class MoonboardBleServerCallbacks;
};
