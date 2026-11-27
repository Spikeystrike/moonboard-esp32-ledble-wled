#include "app_log.h"

#include <Arduino.h>
#include <esp_log.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace
{
LiveLogBuffer logBuffer;
vprintf_like_t previousLogPrinter = nullptr;

// The legacy ESP-IDF WebSocket client only reports a generic disconnect in
// its event callback. Mirror selected transport error categories, never the
// raw protocol data, authentication headers or keys.
int networkLogPrinter(const char *format, va_list args)
{
    char line[256];
    va_list copy;
    va_copy(copy, args);
    std::vsnprintf(line, sizeof(line), format, copy);
    va_end(copy);
    const char *diagnostic = nullptr;
    char detail[120];
    if (std::strstr(line, "esp-tls-mbedtls:"))
    {
        const char *code = std::strstr(line, "returned -0x");
        const char *operation = std::strstr(line, "mbedtls_ssl_handshake") ? "TLS handshake" :
            std::strstr(line, "mbedtls_ssl_setup") ? "TLS setup" :
            std::strstr(line, "mbedtls_x509_crt_parse") ? "TLS certificate parsing" : nullptr;
        unsigned errorCode = 0;
        if (operation && code && std::sscanf(code, "returned -0x%x", &errorCode) == 1)
        {
            std::snprintf(detail, sizeof(detail), "[TLS] %s failed (-0x%04X)", operation, errorCode);
            diagnostic = detail;
        }
    }
    else if (std::strstr(line, "esp-tls:"))
    {
        if (std::strstr(line, "getaddrinfo()")) diagnostic = "[TLS] Hostname lookup failed";
        else if (std::strstr(line, "connect() error")) diagnostic = "[TLS] TCP connection failed";
        else if (std::strstr(line, "timeout")) diagnostic = "[TLS] Connection timed out";
    }
    else if (std::strstr(line, "TRANSPORT_WS:"))
    {
        const char *http = std::strstr(line, "HTTP/1.");
        int status = 0;
        if (http && std::sscanf(http, "HTTP/1.%*d %d", &status) == 1 && status >= 100 && status <= 599)
        {
            std::snprintf(detail, sizeof(detail), "[BOARDSESH] WebSocket upgrade HTTP status %d", status);
            diagnostic = detail;
        }
        else if (std::strstr(line, "Sec-WebSocket-Accept not found"))
            diagnostic = "[BOARDSESH] Server did not accept WebSocket upgrade";
    }
    if (diagnostic) logBuffer.append(static_cast<uint32_t>(millis()), diagnostic);
    return previousLogPrinter ? previousLogPrinter(format, args) : std::vprintf(format, args);
}

void publish(const char *message)
{
    Serial.println(message);
    logBuffer.append(static_cast<uint32_t>(millis()), message);
}
} // namespace

void appLogEnableNetworkDiagnostics()
{
    previousLogPrinter = esp_log_set_vprintf(networkLogPrinter);
}

void appLogLine(const char *message)
{
    publish(message == nullptr ? "" : message);
}

void appLogPrintf(const char *format, ...)
{
    char message[256];
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);
    message[sizeof(message) - 1] = '\0';

    size_t length = std::strlen(message);
    while (
        length > 0 &&
        (message[length - 1] == '\r' || message[length - 1] == '\n'))
    {
        message[--length] = '\0';
    }
    publish(message);
}

LiveLogBuffer &appLogBuffer()
{
    return logBuffer;
}
