#pragma once

#include <esp_http_server.h>

enum class LogEvent {
  Mode, Hall, DriveStart, DriveStop, AutoArmed, AutoDisarmed, FeedTimeout, DriverError
};

bool beginBmgLogs(httpd_handle_t server, unsigned maxSockets);

// Деталь события задаётся строковым литералом без кавычек и управляющих символов.
void logBmgEvent(LogEvent type, const char* detail);
void logBmgHall(bool outAHigh, bool outBHigh);
