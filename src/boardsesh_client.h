#pragma once

#include <stdint.h>
#include <atomic>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <esp_event.h>
#include "boardsesh_protocol.h"

struct BoardSeshBoard
{
    int id = 0;
    std::string uuid, name, setIds;
    int layoutId = 0, sizeId = 0, angle = 0;
};

struct BoardSeshRoute
{
    uint32_t generation = 0, seq = 0;
    bool clear = false, rulesKnown = false, allowKicker = false, adjacent = false;
    std::string problem;
};

class BoardSeshClient
{
public:
    bool begin(uint8_t rows);
    bool start();
    bool networkModeActive() const { return activeMode_ != BoardSeshOperatingMode::Bluetooth; }
    bool bluetoothModeActive() const { return activeMode_ != BoardSeshOperatingMode::Network; }
    bool setOperatingMode(BoardSeshOperatingMode mode, std::string &error);
    bool restartRequired();
    bool save(bool enabled, bool adjacent, const std::string &newKey,
              bool clearKey, int boardId, std::string &error);
    std::string statusJson();
    bool takeRoute(BoardSeshRoute &route);
    bool enabled(uint32_t &generation);

private:
    struct Config
    {
        bool enabled = false, adjacent = false;
        // Fresh installations always start in Bluetooth-only mode.
        BoardSeshOperatingMode mode = BoardSeshOperatingMode::Bluetooth;
        std::string key, uuid;
        int boardId = 0;
    };
    struct SocketEvent;
    static void taskEntry(void *context);
    static void socketEvent(void *context, esp_event_base_t, int32_t event, void *data);
    void task();
    bool startWorkerLocked();
    bool storeConfigLocked(Config candidate, std::string &error);
    bool runConnection(const Config &config, uint32_t generation,
                       uint32_t &lastSeq, std::string &notBefore);
    void setStatus(uint32_t generation, const char *status);
    void publishRoute(const BoardSeshRoute &route);
    void drainEvents();

    SemaphoreHandle_t mutex_ = nullptr;
    QueueHandle_t events_ = nullptr;
    TaskHandle_t workerTask_ = nullptr;
    Config config_;
    BoardSeshOperatingMode activeMode_ = BoardSeshOperatingMode::Bluetooth;
    uint32_t generation_ = 1;
    uint8_t rows_ = 0;
    std::vector<BoardSeshBoard> boards_;
    std::string status_ = "Disabled";
    bool haveRoute_ = false;
    BoardSeshRoute route_;
    BoardSeshFrameAssembler frameAssembler_;
    std::atomic<uint32_t> unfinishedFrameAt_{0};
    std::atomic<bool> receiveFailed_{false};
    std::atomic<size_t> queuedBytes_{0};
};
