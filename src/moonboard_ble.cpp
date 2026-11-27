#include "moonboard_ble.h"

#include <NimBLEDevice.h>
#include <esp_mac.h>

namespace
{
constexpr char SERVICE_UUID[] =
    "6E400001-B5A3-F393-E0A9-E50E24DCCA9E";
constexpr char RX_CHARACTERISTIC_UUID[] =
    "6E400002-B5A3-F393-E0A9-E50E24DCCA9E";
constexpr char TX_CHARACTERISTIC_UUID[] =
    "6E400003-B5A3-F393-E0A9-E50E24DCCA9E";

// The current MoonBoard app can send a complete route in one GATT write.
// A default ATT MTU of 23 only carries 20 payload bytes and can leave the
// first route without its closing '#'. 517 is the largest ESP32 BLE MTU and
// still interoperates with clients that negotiate a smaller value.
constexpr uint16_t PREFERRED_MTU = 517;
} // namespace

class MoonboardBleServerCallbacks : public NimBLEServerCallbacks
{
public:
    void onConnect(NimBLEServer *server, NimBLEConnInfo &) override
    {
        // Keep advertising so a second MoonBoard client can connect too.
        if (server->getConnectedCount() < CONFIG_BT_NIMBLE_MAX_CONNECTIONS)
            server->startAdvertising();
    }

    void onDisconnect(NimBLEServer *server, NimBLEConnInfo &, int) override
    {
        server->startAdvertising();
    }
};

class MoonboardBleCharacteristicCallbacks
    : public NimBLECharacteristicCallbacks
{
public:
    explicit MoonboardBleCharacteristicCallbacks(MoonboardBleServer *owner)
        : owner_(owner)
    {
    }

    void onWrite(NimBLECharacteristic *characteristic, NimBLEConnInfo &) override
    {
        const auto value = characteristic->getValue();
        owner_->appendReceived(value.data(), value.size());
    }

private:
    MoonboardBleServer *owner_;
};

MoonboardBleServer::MoonboardBleServer()
    : server_(nullptr),
      txCharacteristic_(nullptr),
      receiveMutex_(nullptr),
      receiveBuffer_{},
      receiveHead_(0),
      receiveSize_(0),
      receiveOverflow_(false),
      receiveStats_{}
{
}

bool MoonboardBleServer::prepareIdentity(const char *localName)
{
    if (localName == nullptr || localName[0] == '\0')
        return false;

    uint8_t factoryMac[6];
    if (esp_efuse_mac_get_default(factoryMac) != ESP_OK)
        return false;
    identity_ = makeBleDeviceIdentity(localName, factoryMac);
    // A complete name AD structure needs two additional bytes. Keep it
    // inside the 31-byte legacy scan response rather than advertising a
    // shortened serial that could identify a different controller.
    return identity_.name.size() <= 29;
}

bool MoonboardBleServer::begin(const char *localName)
{
    if (server_ != nullptr) return true;
    if (!prepareIdentity(localName)) return false;

    receiveMutex_ = xSemaphoreCreateMutex();
    if (receiveMutex_ == nullptr)
        return false;

    if (!NimBLEDevice::init(identity_.name) || !NimBLEDevice::setMTU(PREFERRED_MTU))
        return false;
    server_ = NimBLEDevice::createServer();
    if (server_ == nullptr)
        return false;
    server_->setCallbacks(new MoonboardBleServerCallbacks());

    NimBLEService *service = server_->createService(SERVICE_UUID);
    if (service == nullptr)
        return false;

    txCharacteristic_ = service->createCharacteristic(
        TX_CHARACTERISTIC_UUID,
        NIMBLE_PROPERTY::NOTIFY);
    if (txCharacteristic_ == nullptr)
        return false;
    // NimBLE automatically registers the 0x2902 CCCD for NOTIFY.

    NimBLECharacteristic *rxCharacteristic = service->createCharacteristic(
        RX_CHARACTERISTIC_UUID,
        NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR, 512);
    if (rxCharacteristic == nullptr)
        return false;
    rxCharacteristic->setCallbacks(
        new MoonboardBleCharacteristicCallbacks(this));

    if (!server_->start()) return false;
    NimBLEAdvertising *advertising = NimBLEDevice::getAdvertising();
    // The 128-bit service plus flags and the full 22-byte MoonBoard#serial
    // name do not fit in one legacy advertisement. Advertise the service in
    // the primary packet and the complete name in the active scan response.
    NimBLEAdvertisementData advertisementData;
    if (!advertisementData.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP) ||
        !advertisementData.setCompleteServices(service->getUUID()) ||
        !advertising->setAdvertisementData(advertisementData)) return false;
    NimBLEAdvertisementData scanResponseData;
    if (!scanResponseData.setName(identity_.name) ||
        !advertising->setScanResponseData(scanResponseData)) return false;
    advertising->enableScanResponse(true);
    return advertising->start();
}

