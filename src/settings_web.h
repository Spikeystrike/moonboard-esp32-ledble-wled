#pragma once

#include <WebServer.h>

#include <functional>
#include <string>

#include "ble_identity.h"
#include "boardsesh_client.h"
#include "live_log.h"
#include "ota_auth.h"
#include "runtime_settings.h"
#include "web_session.h"

class SettingsWebServer
{
public:
    using ApplySettingsHandler = std::function<bool(
        const RuntimeSettings &,
        std::string &)>;
    using TestLedHandler = std::function<bool(uint16_t, std::string &)>;
    using AllOffHandler = std::function<void()>;

    SettingsWebServer();

    void begin(
        RuntimeSettings *settings,
        LiveLogBuffer *liveLog,
        const char *boardName,
        uint8_t boardRows,
        const BleDeviceIdentity &bleIdentity,
        BoardSeshClient *boardsesh,
        ApplySettingsHandler applySettings,
        TestLedHandler testLed,
        AllOffHandler allOff);
    void handleClient();

private:
    void handleConfig();
    void handleBoardSeshPage();
    void handleBoardSeshStatus();
    void handleBoardSeshSave();
    void handleLogs();
    void handleSettingsUpdate();
    void handleConfigurationRestore();
    void handleMappingUpdate();
    void handleMappingListUpdate();
    void handleTestLed();
    void handleOtaPage();
    void handleOtaSetup();
    void handleOtaLogin();
    void handleOtaLogout();
    void handleOtaPasswordChange();
    void handleOtaUploadData();
    void handleOtaUploadComplete();
    void sendOtaSetupPage(
        const std::string &englishMessage,
        const std::string &germanMessage,
        int statusCode,
        bool boardsesh = false);
    void sendOtaLoginPage(
        const std::string &englishMessage,
        const std::string &germanMessage,
        int statusCode,
        bool boardsesh = false);
    void sendOtaUploadPage(
        const std::string &englishMessage,
        const std::string &germanMessage,
        int statusCode);
    void sendOtaMessagePage(
        const std::string &englishTitle,
        const std::string &germanTitle,
        const std::string &englishMessage,
        const std::string &germanMessage,
        int statusCode);
    void sendOtaHtml(
        const std::string &englishTitle,
        const std::string &germanTitle,
        const std::string &content,
        int statusCode);
    void sendOtaHtml(
        const std::string &englishTitle,
        const std::string &germanTitle,
        const char *content,
        size_t contentLength,
        int statusCode);
    void beginOtaSession();
    bool hasValidOtaSession(bool refresh = true, bool diagnose = false);
    void sendSignInSuccess(bool boardsesh);
    void sendAdminSignIn(bool boardsesh);
    void sendResult(bool success, const std::string &message);

    bool parseUnsignedArg(
        const char *name,
        uint32_t maximum,
        uint32_t &value,
        std::string &error);
    bool parseSettingsArgs(
        RuntimeSettings &candidate,
        std::string &error);

    WebServer server_;
    RuntimeSettings *settings_;
    LiveLogBuffer *liveLog_;
    const char *boardName_;
    uint8_t boardRows_;
    BleDeviceIdentity bleIdentity_;
    BoardSeshClient *boardsesh_ = nullptr;
    ApplySettingsHandler applySettings_;
    TestLedHandler testLed_;
    AllOffHandler allOff_;
    OtaAuthStore otaAuth_;
    std::string otaSetupToken_;
    WebSession otaSession_;
    bool otaUploadAuthorized_;
    bool otaUploadStarted_;
    bool otaUploadSucceeded_;
    std::string otaUploadError_;
    size_t otaUploadSize_;
    bool otaRestartPending_;
    bool controllerRestartPending_ = false;
    uint32_t otaRestartStartedAtMs_;
};
