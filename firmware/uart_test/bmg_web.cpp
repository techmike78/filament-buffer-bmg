#include "bmg_web.h"

#include <esp_http_server.h>
#include <esp_netif.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <lwip/sockets.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bmg_logs.h"
#include "bmg_access_point.h"
#include "bmg_build_info.h"
#include "bmg_web_page.h"

namespace {

portMUX_TYPE stateLock = portMUX_INITIALIZER_UNLOCKED;
BmgWebStatus latest{};
uint32_t requestedId = 0;
uint32_t completedId = 0;
enum class Setting {
  Direction, HallInversion, AutoReadyAtStop, AutoStartInNeutral,
  AutoFeedSpeed, ManualFeedSpeed, Mode, ResetFilament
};
Setting requestedSetting = Setting::Direction;
uint32_t requestedValue = 0;
bool settingSaved = false;

const char* asJson(bool value) {
  return value ? "true" : "false";
}

const char* motionName(DriveMotion motion) {
  switch (motion) {
    case DriveMotion::Stopped: return "stopped";
    case DriveMotion::Feed: return "feed";
    case DriveMotion::Retract: return "retract";
    case DriveMotion::Diagnostic: return "diagnostic";
  }
  return "stopped";
}

const char* autoStatusName(AutoStatus status) {
  switch (status) {
    case AutoStatus::Manual: return "manual";
    case AutoStatus::WaitingForNeutral: return "waiting_for_neutral";
    case AutoStatus::Ready: return "ready";
    case AutoStatus::Feeding: return "feeding";
    case AutoStatus::WaitingForRelease: return "waiting_for_release";
    case AutoStatus::Unavailable: return "unavailable";
  }
  return "manual";
}

const char* linkName(DriverLink link) {
  switch (link) {
    case DriverLink::Unknown: return "unknown";
    case DriverLink::Connected: return "connected";
    case DriverLink::NoReply: return "no_reply";
    case DriverLink::UnexpectedVersion: return "unexpected_version";
  }
  return "unknown";
}

// Отличает трафик резервной сети от запросов через обычный Wi-Fi.
bool requestViaAccessPoint(httpd_req_t* request) {
  esp_netif_t* accessPoint = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
  if (accessPoint == nullptr || !esp_netif_is_netif_up(accessPoint)) {
    return false;
  }
  sockaddr_storage local{};
  socklen_t length = sizeof(local);
  if (getsockname(httpd_req_to_sockfd(request), reinterpret_cast<sockaddr*>(&local), &length) != 0) {
    return false;
  }

  const void* ipv4 = nullptr;
  if (local.ss_family == AF_INET) {
    ipv4 = &reinterpret_cast<const sockaddr_in&>(local).sin_addr;
  } else if (local.ss_family == AF_INET6) {
    const auto& address = reinterpret_cast<const sockaddr_in6&>(local).sin6_addr;
    if (IN6_IS_ADDR_V4MAPPED(&address)) {
      ipv4 = address.s6_addr + 12;
    }
  }
  char ip[INET_ADDRSTRLEN];
  return ipv4 != nullptr && inet_ntop(AF_INET, ipv4, ip, sizeof(ip)) != nullptr &&
         strcmp(ip, kBmgAccessPointHost) == 0;
}

esp_err_t redirectToPortal(httpd_req_t* request) {
  httpd_resp_set_status(request, "302 Found");
  httpd_resp_set_hdr(request, "Location", kBmgAccessPointUrl);
  httpd_resp_set_hdr(request, "Cache-Control", "no-store");
  return httpd_resp_send(request, "", 0);
}

esp_err_t unknownPath(httpd_req_t* request, httpd_err_code_t error) {
  if ((request->method == HTTP_GET || request->method == HTTP_HEAD) && requestViaAccessPoint(request)) {
    return redirectToPortal(request);
  }
  return httpd_resp_send_err(request, error, "Not found");
}

esp_err_t page(httpd_req_t* request) {
  if (requestViaAccessPoint(request) && httpd_req_get_hdr_value_len(request, "Host") != 0) {
    char host[sizeof(kBmgAccessPointHost) + 3];
    if (httpd_req_get_hdr_value_str(request, "Host", host, sizeof(host)) != ESP_OK) {
      return redirectToPortal(request);
    }
    char* port = strchr(host, ':');
    if (port != nullptr && strcmp(port, ":80") == 0) {
      *port = '\0';
    }
    if (strcmp(host, kBmgAccessPointHost) != 0) {
      return redirectToPortal(request);
    }
  }
  httpd_resp_set_type(request, "text/html; charset=utf-8");
  httpd_resp_set_hdr(request, "Cache-Control", "no-store");
  return httpd_resp_send(request, kBmgWebPage, HTTPD_RESP_USE_STRLEN);
}

esp_err_t status(httpd_req_t* request) {
  portENTER_CRITICAL(&stateLock);
  const BmgWebStatus snapshot = latest;
  const uint32_t id = completedId;
  const bool saved = settingSaved;
  const bool pending = requestedId != completedId;
  portEXIT_CRITICAL(&stateLock);

  char json[640];
  snprintf(json, sizeof(json),
           "{\"mode\":\"%s\",\"out_a\":\"%s\",\"out_b\":\"%s\",\"motion\":\"%s\","
           "\"auto_status\":\"%s\",\"direction_inverted\":%s,\"direction_editable\":%s,"
           "\"hall_inputs_inverted\":%s,\"feed_hall\":\"%s\",\"auto_ready_at_stop\":%s,"
           "\"auto_start_in_neutral\":%s,"
           "\"mode_editable\":%s,\"build_version\":\"%s\","
           "\"setting_pending\":%s,\"setting_id\":%lu,\"setting_saved\":%s,"
           "\"driver_link\":\"%s\",\"feed_hz\":%lu,\"manual_feed_hz\":%lu,\"min_feed_hz\":%lu,\"max_feed_hz\":%lu,"
           "\"max_manual_feed_hz\":%lu,"
           "\"steps_per_mm\":%lu,\"uptime_ms\":%llu,\"filament_mm\":%.3f}",
           snapshot.automatic ? "AUTO" : "MANUAL",
           snapshot.hallAHigh ? "HIGH" : "LOW", snapshot.hallBHigh ? "HIGH" : "LOW",
           motionName(snapshot.motion), autoStatusName(snapshot.autoStatus),
           asJson(snapshot.directionInverted), asJson(snapshot.directionEditable),
           asJson(snapshot.hallInputsInverted), snapshot.hallInputsInverted ? "OUT A" : "OUT B",
           asJson(snapshot.autoReadyAtStop), asJson(snapshot.autoStartInNeutral),
           asJson(snapshot.modeEditable),
           kBmgBuildVersion,
           asJson(pending), static_cast<unsigned long>(id), asJson(saved),
           linkName(snapshot.driverLink), static_cast<unsigned long>(snapshot.autoFeedHz),
           static_cast<unsigned long>(snapshot.manualFeedHz),
           static_cast<unsigned long>(kMinFeedHz), static_cast<unsigned long>(kMaxFeedHz),
           static_cast<unsigned long>(kMaxManualFeedHz),
           static_cast<unsigned long>(kStepsPerMm), static_cast<unsigned long long>(snapshot.uptimeMs),
           snapshot.filamentMm);
  httpd_resp_set_type(request, "application/json");
  httpd_resp_set_hdr(request, "Cache-Control", "no-store");
  return httpd_resp_send(request, json, HTTPD_RESP_USE_STRLEN);
}

esp_err_t queueSetting(httpd_req_t* request, Setting setting) {
  // Обычная форма с другого сайта не может добавить этот заголовок.
  char marker[8];
  if (httpd_req_get_hdr_value_str(request, "X-BMG-Settings", marker, sizeof(marker)) != ESP_OK ||
      strcmp(marker, "1") != 0) {
    httpd_resp_set_status(request, "403 Forbidden");
    return httpd_resp_sendstr(request, "Missing settings header");
  }
  char body[5]{};
  const bool binary = setting != Setting::AutoFeedSpeed && setting != Setting::ManualFeedSpeed;
  if (request->content_len == 0 || request->content_len >= sizeof(body) ||
      (binary && request->content_len != 1)) {
    return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid setting length");
  }
  size_t received = 0;
  while (received < request->content_len) {
    const int bytes = httpd_req_recv(request, body + received, request->content_len - received);
    if (bytes <= 0) {
      return ESP_FAIL;
    }
    received += bytes;
  }
  if (strspn(body, "0123456789") != received) {
    return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Expected an integer");
  }
  const uint32_t value = strtoul(body, nullptr, 10);
  const uint32_t maxFeedHz = setting == Setting::ManualFeedSpeed ? kMaxManualFeedHz : kMaxFeedHz;
  if ((binary ? value > 1 : value < kMinFeedHz || value > maxFeedHz) ||
      (setting == Setting::ResetFilament && value != 1)) {
    return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Value outside settings range");
  }

  portENTER_CRITICAL(&stateLock);
  const bool editable = setting == Setting::Mode ? latest.modeEditable : latest.directionEditable;
  const bool available = editable && requestedId == completedId;
  if (available) {
    requestedSetting = setting;
    requestedValue = value;
    ++requestedId;
  }
  const uint32_t id = requestedId;
  portEXIT_CRITICAL(&stateLock);
  if (!available) {
    httpd_resp_set_status(request, "409 Conflict");
    return httpd_resp_sendstr(request, "Motor or settings busy");
  }

  char json[32];
  snprintf(json, sizeof(json), "{\"setting_id\":%lu}", static_cast<unsigned long>(id));
  httpd_resp_set_status(request, "202 Accepted");
  httpd_resp_set_type(request, "application/json");
  return httpd_resp_sendstr(request, json);
}

esp_err_t changeDirection(httpd_req_t* request) {
  return queueSetting(request, Setting::Direction);
}

esp_err_t changeHallInversion(httpd_req_t* request) {
  return queueSetting(request, Setting::HallInversion);
}

esp_err_t changeAutoReadyAtStop(httpd_req_t* request) {
  return queueSetting(request, Setting::AutoReadyAtStop);
}

esp_err_t changeAutoStartInNeutral(httpd_req_t* request) {
  return queueSetting(request, Setting::AutoStartInNeutral);
}

esp_err_t changeFeedSpeed(httpd_req_t* request) {
  return queueSetting(request, Setting::AutoFeedSpeed);
}

esp_err_t changeManualSpeed(httpd_req_t* request) {
  return queueSetting(request, Setting::ManualFeedSpeed);
}

esp_err_t changeMode(httpd_req_t* request) {
  return queueSetting(request, Setting::Mode);
}

esp_err_t resetFilament(httpd_req_t* request) {
  return queueSetting(request, Setting::ResetFilament);
}

}  // namespace

