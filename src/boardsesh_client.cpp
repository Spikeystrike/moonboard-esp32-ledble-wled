#include "boardsesh_client.h"

#include <Arduino.h>
#include <ETH.h>
#include <Preferences.h>
#include <cJSON.h>
#include <esp_websocket_client.h>
#include <esp_random.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <memory>
#include <new>

#include "app_log.h"
#include "boardsesh_protocol.h"
#include "firmware_info.h"

extern const char boardseshRoots[] asm("_binary_certs_boardsesh_roots_pem_start");

namespace
{
constexpr size_t MAX_QUEUED_BYTES = 24576;
constexpr size_t MAX_KEY = 256;
constexpr int MAX_BOARDS = 64;
constexpr char BOARDS_QUERY[] = "query MyBoards { controllerBoards { boardId uuid name boardType layoutId sizeId setIds angle } }";
constexpr char WALL_QUERY[] = "subscription Wall($id:Int!,$uuid:ID){boardNowPlaying(boardId:$id,boardUuid:$uuid){__typename ... on BoardClimbSet{climb{climbUuid frames angle seq sentAt}} ... on BoardClimbCleared{seq}}}";
constexpr char HISTORY_QUERY[] = "query History($id:Int!,$uuid:ID){boardRecentClimbs(boardId:$id,boardUuid:$uuid){climbUuid angle seq sentAt}}";
constexpr char RULES_QUERY[] = "query Rules($layout:Int!,$size:Int!,$sets:String!,$angle:Int!,$uuid:ID!){climb(boardName:\"moonboard\",layoutId:$layout,sizeId:$size,setIds:$sets,angle:$angle,climbUuid:$uuid){uuid frames characteristics}}";

using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
Json object() { return Json(cJSON_CreateObject(), cJSON_Delete); }
Json parse(const std::string &s, size_t *errorOffset = nullptr)
{
    const char *end = nullptr;
    Json result(cJSON_ParseWithLengthOpts(s.c_str(), s.size() + 1, errorOffset ? &end : nullptr, true), cJSON_Delete);
    if (errorOffset) *errorOffset = end ? static_cast<size_t>(end - s.c_str()) : 0;
    return result;
}
cJSON *field(const cJSON *o, const char *key) { return cJSON_GetObjectItemCaseSensitive(o, key); }
std::string str(const cJSON *o, const char *key)
{
    const char *v = cJSON_GetStringValue(field(o, key));
    return v ? v : "";
}
int integer(const cJSON *o, const char *key, int fallback = 0)
{
    const cJSON *v = field(o, key);
    if (!cJSON_IsNumber(v) || !std::isfinite(v->valuedouble) ||
        v->valuedouble < INT32_MIN || v->valuedouble > INT32_MAX ||
        std::floor(v->valuedouble) != v->valuedouble) return fallback;
    return v->valueint;
}
uint32_t sequence(const cJSON *o)
{
    const int seq = integer(o, "seq");
    return seq > 0 ? static_cast<uint32_t>(seq) : 0;
}
std::string stringify(const cJSON *value)
{
    char *s = cJSON_PrintUnformatted(value);
    if (!s) return {};
    std::string result(s);
    cJSON_free(s);
    return result;
}
void addString(cJSON *o, const char *key, const std::string &value)
{
    cJSON_AddStringToObject(o, key, value.c_str());
}

class Lock
{
public:
    explicit Lock(SemaphoreHandle_t mutex) : mutex_(mutex) { xSemaphoreTake(mutex_, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(mutex_); }
private:
    SemaphoreHandle_t mutex_;
};

bool validKey(const std::string &key)
{
    return !key.empty() && key.size() <= MAX_KEY &&
        std::all_of(key.begin(), key.end(), [](unsigned char c) { return c >= 33 && c <= 126; });
}

bool networkReady() { return ETH.linkUp() && ETH.localIP() != IPAddress(0, 0, 0, 0); }

std::string utcTime(time_t seconds)
{
    struct tm tm{};
    char result[24]{};
    gmtime_r(&seconds, &tm);
    strftime(result, sizeof(result), "%Y-%m-%dT%H:%M:%S", &tm);
    return result;
}

bool sendJson(esp_websocket_client_handle_t socket, const cJSON *message)
{
    const std::string data = stringify(message);
    return !data.empty() && esp_websocket_client_send_text(socket, data.data(), data.size(), pdMS_TO_TICKS(2000)) == static_cast<int>(data.size());
}

bool sendOperation(esp_websocket_client_handle_t socket, const std::string &id,
                   const char *query, Json variables = object())
{
    Json message = object();
    addString(message.get(), "id", id);
    cJSON_AddStringToObject(message.get(), "type", "subscribe");
    cJSON *payload = cJSON_AddObjectToObject(message.get(), "payload");
    cJSON_AddStringToObject(payload, "query", query);
    cJSON_AddItemToObject(payload, "variables", variables.release());
    return sendJson(socket, message.get());
}

Json boardVariables(const BoardSeshBoard &board)
{
    Json variables = object();
    cJSON_AddNumberToObject(variables.get(), "id", board.id);
    addString(variables.get(), "uuid", board.uuid);
    return variables;
}

void completeOperation(esp_websocket_client_handle_t socket, const std::string &id)
{
    Json message = object();
    addString(message.get(), "id", id);
    cJSON_AddStringToObject(message.get(), "type", "complete");
    sendJson(socket, message.get());
}
}

struct BoardSeshClient::SocketEvent
{
    int32_t code;
    std::string text;
};

bool BoardSeshClient::begin(uint8_t rows)
{
    rows_ = rows;
    Preferences prefs;
    if (prefs.begin("boardsesh", true))
    {
        const String stored = prefs.getString("config", "");
        Json saved = parse(stored.c_str());
        if (saved)
        {
            config_.key = str(saved.get(), "key");
            config_.uuid = str(saved.get(), "uuid");
            config_.boardId = integer(saved.get(), "boardId");
            config_.enabled = cJSON_IsTrue(field(saved.get(), "enabled"));
            config_.adjacent = cJSON_IsTrue(field(saved.get(), "adjacent"));
            // Existing installations with a saved key migrate to network mode.
            const cJSON *mode = field(saved.get(), "networkMode");
            config_.mode = boardseshBootMode(cJSON_IsBool(mode), cJSON_IsTrue(mode),
                cJSON_IsTrue(field(saved.get(), "hybridMode")), validKey(config_.key));
        }
        prefs.end();
    }
    if (!validKey(config_.key))
    {
        const auto mode = config_.mode;
        config_ = Config{};
        config_.mode = mode;
    }
    if (config_.boardId <= 0 || config_.uuid.empty()) config_.enabled = false;
    mutex_ = xSemaphoreCreateMutex();
    events_ = xQueueCreate(6, sizeof(SocketEvent *));
    if (!mutex_ || !events_)
    {
        if (mutex_) vSemaphoreDelete(mutex_);
        if (events_) vQueueDelete(events_);
        mutex_ = nullptr;
        events_ = nullptr;
        appLogLine("[BOARDSESH] Could not start network worker");
        return false;
    }
    activeMode_ = config_.mode;
    status_ = !networkModeActive() ? "Bluetooth mode" : config_.key.empty() ? "No key configured" : "Connecting";
    return true;
}

bool BoardSeshClient::start()
{
    if (!mutex_) return false;
    Lock lock(mutex_);
    if (networkModeActive() && config_.mode != BoardSeshOperatingMode::Bluetooth && !config_.key.empty() && !startWorkerLocked())
    {
        status_ = "Could not start network worker";
        appLogLine("[BOARDSESH] Could not start network worker");
        return false;
    }
    return true;
}

bool BoardSeshClient::startWorkerLocked()
{
    if (workerTask_) return true;
    if (xTaskCreate(taskEntry, "boardsesh", 8192, this, 1, &workerTask_) == pdPASS) return true;
    workerTask_ = nullptr;
    return false;
}

bool BoardSeshClient::save(bool enabled, bool adjacent, const std::string &newKey,
                           bool clearKey, int boardId, std::string &error)
{
    if (!mutex_) { error = "BoardSesh worker unavailable"; return false; }
    Lock lock(mutex_);
    Config candidate = config_;
    if (clearKey || !newKey.empty())
    {
        if (!clearKey && !validKey(newKey)) { error = "Invalid controller API key"; return false; }
        if (clearKey || newKey != candidate.key)
        {
            candidate = Config{};
            candidate.mode = config_.mode;
        }
        if (!clearKey)
        {
            candidate.key = newKey;
            if (candidate.mode == BoardSeshOperatingMode::Bluetooth)
                candidate.mode = BoardSeshOperatingMode::Network;
        }
    }
    else
    {
        if (!networkModeActive() || candidate.mode == BoardSeshOperatingMode::Bluetooth) { error = "Switch to BoardSesh network or hybrid mode first"; return false; }
        candidate.adjacent = adjacent;
        candidate.enabled = enabled;
        if (boardId != candidate.boardId)
        {
            auto found = std::find_if(boards_.begin(), boards_.end(), [boardId](const BoardSeshBoard &b) { return b.id == boardId; });
            if (boardId != 0 && found == boards_.end()) { error = "Select an available MoonBoard"; return false; }
            candidate.boardId = boardId;
            candidate.uuid = boardId ? found->uuid : "";
        }
        if (enabled && (!validKey(candidate.key) || candidate.boardId <= 0 || candidate.uuid.empty()))
        {
            error = "Save the API key and select a compatible MoonBoard first";
            return false;
        }
    }
    return storeConfigLocked(std::move(candidate), error);
}

bool BoardSeshClient::setOperatingMode(BoardSeshOperatingMode mode, std::string &error)
{
    if (!mutex_) { error = "BoardSesh settings unavailable"; return false; }
    Lock lock(mutex_);
    Config candidate = config_;
    candidate.mode = mode;
    return storeConfigLocked(std::move(candidate), error);
}

bool BoardSeshClient::restartRequired()
{
    if (!mutex_) return false;
    Lock lock(mutex_);
    return config_.mode != activeMode_;
}

bool BoardSeshClient::storeConfigLocked(Config candidate, std::string &error)
{
    if (networkModeActive() && candidate.mode == activeMode_ && !candidate.key.empty() && !startWorkerLocked())
    {
        error = "Could not start BoardSesh network worker";
        return false;
    }
    Json saved = object();
    addString(saved.get(), "key", candidate.key);
    addString(saved.get(), "uuid", candidate.uuid);
    cJSON_AddNumberToObject(saved.get(), "boardId", candidate.boardId);
    cJSON_AddBoolToObject(saved.get(), "enabled", candidate.enabled);
    cJSON_AddBoolToObject(saved.get(), "adjacent", candidate.adjacent);
    // Preserve compatibility with 1.6.3; older builds read hybrid as network only.
    cJSON_AddBoolToObject(saved.get(), "networkMode", candidate.mode != BoardSeshOperatingMode::Bluetooth);
    cJSON_AddBoolToObject(saved.get(), "hybridMode", candidate.mode == BoardSeshOperatingMode::Hybrid);
    const std::string json = stringify(saved.get());
    Preferences prefs;
    if (json.empty() || !prefs.begin("boardsesh", false)) { error = "Could not open BoardSesh settings"; return false; }
    const bool ok = prefs.putString("config", json.c_str()) == json.size();
    prefs.end();
    if (!ok) { error = "Could not save BoardSesh settings"; return false; }
    if (candidate.key != config_.key) boards_.clear();
    config_ = std::move(candidate);
    ++generation_;
    haveRoute_ = false;
    status_ = config_.mode != activeMode_ ? "Restart required" :
        !networkModeActive() ? "Bluetooth mode" : config_.key.empty() ? "No key configured" : "Connecting";
    error.clear();
    return true;
}

std::string BoardSeshClient::statusJson()
{
    if (!mutex_) return "{\"enabled\":false,\"keyConfigured\":false,\"status\":\"Unavailable\",\"boards\":[]}";
    Lock lock(mutex_);
    Json result = object();
    cJSON_AddBoolToObject(result.get(), "enabled", config_.enabled);
    cJSON_AddBoolToObject(result.get(), "networkMode", networkModeActive());
    cJSON_AddNumberToObject(result.get(), "operatingMode", static_cast<int>(activeMode_));
    cJSON_AddBoolToObject(result.get(), "adjacent", config_.adjacent);
    cJSON_AddBoolToObject(result.get(), "keyConfigured", !config_.key.empty());
    cJSON_AddNumberToObject(result.get(), "boardId", config_.boardId);
    addString(result.get(), "status", status_);
    cJSON *list = cJSON_AddArrayToObject(result.get(), "boards");
    for (const auto &board : boards_)
    {
        cJSON *entry = cJSON_CreateObject();
        cJSON_AddNumberToObject(entry, "id", board.id);
        addString(entry, "name", board.name);
        cJSON_AddItemToArray(list, entry);
    }
    return stringify(result.get());
}

bool BoardSeshClient::enabled(uint32_t &generation)
{
    if (!mutex_) { generation = 0; return false; }
    Lock lock(mutex_);
    generation = generation_;
    return networkModeActive() && config_.mode == activeMode_ && config_.enabled;
}

bool BoardSeshClient::takeRoute(BoardSeshRoute &route)
{
    if (!mutex_) return false;
    Lock lock(mutex_);
    if (!haveRoute_) return false;
    route = std::move(route_);
    haveRoute_ = false;
    return true;
}

void BoardSeshClient::publishRoute(const BoardSeshRoute &route)
{
    Lock lock(mutex_);
    if (route.generation != generation_ || config_.mode != activeMode_ || !config_.enabled) return;
    route_ = route;
    haveRoute_ = true;
}

void BoardSeshClient::setStatus(uint32_t generation, const char *status)
{
    bool changed = false;
    {
        Lock lock(mutex_);
        if (generation != generation_) return;
        changed = status_ != status;
        status_ = status;
    }
    if (changed) appLogPrintf("[BOARDSESH] %s\n", status);
}

void BoardSeshClient::taskEntry(void *context)
{
    static_cast<BoardSeshClient *>(context)->task();
    vTaskDelete(nullptr);
}

void BoardSeshClient::drainEvents()
{
    SocketEvent *event = nullptr;
    while (xQueueReceive(events_, &event, 0) == pdTRUE) delete event;
    frameAssembler_.reset();
    unfinishedFrameAt_ = 0;
    queuedBytes_ = 0;
    receiveFailed_ = false;
}

void BoardSeshClient::socketEvent(void *context, esp_event_base_t, int32_t code, void *data)
{
    auto &self = *static_cast<BoardSeshClient *>(context);
    if (self.receiveFailed_) return;
    std::string completed;
    if (code == WEBSOCKET_EVENT_DATA)
    {
        const auto *part = static_cast<esp_websocket_event_data_t *>(data);
        if (!part || (part->op_code != 0x1 && part->op_code != 0x0)) return;
        const auto result = self.frameAssembler_.append(part->op_code, part->payload_len,
            part->payload_offset, part->data_ptr, part->data_len, completed);
        if (result == BoardSeshFrameResult::Pending)
        {
            if (part->data_len > 0) self.unfinishedFrameAt_ = static_cast<uint32_t>(millis());
            return;
        }
        if (result != BoardSeshFrameResult::Complete)
        {
            self.receiveFailed_ = true;
            appLogPrintf("[BOARDSESH] %s frame (opcode %u, frame %d, offset %d, chunk %d)\n",
                result == BoardSeshFrameResult::TooLarge ? "Oversized" : "Invalid",
                static_cast<unsigned>(part->op_code), part->payload_len, part->payload_offset, part->data_len);
            return;
        }
        self.unfinishedFrameAt_ = 0;
    }
    auto *event = new (std::nothrow) SocketEvent{code, {}};
    if (!event) { self.receiveFailed_ = true; return; }
    if (code == WEBSOCKET_EVENT_DATA) event->text.swap(completed);
    const size_t bytes = event->text.size();
    if (self.queuedBytes_.fetch_add(bytes) + bytes > MAX_QUEUED_BYTES)
    {
        self.queuedBytes_.fetch_sub(bytes);
        delete event;
        self.receiveFailed_ = true;
        return;
    }
    if (xQueueSend(self.events_, &event, 0) != pdTRUE)
    {
        self.queuedBytes_.fetch_sub(bytes);
        delete event;
        self.receiveFailed_ = true;
    }
}

void BoardSeshClient::task()
{
    uint32_t currentGeneration = 0, lastSeq = 0, retry = 1000;
    bool discovered = false, clockStarted = false;
    std::string notBefore;
    for (;;)
    {
        Config config;
        uint32_t generation;
        {
            Lock lock(mutex_);
            if (config_.mode != activeMode_ || config_.key.empty())
            {
                workerTask_ = nullptr;
                return;
            }
            config = config_;
            generation = generation_;
        }
        if (generation != currentGeneration)
        {
            currentGeneration = generation;
            lastSeq = 0;
            retry = 1000;
            discovered = false;
            notBefore.clear();
        }
        if (!config.enabled && discovered)
        {
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }
        if (!networkReady())
        {
            setStatus(generation, "Waiting for Ethernet");
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        if (!clockStarted)
        {
            configTime(0, 0, "pool.ntp.org", "time.google.com");
            clockStarted = true;
        }
        if (time(nullptr) < 1704067200)
        {
            setStatus(generation, "Waiting for network time (TLS)");
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        const uint32_t started = millis();
        discovered = runConnection(config, generation, lastSeq, notBefore);
        if (!config.enabled && discovered) continue;
        if (millis() - started > 60000) retry = 1000;
        // Delay with jitter; configuration changes interrupt the retry.
        const uint32_t delayMs = retry / 2 + esp_random() % (retry / 2 + 1);
        retry = std::min<uint32_t>(retry * 2, 60000);
        const uint32_t until = millis() + delayMs;
        while (static_cast<int32_t>(until - millis()) > 0)
        {
            uint32_t activeGeneration;
            enabled(activeGeneration);
            if (activeGeneration != generation) break;
            vTaskDelay(pdMS_TO_TICKS(200));
        }
    }
}

bool BoardSeshClient::runConnection(const Config &config, uint32_t generation,
                                     uint32_t &lastSeq, std::string &notBefore)
{
    drainEvents();
    setStatus(generation, "Connecting to BoardSesh");
    const uint32_t freeHeap = ESP.getFreeHeap(), largest = ESP.getMaxAllocHeap();
    appLogPrintf("[BOARDSESH] Before TLS: heap %u bytes, largest block %u bytes\n",
        static_cast<unsigned>(freeHeap), static_cast<unsigned>(largest));
    // The SDK uses two 16 KiB TLS record buffers plus the WebSocket task,
    // certificates and handshake state. Defer instead of exhausting the heap.
    if (!boardseshTlsMemoryReady(freeHeap, largest))
    {
        setStatus(generation, "Insufficient RAM for TLS; retrying");
        return false;
    }
    esp_websocket_client_config_t options{};
    options.uri = "wss://ws.boardsesh.com/graphql";
    options.subprotocol = "graphql-transport-ws";
    const std::string userAgent = std::string("moonboard-esp32-ledble-wled/") + FIRMWARE_VERSION;
    options.user_agent = userAgent.c_str();
    options.cert_pem = boardseshRoots;
    options.disable_auto_reconnect = true;
    options.task_stack = 8192;
    options.buffer_size = 2048;
    options.ping_interval_sec = 20;
    options.pingpong_timeout_sec = 60;
    const auto socket = esp_websocket_client_init(&options);
    if (!socket) { setStatus(generation, "Could not allocate WebSocket"); return false; }
    if (esp_websocket_register_events(socket, WEBSOCKET_EVENT_ANY, socketEvent, this) != ESP_OK ||
        esp_websocket_client_start(socket) != ESP_OK)
    {
        esp_websocket_client_destroy(socket);
        setStatus(generation, "Could not start WebSocket");
        return false;
    }

    bool success = false, finished = false, acknowledged = false, listening = false;
    uint32_t deadline = millis() + 25000;
    BoardSeshBoard selected;
    BoardSeshRoute pending;
    std::string pendingId, pendingUuid;
    uint32_t pendingDeadline = 0;
    std::string historyData;
    uint32_t historyDeadline = 0;
    const char *failure = "WebSocket connection failed; see live log";

    auto startRoute = [&](const cJSON *climb, bool history) {
        const uint32_t seq = sequence(climb);
        if (!seq || seq <= lastSeq) return;
        if (history)
        {
            const std::string sentAt = str(climb, "sentAt");
            // Only recover recent displays made since this mode was enabled.
            // Do not relight a previous session just because it is in history.
            if (sentAt.size() < 19 || sentAt < notBefore || sentAt < utcTime(time(nullptr) - 60)) return;
        }
        lastSeq = seq;
        if (!pendingId.empty()) completeOperation(socket, pendingId);
        pendingId.clear();
        pending = BoardSeshRoute{};
        pending.generation = generation;
        pending.seq = seq;
        pending.adjacent = config.adjacent;
        if (!history)
        {
            pending.clear = !boardseshFramesToProblem(str(climb, "frames"), rows_, pending.problem);
            publishRoute(pending); // Holds can light immediately, kickers wait for rules.
            if (pending.clear) return;
        }
        pendingUuid = str(climb, "climbUuid");
        if (pendingUuid.empty() || pendingUuid.size() > 128) return;
        Json variables = object();
        cJSON_AddNumberToObject(variables.get(), "layout", selected.layoutId);
        cJSON_AddNumberToObject(variables.get(), "size", selected.sizeId);
        addString(variables.get(), "sets", selected.setIds);
        cJSON_AddNumberToObject(variables.get(), "angle", integer(climb, "angle", selected.angle));
        addString(variables.get(), "uuid", pendingUuid);
        pendingId = "rules-" + std::to_string(seq);
        pendingDeadline = millis() + 5000;
        if (!sendOperation(socket, pendingId, RULES_QUERY, std::move(variables))) finished = true;
    };

    while (!finished)
    {
        uint32_t activeGeneration;
        enabled(activeGeneration);
        if (activeGeneration != generation || !networkReady()) break;
        if (receiveFailed_) { failure = "WebSocket receive limit reached; retrying"; break; }
        const uint32_t now = millis();
        const uint32_t unfinished = unfinishedFrameAt_;
        if (unfinished && now - unfinished > 10000)
        { failure = "Incomplete WebSocket message timed out"; break; }
        if (!listening && static_cast<int32_t>(now - deadline) >= 0)
        { failure = "BoardSesh connection or board list timed out"; break; }
        if (!pendingId.empty() && static_cast<int32_t>(now - pendingDeadline) >= 0)
        {
            completeOperation(socket, pendingId);
            pendingId.clear();
            appLogLine("[BOARDSESH] Foot rules unavailable; kicker remains off");
        }
        if (!historyData.empty() && static_cast<int32_t>(now - historyDeadline) >= 0)
        {
            Json history = parse(historyData);
            historyData.clear();
            if (history) startRoute(history.get(), true);
        }
        SocketEvent *raw = nullptr;
        if (xQueueReceive(events_, &raw, pdMS_TO_TICKS(100)) != pdTRUE) continue;
        std::unique_ptr<SocketEvent> event(raw);
        queuedBytes_.fetch_sub(event->text.size());
        if (event->code == WEBSOCKET_EVENT_CONNECTED)
        {
            appLogPrintf("[BOARDSESH] TLS and WebSocket connected; heap %u bytes, largest block %u bytes\n",
                static_cast<unsigned>(ESP.getFreeHeap()), static_cast<unsigned>(ESP.getMaxAllocHeap()));
            failure = "WebSocket disconnected before authentication";
            Json init = object();
            cJSON_AddStringToObject(init.get(), "type", "connection_init");
            cJSON *payload = cJSON_AddObjectToObject(init.get(), "payload");
            addString(payload, "controllerApiKey", config.key);
            if (!sendJson(socket, init.get())) break;
            deadline = millis() + 15000;
            continue;
        }
        if (event->code != WEBSOCKET_EVENT_DATA) break;
        const size_t receivedBytes = event->text.size();
        const bool historyMessage = boardseshKeepNewestHistoryEntry(event->text);
        if (historyMessage && event->text.size() < receivedBytes)
        {
            // Release the original large allocation before cJSON allocates.
            std::string compact(event->text);
            event->text.swap(compact);
            appLogPrintf("[BOARDSESH] History reduced from %u to %u bytes\n",
                static_cast<unsigned>(receivedBytes), static_cast<unsigned>(event->text.size()));
        }
        size_t errorOffset = 0;
        Json message = parse(event->text, &errorOffset);
        if (!message)
        {
            appLogPrintf("[BOARDSESH] JSON parse failed at %u/%u bytes; heap %u bytes, largest block %u bytes\n",
                static_cast<unsigned>(errorOffset), static_cast<unsigned>(event->text.size()),
                static_cast<unsigned>(ESP.getFreeHeap()), static_cast<unsigned>(ESP.getMaxAllocHeap()));
            if (historyMessage && listening)
            {
                appLogLine("[BOARDSESH] History unavailable; live routes remain active");
                continue;
            }
            failure = "Invalid WebSocket message; retrying";
            break;
        }
        std::string().swap(event->text);
        const std::string type = str(message.get(), "type"), id = str(message.get(), "id");
        const cJSON *payload = field(message.get(), "payload");
        if (type == "ping")
        {
            Json pong = object();
            cJSON_AddStringToObject(pong.get(), "type", "pong");
            if (payload) cJSON_AddItemToObject(pong.get(), "payload", cJSON_Duplicate(payload, true));
            if (!sendJson(socket, pong.get())) break;
            continue;
        }
        if (type == "pong") continue;
        if (type == "connection_ack" && !acknowledged)
        {
            acknowledged = true;
            appLogLine("[BOARDSESH] WebSocket acknowledged; requesting board list");
            failure = "WebSocket disconnected before board list";
            if (!sendOperation(socket, "boards", BOARDS_QUERY)) break;
            deadline = millis() + 15000;
            continue;
        }
        if (type == "error" || (type == "next" && field(payload, "errors")))
        {
            if (id == "boards") { failure = "Board list unavailable; check controller API key"; break; }
            if (id == "wall") { failure = "Board feed unavailable; check board access"; break; }
            if (id == "history") appLogLine("[BOARDSESH] History unavailable; live routes remain active");
            if (!pendingId.empty() && id == pendingId)
            {
                pendingId.clear();
                appLogLine("[BOARDSESH] Foot rules unavailable; kicker remains off");
            }
            continue;
        }
        if (type == "complete")
        {
            if (id == "wall" || (id == "boards" && !listening)) break;
            if (!pendingId.empty() && id == pendingId) pendingId.clear();
            continue;
        }
        if (type != "next") continue;
        const cJSON *data = field(payload, "data");
        if (id == "boards" && !listening)
        {
            const cJSON *list = field(data, "controllerBoards");
            if (!cJSON_IsArray(list)) { failure = "Board list unavailable; check controller API key"; break; }
            std::vector<BoardSeshBoard> boards;
            const cJSON *item = nullptr;
            cJSON_ArrayForEach(item, list)
            {
                if (str(item, "boardType") != "moonboard" || boardseshRowsForLayout(integer(item, "layoutId")) != rows_) continue;
                BoardSeshBoard board;
                board.id = integer(item, "boardId");
                board.uuid = str(item, "uuid");
                board.name = str(item, "name").substr(0, 100);
                board.layoutId = integer(item, "layoutId");
                board.sizeId = integer(item, "sizeId");
                board.setIds = str(item, "setIds");
                board.angle = integer(item, "angle", 40);
                if (board.id <= 0 || board.uuid.empty() || board.uuid.size() > 128 || board.sizeId <= 0) continue;
                if (board.id == config.boardId && board.uuid == config.uuid) selected = board;
                if (boards.size() < MAX_BOARDS) boards.push_back(std::move(board));
            }
            const size_t compatibleBoards = boards.size();
            appLogPrintf("[BOARDSESH] Found %u compatible MoonBoards among %d owned boards\n",
                static_cast<unsigned>(compatibleBoards), cJSON_GetArraySize(list));
            {
                Lock lock(mutex_);
                if (generation == generation_) boards_ = std::move(boards);
            }
            if (!config.enabled)
            {
                setStatus(generation, compatibleBoards ? "Board list ready; select your MoonBoard" : "No compatible owned MoonBoard found");
                success = true;
                break;
            }
            if (!selected.id) { failure = "Selected board missing or incompatible with firmware layout"; break; }
            const bool reconnect = !notBefore.empty();
            if (!reconnect) notBefore = utcTime(time(nullptr));
            if (!sendOperation(socket, "wall", WALL_QUERY, boardVariables(selected))) break;
            listening = true;
            failure = "Disconnected; retrying";
            // Only recover missed routes after reconnecting. Old history is
            // intentionally ignored when this controller mode first starts.
            if (reconnect && !sendOperation(socket, "history", HISTORY_QUERY, boardVariables(selected))) break;
            setStatus(generation, "Listening for BoardSesh routes");
        }
        else if (id == "wall" && listening)
        {
            const cJSON *wall = field(data, "boardNowPlaying");
            const std::string eventType = str(wall, "__typename");
            if (eventType == "BoardClimbSet") startRoute(field(wall, "climb"), false);
            else if (eventType == "BoardClimbCleared")
            {
                const uint32_t seq = sequence(wall);
                if (seq <= lastSeq) continue;
                lastSeq = seq;
                if (!pendingId.empty()) completeOperation(socket, pendingId);
                pendingId.clear();
                pending = BoardSeshRoute{};
                pending.generation = generation;
                pending.seq = seq;
                pending.clear = true;
                publishRoute(pending);
            }
        }
        else if (id == "history" && listening)
        {
            const cJSON *history = field(data, "boardRecentClimbs");
            if (cJSON_IsArray(history) && cJSON_GetArraySize(history) > 0)
            {
                historyData = stringify(cJSON_GetArrayItem(history, 0));
                // Give the subscription's initial clear replay a chance to arrive.
                historyDeadline = millis() + 800;
            }
        }
        else if (!pendingId.empty() && id == pendingId && pending.seq == lastSeq)
        {
            pendingId.clear();
            const cJSON *climb = field(data, "climb");
            std::string problem;
            if (str(climb, "uuid") != pendingUuid ||
                !boardseshFramesToProblem(str(climb, "frames"), rows_, problem) ||
                (!pending.problem.empty() && pending.problem != problem))
            {
                appLogLine("[BOARDSESH] Climb details unavailable or do not match; kicker remains off");
                continue;
            }
            const cJSON *rules = field(climb, "characteristics");
            std::vector<std::string> characteristics;
            // Imported MoonBoard problems with the ordinary feet-follow-hands
            // method use null (no token). A missing field or failed query is
            // still unknown; don't infer permission from those.
            bool known = cJSON_IsArray(rules) || cJSON_IsNull(rules);
            const cJSON *rule = nullptr;
            cJSON_ArrayForEach(rule, rules)
            {
                if (!cJSON_IsString(rule)) { known = false; break; }
                characteristics.emplace_back(rule->valuestring);
            }
            pending.problem = std::move(problem);
            pending.rulesKnown = known;
            pending.allowKicker = known && boardseshAllowsKicker(characteristics);
            publishRoute(pending);
            appLogPrintf("[BOARDSESH] Foot rules: %s\n", !known ? "unknown; kicker off" : pending.allowKicker ? "kicker allowed" : "no kickboard");
        }
    }
    esp_websocket_client_stop(socket);
    esp_websocket_client_destroy(socket);
    drainEvents();
    if (!success) setStatus(generation, failure);
    return success;
}