const BleDeviceIdentity &MoonboardBleServer::identity() const
{
    return identity_;
}

bool MoonboardBleServer::connected() const
{
    return server_ != nullptr && server_->getConnectedCount() > 0;
}

int MoonboardBleServer::available() const
{
    if (receiveMutex_ == nullptr)
        return 0;
    if (xSemaphoreTake(receiveMutex_, portMAX_DELAY) != pdTRUE)
        return 0;
    const size_t availableBytes = receiveSize_;
    xSemaphoreGive(receiveMutex_);
    return static_cast<int>(availableBytes);
}

int MoonboardBleServer::read()
{
    if (receiveMutex_ == nullptr)
        return -1;
    if (xSemaphoreTake(receiveMutex_, portMAX_DELAY) != pdTRUE)
        return -1;
    if (receiveSize_ == 0)
    {
        xSemaphoreGive(receiveMutex_);
        return -1;
    }

    const uint8_t value = static_cast<uint8_t>(receiveBuffer_[receiveHead_]);
    receiveHead_ = (receiveHead_ + 1) % RECEIVE_CAPACITY;
    --receiveSize_;
    xSemaphoreGive(receiveMutex_);
    return value;
}

bool MoonboardBleServer::consumeOverflow()
{
    if (receiveMutex_ == nullptr)
        return false;
    if (xSemaphoreTake(receiveMutex_, portMAX_DELAY) != pdTRUE)
        return false;
    const bool overflowed = receiveOverflow_;
    receiveOverflow_ = false;
    xSemaphoreGive(receiveMutex_);
    return overflowed;
}

bool MoonboardBleServer::takeReceiveStats(
    MoonboardBleReceiveStats &stats)
{
    if (receiveMutex_ == nullptr)
        return false;
    if (xSemaphoreTake(receiveMutex_, portMAX_DELAY) != pdTRUE)
        return false;
    if (receiveStats_.writeCount == 0)
    {
        xSemaphoreGive(receiveMutex_);
        return false;
    }

    stats = receiveStats_;
    receiveStats_ = {};
    xSemaphoreGive(receiveMutex_);
    return true;
}

void MoonboardBleServer::appendReceived(const uint8_t *value, size_t length)
{
    if (!value || !length || receiveMutex_ == nullptr)
        return;
    if (xSemaphoreTake(receiveMutex_, portMAX_DELAY) != pdTRUE)
        return;

    ++receiveStats_.writeCount;
    receiveStats_.byteCount += static_cast<uint32_t>(length);
    receiveStats_.lastWriteLength = length;
    if (length > receiveStats_.maximumWriteLength)
        receiveStats_.maximumWriteLength = length;

    if (length > RECEIVE_CAPACITY - receiveSize_)
    {
        // Discard an incomplete stream after overflow. A later `l` route
        // marker lets the protocol parser recover at the next app write.
        receiveHead_ = 0;
        receiveSize_ = 0;
        receiveOverflow_ = true;
    }

    const size_t start =
        length > RECEIVE_CAPACITY
            ? length - RECEIVE_CAPACITY
            : 0;
    for (size_t index = start; index < length; ++index)
    {
        const size_t tail =
            (receiveHead_ + receiveSize_) % RECEIVE_CAPACITY;
        receiveBuffer_[tail] = value[index];
        ++receiveSize_;
    }
    xSemaphoreGive(receiveMutex_);
}