bool beginBmgWeb() {
  const httpd_uri_t routes[] = {
    {.uri = "/", .method = HTTP_GET, .handler = page, .user_ctx = nullptr},
    {.uri = "/api/status", .method = HTTP_GET, .handler = status, .user_ctx = nullptr},
    {.uri = "/api/settings/direction", .method = HTTP_POST, .handler = changeDirection, .user_ctx = nullptr},
    {.uri = "/api/settings/hall-inversion", .method = HTTP_POST, .handler = changeHallInversion, .user_ctx = nullptr},
    {.uri = "/api/settings/auto-ready-at-stop", .method = HTTP_POST, .handler = changeAutoReadyAtStop, .user_ctx = nullptr},
    {.uri = "/api/settings/auto-start-in-neutral", .method = HTTP_POST, .handler = changeAutoStartInNeutral, .user_ctx = nullptr},
    {.uri = "/api/settings/feed-speed", .method = HTTP_POST, .handler = changeFeedSpeed, .user_ctx = nullptr},
    {.uri = "/api/settings/manual-speed", .method = HTTP_POST, .handler = changeManualSpeed, .user_ctx = nullptr},
    {.uri = "/api/settings/mode", .method = HTTP_POST, .handler = changeMode, .user_ctx = nullptr},
    {.uri = "/api/settings/filament-reset", .method = HTTP_POST, .handler = resetFilament, .user_ctx = nullptr},
  };
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.lru_purge_enable = true;
  config.recv_wait_timeout = 2;
  config.send_wait_timeout = 2;
  config.max_uri_handlers = sizeof(routes) / sizeof(routes[0]) + 1;  // Дополнительный маршрут WebSocket.
  httpd_handle_t server = nullptr;
  if (httpd_start(&server, &config) != ESP_OK) {
    return false;
  }
  for (const auto& route : routes) {
    if (httpd_register_uri_handler(server, &route) != ESP_OK) {
      httpd_stop(server);
      return false;
    }
  }
  if (httpd_register_err_handler(server, HTTPD_404_NOT_FOUND, unknownPath) != ESP_OK ||
      !beginBmgLogs(server, config.max_open_sockets)) {
    httpd_stop(server);
    return false;
  }
  return true;
}

