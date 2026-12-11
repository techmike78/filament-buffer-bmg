#include "bmg_logs.h"

#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <stdio.h>

namespace {

constexpr unsigned kMaxSockets = 7;
constexpr unsigned kQueueSize = 32;

struct Event {
  uint32_t seq;
  uint64_t timeMs;
  LogEvent type;
  const char* detail;
  bool outAHigh;
  bool outBHigh;
};

struct Delivery {
  httpd_handle_t server;
  TaskHandle_t dispatcher;
  Event event;
};

QueueHandle_t queue = nullptr;
uint32_t sequence = 0;

const char* eventName(LogEvent type) {
  switch (type) {
    case LogEvent::Mode: return "mode";
    case LogEvent::Hall: return "hall";
    case LogEvent::DriveStart: return "drive_start";
    case LogEvent::DriveStop: return "drive_stop";
    case LogEvent::AutoArmed: return "auto_armed";
    case LogEvent::AutoDisarmed: return "auto_disarmed";
    case LogEvent::FeedTimeout: return "feed_timeout";
    case LogEvent::DriverError: return "driver_error";
  }
  return "";
}

esp_err_t subscribe(httpd_req_t* request) {
  if (request->method == HTTP_GET) {
    // Сокет медленного подписчика закрывается при тайм-ауте отправки.
    const timeval timeout{0, 200000};
    return setsockopt(httpd_req_to_sockfd(request), SOL_SOCKET, SO_SNDTIMEO,
                      &timeout, sizeof(timeout)) == 0 ? ESP_OK : ESP_FAIL;
  }
  // Клиент подписывается через handshake. Команд в прикладных кадрах нет.
  return ESP_FAIL;
}

// Сериализация и отправка выполняются в задаче HTTP-сервера.
void broadcast(void* argument) {
  const auto& delivery = *static_cast<const Delivery*>(argument);
  const auto& event = delivery.event;
  const auto seq = static_cast<unsigned long>(event.seq);
  const auto ms = static_cast<unsigned long long>(event.timeMs);
  char json[192];
  const int length = event.type == LogEvent::Hall
    ? snprintf(json, sizeof(json),
               "{\"seq\":%lu,\"uptime_ms\":%llu,\"type\":\"hall\",\"out_a\":\"%s\",\"out_b\":\"%s\"}",
               seq, ms, event.outAHigh ? "HIGH" : "LOW", event.outBHigh ? "HIGH" : "LOW")
    : snprintf(json, sizeof(json),
               "{\"seq\":%lu,\"uptime_ms\":%llu,\"type\":\"%s\",\"detail\":\"%s\"}",
               seq, ms, eventName(event.type), event.detail);

  int sockets[kMaxSockets];
  size_t count = kMaxSockets;
  if (length > 0 && static_cast<size_t>(length) < sizeof(json) &&
      httpd_get_client_list(delivery.server, &count, sockets) == ESP_OK) {
    httpd_ws_frame_t frame{};
    frame.type = HTTPD_WS_TYPE_TEXT;
    frame.payload = reinterpret_cast<uint8_t*>(json);
    frame.len = length;
    for (size_t i = 0; i < count; ++i) {
      if (httpd_ws_get_fd_info(delivery.server, sockets[i]) == HTTPD_WS_CLIENT_WEBSOCKET &&
          httpd_ws_send_frame_async(delivery.server, sockets[i], &frame) != ESP_OK) {
        httpd_sess_trigger_close(delivery.server, sockets[i]);
      }
    }
  }
  xTaskNotifyGive(delivery.dispatcher);
}

// В очереди работ HTTP находится не более одного события из буфера журнала.
void dispatch(void* argument) {
  Delivery delivery{argument, xTaskGetCurrentTaskHandle(), {}};
  for (;;) {
    if (xQueueReceive(queue, &delivery.event, portMAX_DELAY) == pdTRUE &&
        httpd_queue_work(delivery.server, broadcast, &delivery) == ESP_OK) {
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
  }
}

void enqueue(LogEvent type, const char* detail, bool outAHigh = false, bool outBHigh = false) {
  if (queue == nullptr) {
    return;
  }
  const Event event{++sequence, static_cast<uint64_t>(esp_timer_get_time() / 1000),
                    type, detail, outAHigh, outBHigh};
  // Переполнение оставляет разрыв в seq и не задерживает управление приводом.
  xQueueSend(queue, &event, 0);
}

}  // namespace

bool beginBmgLogs(httpd_handle_t server, unsigned maxSockets) {
  if (maxSockets > kMaxSockets) {
    return false;
  }
  const httpd_uri_t logs{
    .uri = "/ws/logs", .method = HTTP_GET, .handler = subscribe, .user_ctx = nullptr,
    .is_websocket = true
  };
  if (httpd_register_uri_handler(server, &logs) != ESP_OK) {
    return false;
  }
  queue = xQueueCreate(kQueueSize, sizeof(Event));
  if (queue == nullptr) {
    return false;
  }
  if (xTaskCreate(dispatch, "bmg_logs", 2304, server, tskIDLE_PRIORITY + 1, nullptr) != pdPASS) {
    vQueueDelete(queue);
    queue = nullptr;
    return false;
  }
  return true;
}

void logBmgEvent(LogEvent type, const char* detail) {
  enqueue(type, detail);
}

void logBmgHall(bool outAHigh, bool outBHigh) {
  enqueue(LogEvent::Hall, "", outAHigh, outBHigh);
}