// Записывает настройки в цикле управления. Сетевая задача читает копию состояния.
void updateBmgWeb(BmgWebStatus snapshot, bool (*setDirectionInverted)(bool),
                  bool (*setHallInputsInverted)(bool),
                  bool (*setAutoReadyAtStop)(bool),
                  bool (*setAutoStartInNeutral)(bool),
                  bool (*setFeedHz)(bool, uint32_t), bool (*setAutomaticMode)(bool),
                  bool (*resetFilamentTotal)()) {
  portENTER_CRITICAL(&stateLock);
  const uint32_t id = requestedId;
  const bool pending = id != completedId;
  const Setting setting = requestedSetting;
  const uint32_t value = requestedValue;
  latest = snapshot;
  portEXIT_CRITICAL(&stateLock);
  if (!pending) {
    return;
  }

  bool saved = false;
  switch (setting) {
    case Setting::Direction:
      saved = snapshot.directionEditable && setDirectionInverted(value != 0);
      break;
    case Setting::HallInversion:
      saved = snapshot.directionEditable && setHallInputsInverted(value != 0);
      break;
    case Setting::AutoReadyAtStop:
      saved = snapshot.directionEditable && setAutoReadyAtStop(value != 0);
      break;
    case Setting::AutoStartInNeutral:
      saved = snapshot.directionEditable && setAutoStartInNeutral(value != 0);
      break;
    case Setting::AutoFeedSpeed:
    case Setting::ManualFeedSpeed:
      saved = snapshot.directionEditable && setFeedHz(setting == Setting::AutoFeedSpeed, value);
      break;
    case Setting::Mode:
      saved = snapshot.modeEditable && setAutomaticMode(value != 0);
      break;
    case Setting::ResetFilament:
      saved = snapshot.directionEditable && resetFilamentTotal();
      break;
  }
  portENTER_CRITICAL(&stateLock);
  if (saved) {
    switch (setting) {
      case Setting::Direction:
        latest.directionInverted = value != 0;
        break;
      case Setting::HallInversion:
        if (latest.hallInputsInverted != (value != 0) && latest.automatic) {
          latest.autoStatus = AutoStatus::WaitingForNeutral;
        }
        latest.hallInputsInverted = value != 0;
        break;
      case Setting::AutoReadyAtStop:
        latest.autoReadyAtStop = value != 0;
        break;
      case Setting::AutoStartInNeutral:
        latest.autoStartInNeutral = value != 0;
        break;
      case Setting::AutoFeedSpeed:
        latest.autoFeedHz = value;
        break;
      case Setting::ManualFeedSpeed:
        latest.manualFeedHz = value;
        break;
      case Setting::Mode:
        if (latest.automatic != (value != 0)) {
          latest.automatic = value != 0;
          latest.autoStatus = latest.automatic ? AutoStatus::WaitingForNeutral : AutoStatus::Manual;
          latest.modeEditable = false;
          latest.directionEditable = false;
        }
        break;
      case Setting::ResetFilament:
        latest.filamentMm = 0;
        break;
    }
  }
  completedId = id;
  settingSaved = saved;
  portEXIT_CRITICAL(&stateLock);
}
