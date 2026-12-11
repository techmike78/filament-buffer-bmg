#include <Arduino.h>
#include <ArduinoOTA.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <WiFi.h>
#include <errno.h>
#include <esp_timer.h>
#include <stdlib.h>
#include <string.h>

#include "auto_feed.h"
#include "bmg_access_point.h"
#include "bmg_logs.h"
#include "bmg_web.h"
#include "bmg_wifi_config.h"
#include "manual_jog.h"
#include "mode_button.h"

// Выводы ESP32-S3 Zero.
#ifdef BMG_PCB_PINOUT
constexpr int kDriverRx = 4;     // Вход UART от общей линии PDN_UART TMC2209.
constexpr int kDriverTx = 5;     // Выход UART на ту же линию через 1 кОм.
constexpr int kStepPin = 3;      // Импульсы шага на вход STEP драйвера.
constexpr int kDirPin = 2;       // Высокий уровень DIR для подачи, низкий для выгрузки.
#else
constexpr int kDriverRx = 12;    // Вход UART от общей линии PDN_UART TMC2209.
constexpr int kDriverTx = 11;    // Выход UART на ту же линию через 1 кОм.
constexpr int kStepPin = 4;      // Импульсы шага на вход STEP драйвера.
constexpr int kDirPin = 5;       // Высокий уровень DIR для подачи, низкий для выгрузки.
#endif
constexpr int kEnablePin = 6;    // Разрешение двигателя, активное при LOW.
constexpr int kHallAPin = 7;     // OUT A со стороны BMG, активный LOW.
constexpr int kHallBPin = 8;     // OUT B со стороны принтера, активный LOW.
constexpr int kFeedPin = 9;      // Левая кнопка подачи, активный LOW.
constexpr int kStopPin = 1;      // Средняя кнопка остановки и смены режима, активный LOW.
constexpr int kRetractPin = 13;  // Правая кнопка выгрузки, активный LOW.
constexpr int kStatusLed = 21;   // Вывод встроенного адресного RGB-светодиода.
constexpr auto kStatusLedOrder = LED_COLOR_ORDER_GRB;  // Порядок каналов на этой плате.

// Параметры привода BMG.
constexpr uint32_t kDefaultFeedHz = 800;    // Начальная частота STEP в AUTO, Гц.
constexpr uint32_t kDefaultManualFeedHz = kMaxManualFeedHz;
constexpr uint32_t kDriverPollMs = 150;    // Интервал проверки драйвера в движении, мс.
constexpr int kTravelSteps = 10 * kStepsPerMm;  // Число импульсов на один ход пробы 10 мм.
constexpr uint8_t kMotionCurrentScale = 11;    // Уставка около 0,367 А RMS на фазу.

// Протокол UART и адреса регистров TMC2209.
constexpr uint32_t kDriverBaud = 57600;     // Скорость UART драйвера, бод.
constexpr uint32_t kReplyTimeoutMs = 30;   // Предельное ожидание ответа, мс.
constexpr uint8_t kSync = 0x05;            // Синхробайт телеграммы UART.
constexpr uint8_t kMasterAddress = 0xFF;   // Адрес контроллера в ответе драйвера.
constexpr uint8_t kMotionAddress = 0;      // Адрес рабочего драйвера на макетке.
constexpr uint8_t kTmc2209Version = 0x21;  // Ожидаемое поле VERSION из IOIN.
constexpr uint8_t kIoinRegister = 0x06;       // IOIN: уровни входов и версия микросхемы.
constexpr uint8_t kGconfRegister = 0x00;      // GCONF: общие настройки привода.
constexpr uint8_t kGstatRegister = 0x01;      // GSTAT: признаки сброса и ошибок.
constexpr uint8_t kIfcntRegister = 0x02;      // IFCNT: счётчик принятых записей UART.
constexpr uint8_t kIholdIrunRegister = 0x10;  // IHOLD_IRUN: токи движения и удержания.
constexpr uint8_t kVactualRegister = 0x22;    // VACTUAL: скорость встроенного генератора шагов.
constexpr uint8_t kMscntRegister = 0x6A;      // MSCNT: позиция в таблице микрошагов.
constexpr uint8_t kChopconfRegister = 0x6C;   // CHOPCONF: режим ШИМ тока и деление шага.
constexpr uint8_t kDrvStatusRegister = 0x6F;  // DRV_STATUS: состояние силовой части.
constexpr uint32_t kEnnBit = 1U << 0;   // Бит уровня ENN в IOIN.
constexpr uint32_t kStepBit = 1U << 7;  // Бит уровня STEP в IOIN.
constexpr uint32_t kDirBit = 1U << 9;   // Бит уровня DIR в IOIN.

ManualJog manualJog;
AutoFeed autoFeed;
ModeButton modeButton;
bool automaticMode = true;
AutoArmCondition autoArming = AutoArmCondition::Neutral;
bool autoReadyAtStop = true;
bool autoStartInNeutral = false;
Preferences controlSettings;
bool controlSettingsOpen = false;
bool manualButtonsInverted = false;
bool hallInputsInverted = false;
DriveMotion driveMotion = DriveMotion::Stopped;
DriverLink driverLink = DriverLink::Unknown;
uint32_t autoFeedHz = kDefaultFeedHz;
uint32_t manualFeedHz = kDefaultManualFeedHz;
int64_t filamentStepMicros = 0;
int64_t savedFilamentStepMicros = 0;
int64_t motionStartedUs = 0;
uint32_t motionFrequencyHz = 0;
bool webStarted = false;
constexpr char kHoldSettingKey[] = "hold-ms";  // Ключ порога удержания в NVS.
constexpr char kButtonsInversionKey[] = "dir-inverted";  // Совместимость с прежним ключом NVS.
constexpr char kHallInversionKey[] = "hall-inverted";
constexpr char kAutoReadyAtStopKey[] = "auto-ready-stop";
constexpr char kAutoStartInNeutralKey[] = "auto-early";
constexpr char kFeedFrequencyKey[] = "feed-hz";
constexpr char kManualFrequencyKey[] = "manual-hz";
constexpr char kFilamentTotalKey[] = "fil-step-us";
constexpr char kNetworkName[] = "bmg-feeder";  // Имя устройства для DHCP и OTA через mDNS.
constexpr uint32_t kWifiRetryMs = 15000;
DNSServer captiveDns;
bool accessPointActive = false;
uint32_t stationDisconnectedAt = 0;
uint32_t stationLastAttempt = 0;

// Считает CRC телеграммы TMC2209 по разделам 4.1.2 и 4.2 паспорта драйвера.
uint8_t crc8(const uint8_t* data, size_t length) {
  uint8_t crc = 0;
  for (size_t i = 0; i < length; ++i) {
    uint8_t byte = data[i];
    for (int bit = 0; bit < 8; ++bit) {
      const bool feedback = ((crc >> 7) ^ byte) & 1;
      crc <<= 1;
      if (feedback) {
        crc ^= 0x07;
      }
      byte >>= 1;
    }
  }
  return crc;
}

// Читает регистр по UART, проверяет CRC и при запросе отмечает эхо команды.
bool readRegister(uint8_t address, uint8_t reg, uint32_t& value, bool* echo) {
  uint8_t query[] = {kSync, address, reg, 0};
  query[3] = crc8(query, sizeof(query) - 1);

  while (Serial1.available()) {
    Serial1.read();
  }
  Serial1.write(query, sizeof(query));

  uint8_t received[32];
  size_t count = 0;
  constexpr size_t kReplyLength = 8;  // Длина ответа на чтение регистра в байтах.
  if (echo != nullptr) {
    *echo = false;
  }
  const uint32_t started = millis();
  while (millis() - started < kReplyTimeoutMs && count < sizeof(received)) {
    const int byte = Serial1.read();
    if (byte < 0) {
      delay(1);
      continue;
    }

    received[count++] = static_cast<uint8_t>(byte);
    // TX и RX соединены. Перед ответом может прийти эхо четырёхбайтового запроса.
    if (echo != nullptr && count == sizeof(query)) {
      *echo = memcmp(received, query, sizeof(query)) == 0;
    }
    if (count < kReplyLength) {
      continue;
    }
    const uint8_t* reply = received + count - kReplyLength;
    if (reply[0] != kSync || reply[1] != kMasterAddress ||
        reply[2] != reg || crc8(reply, 7) != reply[7]) {
      continue;
    }

    value = (uint32_t(reply[3]) << 24) | (uint32_t(reply[4]) << 16) |
            (uint32_t(reply[5]) << 8) | uint32_t(reply[6]);
    delayMicroseconds(100);  // Даём PDN_UART отпустить линию после ответа.
    return true;
  }
  return false;
}

// Отправляет телеграмму записи регистра рабочему драйверу.
void writeMotionRegister(uint8_t reg, uint32_t value) {
  uint8_t message[] = {
    kSync, kMotionAddress, static_cast<uint8_t>(reg | 0x80),
    static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16),
    static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value), 0
  };
  message[7] = crc8(message, 7);
  Serial1.write(message, sizeof(message));
  Serial1.flush(true);
  delay(3);
}

// Обновляет состояние связи и журналирует изменения при ошибке.
void updateDriverLink(DriverLink link) {
  if (link == driverLink) {
    return;
  }
  driverLink = link;
  if (link == DriverLink::NoReply) {
    logBmgEvent(LogEvent::DriverError, "no_reply");
  } else if (link == DriverLink::UnexpectedVersion) {
    logBmgEvent(LogEvent::DriverError, "unexpected_version");
  }
}

// Сверяет уровни ENN, STEP и DIR по IOIN с ожидаемыми.
bool checkDriverInputs(uint32_t expected) {
  uint32_t value = 0;
  constexpr uint32_t mask = kEnnBit | kStepBit | kDirBit;  // Проверяемые выводы IOIN.
  if (!readRegister(kMotionAddress, kIoinRegister, value, nullptr)) {
    updateDriverLink(DriverLink::NoReply);
    return false;
  }
  const bool versionMatches = (value >> 24) == kTmc2209Version;
  updateDriverLink(versionMatches ? DriverLink::Connected : DriverLink::UnexpectedVersion);
  return versionMatches && (value & mask) == expected;
}

// Задаёт токи и микрошаги привода, затем проверяет принятые записи по UART.
bool configureDrive(uint8_t runCurrent, uint8_t holdCurrent, bool interpolate) {
  uint32_t before = 0;
  uint32_t chop = 0;
  if (!readRegister(kMotionAddress, kIfcntRegister, before, nullptr) ||
      !readRegister(kMotionAddress, kChopconfRegister, chop, nullptr)) {
    return false;
  }

  // Цифровая уставка тока с внешними R110, SpreadCycle и выбор MRES через UART.
  constexpr uint32_t gconf = (1U << 6) | (1U << 7) | (1U << 2);
  constexpr uint32_t interpolationBit = 1U << 28;  // Включение интерполяции до 256 микрошагов.
  // Поля CHOPCONF, которые меняет и сверяет прошивка.
  constexpr uint32_t chopMask = (1U << 29) | interpolationBit | (0xFU << 24) |
                                (1U << 17) | 0xFU;
  // Деление 1/16, VSENSE=1, TOFF=3 и интерполяция по аргументу.
  const uint32_t chopSetting = (4U << 24) | (1U << 17) | 3U |
                               (interpolate ? interpolationBit : 0U);
  // Поля задержки перехода на удержание и двух уставок тока для IHOLD_IRUN.
  const uint32_t current = (6U << 16) | (uint32_t(runCurrent) << 8) | holdCurrent;
  writeMotionRegister(kVactualRegister, 0);
  writeMotionRegister(kGconfRegister, gconf);
  writeMotionRegister(kIholdIrunRegister, current);
  writeMotionRegister(kChopconfRegister, (chop & ~chopMask) | chopSetting);

  uint32_t after = 0;
  uint32_t actualGconf = 0;
  uint32_t actualChop = 0;
  return readRegister(kMotionAddress, kIfcntRegister, after, nullptr) &&
         static_cast<uint8_t>(after - before) == 4 &&
         readRegister(kMotionAddress, kGconfRegister, actualGconf, nullptr) &&
         (actualGconf & 0xFFU) == gconf &&
         readRegister(kMotionAddress, kChopconfRegister, actualChop, nullptr) &&
         (actualChop & chopMask) == chopSetting;
}

// Возвращает битовую маску нажатых кнопок по их активным уровням LOW.
uint8_t readButtons() {
  return (digitalRead(kFeedPin) == LOW ? kFeedPressed : 0U) |
         (digitalRead(kStopPin) == LOW ? kStopPressed : 0U) |
         (digitalRead(kRetractPin) == LOW ? kRetractPressed : 0U);
}

// Преобразует два уровня Холлов в положение каретки или признак ошибки.
HallPosition readHallPosition() {
  const bool outALow = digitalRead(kHallAPin) == LOW;
  const bool outBLow = digitalRead(kHallBPin) == LOW;
  return decodeHallPosition(outALow, outBLow, hallInputsInverted);
}

// Оценивает число шагов по частоте PWM и длительности рабочего хода.
int64_t totalStepMicros(int64_t now) {
  const int64_t activeSteps = (now - motionStartedUs) * motionFrequencyHz;
  return filamentStepMicros + (driveMotion == DriveMotion::Retract ? -activeSteps : activeSteps);
}

// Снимает ток с двигателя, отключает генератор STEP и сбрасывает STEP и DIR.
void stopDrive() {
  digitalWrite(kEnablePin, HIGH);
  filamentStepMicros = totalStepMicros(esp_timer_get_time());
  motionFrequencyHz = 0;
  driveMotion = DriveMotion::Stopped;
  ledcWrite(kStepPin, 0);
  ledcDetach(kStepPin);
  pinMode(kStepPin, OUTPUT);
  digitalWrite(kStepPin, LOW);
  digitalWrite(kDirPin, LOW);
}

// Перед включением привода перепроверяет запрос от датчика или кнопок.
bool motionPermitted(bool automatic) {
  if (automatic) {
    return !(readButtons() & kStopPressed) && autoFeed.startPermitted(readHallPosition());
  }
  manualJog.update(readButtons(), millis());
  return manualJog.wantsMotion();
}

enum class DriveStartResult { Started, RequestWithdrawn, DriverError };
DriveStartResult startDrive(bool feed, bool automatic);

// Настраивает TMC2209, проверяет ENN и DIR и запускает генератор STEP.
DriveStartResult startDrive(bool feed, bool automatic) {
  const char* mode = automatic ? "AUTO" : "MANUAL";
  digitalWrite(kDirPin, LOW);
  if (!checkDriverInputs(kEnnBit) || !configureDrive(kMotionCurrentScale, 5, true)) {
    Serial.printf("%s ABORT: driver setup failed.\n", mode);
    logBmgEvent(LogEvent::DriverError, "setup_failed");
    return DriveStartResult::DriverError;
  }
  writeMotionRegister(kGstatRegister, 0x03);
  uint32_t gstat = 0;
  if (!readRegister(kMotionAddress, kGstatRegister, gstat, nullptr) || (gstat & 0x07U)) {
    Serial.printf("%s ABORT: driver status not clear.\n", mode);
    logBmgEvent(LogEvent::DriverError, "status_not_clear");
    return DriveStartResult::DriverError;
  }
  if (!motionPermitted(automatic)) {
    return DriveStartResult::RequestWithdrawn;
  }
  const uint32_t frequency = automatic ? autoFeedHz : manualFeedHz;
  if (!ledcAttach(kStepPin, frequency, 8)) {
    Serial.printf("%s ABORT: STEP PWM unavailable.\n", mode);
    return DriveStartResult::DriverError;
  }
  digitalWrite(kDirPin, feed ? HIGH : LOW);
  if (!motionPermitted(automatic)) {
    stopDrive();
    return DriveStartResult::RequestWithdrawn;
  }
  if (!ledcWrite(kStepPin, 0)) {
    stopDrive();
    return DriveStartResult::DriverError;
  }
  digitalWrite(kEnablePin, LOW);
  const bool enabled = checkDriverInputs(feed ? kDirBit : 0U);
  if (enabled && !motionPermitted(automatic)) {
    stopDrive();
    return DriveStartResult::RequestWithdrawn;
  }
  if (!enabled || !ledcWrite(kStepPin, 128)) {
    stopDrive();
    Serial.printf("%s ABORT: enable, input or STEP check failed.\n", mode);
    logBmgEvent(LogEvent::DriverError, "start_checks_failed");
    return DriveStartResult::DriverError;
  }
  driveMotion = feed ? DriveMotion::Feed : DriveMotion::Retract;
  motionStartedUs = esp_timer_get_time();
  motionFrequencyHz = frequency;
  Serial.printf("%s START: %s\n", mode, feed ? "feed" : "retract");
  logBmgEvent(LogEvent::DriveStart, feed ? "feed" : "retract");
  return DriveStartResult::Started;
}

// Считывает состояние драйвера и проверяет ошибки и допустимый ток.
bool driverHealthy(uint32_t& driverStatus, uint32_t& gstat) {
  if (!readRegister(kMotionAddress, kDrvStatusRegister, driverStatus, nullptr)) {
    updateDriverLink(DriverLink::NoReply);
    return false;
  }
  updateDriverLink(DriverLink::Connected);
  if ((driverStatus & 0x3FU) || ((driverStatus >> 16) & 0x1FU) > kMotionCurrentScale) {
    return false;
  }
  if (!readRegister(kMotionAddress, kGstatRegister, gstat, nullptr)) {
    updateDriverLink(DriverLink::NoReply);
    return false;
  }
  return !(gstat & 0x07U);
}

// Прерывает автоматический ход и записывает причину отключения автоподачи.
void disableAutoFeed(const char* reason) {
  if (autoFeed.feeding()) {
    stopDrive();
    logBmgEvent(LogEvent::DriveStop, reason);
  }
  autoFeed.disarm();
  Serial.printf("AUTO OFF: %s\n", reason);
  logBmgEvent(LogEvent::AutoDisarmed, reason);
}

// Меняет режим, задаёт условия следующего пуска и обновляет цвет светодиода.
void selectControlMode(AutoArmCondition condition) {
  if (autoFeed.armed()) {
    disableAutoFeed("mode change");
  }
  automaticMode = condition != AutoArmCondition::None;
  autoArming = condition;
  manualJog.cancel(millis());
  rgbLedWriteOrdered(kStatusLed, kStatusLedOrder, 0, automaticMode ? 22 : 0,
                     automaticMode ? 0 : 22);
  Serial.printf("MODE: %s\n", automaticMode ? "AUTO" : "MANUAL");
  logBmgEvent(LogEvent::Mode, automaticMode ? "AUTO" : "MANUAL");
}

// Обрабатывает датчики, стоп, тайм-аут и состояние драйвера в автоматическом режиме.
void serviceAutoFeed(uint8_t buttons) {
  if (buttons & kStopPressed) {
    if (autoFeed.armed()) {
      disableAutoFeed("stop button");
      autoArming = AutoArmCondition::Neutral;
    }
    return;
  }

  const uint32_t now = millis();
  const auto position = readHallPosition();
  const char* feedHall = hallInputsInverted ? "OUT A" : "OUT B";
  if (buttons == 0 && modeButton.released(now) &&
      autoFeed.arm(position, now, autoArming, autoReadyAtStop)) {
    autoArming = AutoArmCondition::None;
    Serial.printf("AUTO ARMED: %s, %lu ms maximum\n", feedHall,
                  static_cast<unsigned long>(AutoFeed::kMaxRunMs));
    logBmgEvent(LogEvent::AutoArmed, "armed");
  }
  if (!autoFeed.armed()) {
    return;
  }

  static uint32_t lastPoll = 0;
  const bool wasFeeding = autoFeed.feeding();
  const AutoFeedEvent event = autoFeed.update(position, now, autoStartInNeutral);
  switch (event) {
    case AutoFeedEvent::Start: {
      const auto result = startDrive(true, true);
      if (result == DriveStartResult::Started) {
        lastPoll = millis();
      } else if (result == DriveStartResult::RequestWithdrawn &&
                 position == HallPosition::Neutral && !(readButtons() & kStopPressed) &&
                 readHallPosition() == HallPosition::AtBmg) {
        // Каретка вернулась к датчику остановки, пока готовился драйвер.
        autoFeed.update(HallPosition::AtBmg, millis(), autoStartInNeutral);
      } else {
        disableAutoFeed("start interrupted");
        if (readButtons() & kStopPressed) {
          autoArming = AutoArmCondition::Neutral;
        }
      }
      return;
    }
    case AutoFeedEvent::Stop:
      stopDrive();
      Serial.printf("AUTO STOP: opposite Hall reached (%s)\n",
                    hallInputsInverted ? "OUT B" : "OUT A");
      logBmgEvent(LogEvent::DriveStop, hallInputsInverted ? "opposite Hall reached (OUT B)"
                                                        : "opposite Hall reached (OUT A)");
      return;
    case AutoFeedEvent::Timeout:
      stopDrive();
      Serial.printf("AUTO STOP: feed timeout, waiting for %s release\n", feedHall);
      logBmgEvent(LogEvent::DriveStop, "feed timeout");
      logBmgEvent(LogEvent::FeedTimeout, hallInputsInverted ? "waiting for OUT A release"
                                                           : "waiting for OUT B release");
      return;
    case AutoFeedEvent::ReleasedAfterTimeout:
      Serial.printf("AUTO READY: %s released\n", feedHall);
      logBmgEvent(LogEvent::AutoArmed, hallInputsInverted ? "OUT A released" : "OUT B released");
      return;
    case AutoFeedEvent::Invalid:
      if (wasFeeding) {
        stopDrive();
        logBmgEvent(LogEvent::DriveStop, "both Hall outputs LOW");
      }
      Serial.println("AUTO OFF: both Hall outputs LOW");
      logBmgEvent(LogEvent::AutoDisarmed, "both Hall outputs LOW");
      return;
    case AutoFeedEvent::None:
      break;
  }

  if (autoFeed.feeding() && now - lastPoll >= kDriverPollMs) {
    lastPoll = now;
    uint32_t driverStatus = 0;
    uint32_t gstat = 0;
    if (!driverHealthy(driverStatus, gstat)) {
      disableAutoFeed("driver status");
      logBmgEvent(LogEvent::DriverError, "auto_drive_fault");
    }
  }
}

// Выполняет ручные команды кнопок и сообщает, что ручной автомат занят.
bool serviceButtons() {
  ManualJog& jog = manualJog;
  static bool active = false;
  static uint8_t lastButtons = 0;
  static JogState lastState = JogState::WaitForRelease;
  static uint32_t lastPoll = 0;

  jog.update(readButtons(), millis());
  if (active && !jog.wantsMotion()) {
    stopDrive();
    active = false;
    Serial.println("MANUAL STOP: button transition.");
    logBmgEvent(LogEvent::DriveStop, "button transition");
  }

  if (!active && jog.wantsMotion()) {
    const bool feed = (jog.direction() == kFeedPressed) != manualButtonsInverted;
    active = startDrive(feed, false) == DriveStartResult::Started;
    lastPoll = millis();
    if (!active) {
      jog.cancel(lastPoll);
    }
  }

  if (active && millis() - lastPoll >= kDriverPollMs) {
    lastPoll = millis();
    uint32_t driverStatus = 0;
    uint32_t gstat = 0;
    const bool healthy = driverHealthy(driverStatus, gstat);
    jog.update(readButtons(), millis());
    if (!healthy || !jog.wantsMotion()) {
      stopDrive();
      active = false;
      jog.cancel(millis());
      Serial.printf("MANUAL STOP: driver_ok=%u GSTAT=0x%02lX DRV_STATUS=0x%08lX\n",
                    unsigned(healthy), static_cast<unsigned long>(gstat),
                    static_cast<unsigned long>(driverStatus));
      logBmgEvent(LogEvent::DriveStop, healthy ? "button transition" : "driver status");
      if (!healthy) {
        logBmgEvent(LogEvent::DriverError, "manual_drive_fault");
      }
    }
  }

  const uint8_t stable = jog.stableButtons();
  if (lastButtons != stable) {
    lastButtons = stable;
    Serial.printf("BUTTONS: feed=%u stop=%u retract=%u\n",
                  unsigned(bool(stable & kFeedPressed)), unsigned(bool(stable & kStopPressed)),
                  unsigned(bool(stable & kRetractPressed)));
  }
  if (lastState != jog.state()) {
    lastState = jog.state();
    if (lastState == JogState::Latched) {
      Serial.println("MANUAL MODE: latched");
    } else if (lastState == JogState::Held) {
      Serial.println("MANUAL MODE: held");
    }
  }
  return !jog.idle();
}

// Выполняет один диагностический ход с проверкой кнопки стопа и статуса драйвера.
bool driveTravel(bool direction) {
  constexpr int statusInterval = 128;  // Число импульсов между проверками драйвера.
  digitalWrite(kDirPin, direction ? HIGH : LOW);
  delayMicroseconds(10);
  for (int step = 1; step <= kTravelSteps; ++step) {
    if (digitalRead(kStopPin) == LOW) {
      digitalWrite(kEnablePin, HIGH);
      Serial.println("MOTION ABORT: STOP pressed, EN disabled.");
      return false;
    }
    digitalWrite(kStepPin, HIGH);
    delayMicroseconds(5);
    digitalWrite(kStepPin, LOW);
    delay(1);
    if (step % statusInterval != 0 && step != kTravelSteps) {
      continue;
    }

    uint32_t driverStatus = 0;
    uint32_t gstat = 0;
    const bool statusRead = readRegister(kMotionAddress, kDrvStatusRegister, driverStatus, nullptr) &&
                            readRegister(kMotionAddress, kGstatRegister, gstat, nullptr);
    const auto scale = static_cast<unsigned>((driverStatus >> 16) & 0x1FU);
    if (!statusRead || (gstat & 0x07U) || (driverStatus & 0x3FU) || scale > kMotionCurrentScale) {
      digitalWrite(kEnablePin, HIGH);
      Serial.printf("MOTION ABORT: dir=%u pulses=%d status_read=%u CS_ACTUAL=%u "
                    "GSTAT=0x%02lX DRV_STATUS=0x%08lX, EN disabled.\n",
                    unsigned(direction), step, unsigned(statusRead), scale,
                    static_cast<unsigned long>(gstat), static_cast<unsigned long>(driverStatus));
      return false;
    }
    if (step % (4 * statusInterval) == 0 || step == kTravelSteps) {
      Serial.printf("MOTION SAMPLE: dir=%u pulses=%d CS_ACTUAL=%u "
                    "GSTAT=0x%02lX DRV_STATUS=0x%08lX\n",
                    unsigned(direction), step, scale, static_cast<unsigned long>(gstat),
                    static_cast<unsigned long>(driverStatus));
    }
  }
  return true;
}

// По команде H один раз за запуск включает удержание двигателя без шагов.
void runHoldTest() {
  static bool attempted = false;
  constexpr uint8_t currentScale = 7;           // Около 0,245 А RMS при VSENSE=1 и R110.
  constexpr uint32_t holdMs = 10000;            // Длительность удержания, мс.
  constexpr uint32_t sampleIntervalMs = 2000;  // Интервал вывода замеров, мс.
  if (attempted || !checkDriverInputs(kEnnBit) ||
      !configureDrive(currentScale, currentScale, true)) {
    Serial.println("HOLD ABORT: test already run, or idle/configuration check failed.");
    return;
  }

  writeMotionRegister(kGstatRegister, 0x03);  // Сбрасываем флаги перезапуска и ошибки драйвера.
  uint32_t gstat = 0;
  if (!readRegister(kMotionAddress, kGstatRegister, gstat, nullptr) || (gstat & 0x07U)) {
    Serial.println("HOLD ABORT: driver status not clear before enable.");
    return;
  }

  attempted = true;
  Serial.printf("HOLD START: %lu seconds, no STEP pulses.\n",
                static_cast<unsigned long>(holdMs / 1000));
  const uint32_t started = millis();
  digitalWrite(kEnablePin, LOW);
  if (!checkDriverInputs(0)) {
    digitalWrite(kEnablePin, HIGH);
    Serial.println("HOLD ABORT: EN or UART lost at enable.");
    return;
  }

  uint32_t driverStatus = 0;
  uint32_t nextSampleMs = sampleIntervalMs;
  while (millis() - started < holdMs) {
    if (digitalRead(kStopPin) == LOW) {
      digitalWrite(kEnablePin, HIGH);
      Serial.println("HOLD ABORT: STOP pressed, EN disabled.");
      return;
    }
    const bool statusRead = readRegister(kMotionAddress, kDrvStatusRegister, driverStatus, nullptr) &&
                            readRegister(kMotionAddress, kGstatRegister, gstat, nullptr);
    if (!statusRead || (gstat & 0x07U) || (driverStatus & 0x3FU)) {
      digitalWrite(kEnablePin, HIGH);
      Serial.printf("HOLD ABORT: status_read=%u GSTAT=0x%02lX DRV_STATUS=0x%08lX\n",
                    unsigned(statusRead), static_cast<unsigned long>(gstat),
                    static_cast<unsigned long>(driverStatus));
      return;
    }
    const uint32_t elapsedMs = millis() - started;
    if (elapsedMs >= nextSampleMs && elapsedMs < holdMs) {
      const auto scale = static_cast<unsigned>((driverStatus >> 16) & 0x1FU);
      Serial.printf("HOLD SAMPLE: t=%lums CS_ACTUAL=%u GSTAT=0x%02lX DRV_STATUS=0x%08lX\n",
                    static_cast<unsigned long>(elapsedMs), scale,
                    static_cast<unsigned long>(gstat), static_cast<unsigned long>(driverStatus));
      nextSampleMs += sampleIntervalMs;
    }
    delay(100);
  }
  digitalWrite(kEnablePin, HIGH);

  const auto scale = static_cast<unsigned>((driverStatus >> 16) & 0x1FU);
  Serial.printf("HOLD DONE: ENN=%s CS_ACTUAL=%u GSTAT=0x%02lX DRV_STATUS=0x%08lX\n",
                checkDriverInputs(kEnnBit) ? "1" : "unverified", scale,
                static_cast<unsigned long>(gstat), static_cast<unsigned long>(driverStatus));
}

// По команде J проверяет ход вперёд и обратно по счётчику микрошагов.
void runMotionTest() {
  static bool attempted = false;
  if (attempted) {
    Serial.println("MOTION ABORT: test already run since reset.");
    return;
  }

  if (!checkDriverInputs(kEnnBit)) {
    Serial.println("MOTION ABORT: cannot confirm idle EN, STEP and DIR.");
    return;
  }
  digitalWrite(kStepPin, HIGH);
  digitalWrite(kDirPin, HIGH);
  const bool inputsHigh = checkDriverInputs(kEnnBit | kStepBit | kDirBit);
  digitalWrite(kStepPin, LOW);
  digitalWrite(kDirPin, LOW);
  // Без интерполяции один импульс STEP сдвигает счётчик на 16 позиций.
  if (!inputsHigh || !configureDrive(kMotionCurrentScale, 5, false)) {
    Serial.println("MOTION ABORT: check STEP/DIR wiring and driver configuration.");
    return;
  }

  uint32_t start = 0;
  uint32_t gstat = 0;
  writeMotionRegister(kGstatRegister, 0x03);
  if (!readRegister(kMotionAddress, kGstatRegister, gstat, nullptr) || (gstat & 0x07U) ||
      !readRegister(kMotionAddress, kMscntRegister, start, nullptr)) {
    Serial.println("MOTION ABORT: cannot confirm a clean status and starting counter.");
    return;
  }

  digitalWrite(kEnablePin, LOW);
  if (!checkDriverInputs(0)) {
    digitalWrite(kEnablePin, HIGH);
    Serial.println("MOTION ABORT: driver EN does not follow IO6.");
    return;
  }
  attempted = true;
  Serial.println("MOTION START: 4150 steps in each direction, about 10 mm per leg.");
  if (!driveTravel(true)) {
    return;
  }
  uint32_t forward = 0;
  const bool forwardRead = readRegister(kMotionAddress, kMscntRegister, forward, nullptr);
  delay(350);
  if (!driveTravel(false)) {
    return;
  }
  digitalWrite(kEnablePin, HIGH);

  uint32_t back = 0;
  const bool backRead = readRegister(kMotionAddress, kMscntRegister, back, nullptr);
  constexpr uint32_t counterMask = 1023;  // Маска десятибитного счётчика MSCNT.
  constexpr uint32_t expectedDelta = (kTravelSteps * 16) & counterMask;  // Сдвиг за один ход.
  const uint32_t delta = (forward - start) & counterMask;
  const bool forwardMatches = delta == expectedDelta ||
                              delta == ((0U - expectedDelta) & counterMask);
  if (forwardRead && backRead && forwardMatches && back == start) {
    Serial.printf("MOTION DONE: counter %lu -> %lu -> %lu, EN disabled.\n",
                  static_cast<unsigned long>(start), static_cast<unsigned long>(forward),
                  static_cast<unsigned long>(back));
  } else {
    Serial.printf("MOTION CHECK: counter %lu -> %lu -> %lu, read flags %u/%u, EN disabled.\n",
                  static_cast<unsigned long>(start), static_cast<unsigned long>(forward),
                  static_cast<unsigned long>(back), unsigned(forwardRead), unsigned(backRead));
  }
}

// Выводит действующий порог удержания боковой кнопки в миллисекундах.
void printHoldSetting() {
  Serial.printf("HOLD_MS=%lu\n", static_cast<unsigned long>(manualJog.holdMs()));
}

// Показывает IP контроллера или причину, по которой адрес пока недоступен.
void reportNetworkStatus() {
  if (!wifi_ssid[0]) {
    Serial.println("WIFI OFF: configure wifi_credentials.json");
  } else if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("WIFI: IP=%s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("WIFI: waiting for a connection");
  }
  if (accessPointActive) {
    Serial.printf("AP: SSID=%s URL=%s\n", kBmgAccessPointName, kBmgAccessPointUrl);
  } else if (!ap_password[0]) {
    Serial.println("AP OFF: set ap_password in wifi_credentials.json");
  }
}

// Читает или меняет порог удержания, проверяет ввод и сохранение в NVS.
void updateHoldSetting(char* input) {
  while (*input == ' ') {
    ++input;
  }
  if (*input == '\0') {
    printHoldSetting();
    return;
  }

  char* end = nullptr;
  errno = 0;
  const unsigned long milliseconds = strtoul(input, &end, 10);
  while (*end == ' ') {
    ++end;
  }
  if (*input < '0' || *input > '9' || *end != '\0' || errno == ERANGE ||
      !ManualJog::validHoldMs(milliseconds)) {
    Serial.println("SETTINGS ERROR: use T <milliseconds>, at least 25.");
    return;
  }
  if (milliseconds != manualJog.holdMs()) {
    if (!controlSettingsOpen ||
        controlSettings.putUInt(kHoldSettingKey, milliseconds) != sizeof(uint32_t) ||
        controlSettings.getUInt(kHoldSettingKey, 0) != milliseconds) {
      Serial.println("SETTINGS ERROR: could not save HOLD_MS.");
      return;
    }
    manualJog.setHoldMs(milliseconds);
    Serial.print("SAVED ");
  }
  printHoldSetting();
}

// Проверяет доступность настройки через USB и веб-интерфейс.
bool canChangeControlMode() {
  return driveMotion == DriveMotion::Stopped && !autoFeed.feeding() &&
         (automaticMode || manualJog.idle()) && readButtons() == 0;
}

bool canChangeDriveSettings() {
  return canChangeControlMode() && controlSettingsOpen;
}

// Веб-переход в AUTO не запускает привод на уже активном датчике тяги.
bool setWebControlMode(bool automatic) {
  if (!canChangeControlMode()) {
    return false;
  }
  if (automaticMode != automatic) {
    selectControlMode(automatic ? AutoArmCondition::Neutral : AutoArmCondition::None);
  }
  return true;
}

// Сохраняет перестановку кнопок ручного режима при остановленном приводе.
bool setManualButtonsInverted(bool inverted) {
  if (manualButtonsInverted == inverted) {
    return true;
  }
  if (!canChangeDriveSettings()) {
    return false;
  }
  if (controlSettings.putBool(kButtonsInversionKey, inverted) != sizeof(uint8_t) ||
      controlSettings.getBool(kButtonsInversionKey, !inverted) != inverted) {
    return false;
  }
  manualButtonsInverted = inverted;
  return true;
}

// Сохраняет выбор датчика тяги и заново проверяет исходное положение каретки.
bool setHallInputsInverted(bool inverted) {
  if (hallInputsInverted == inverted) {
    return true;
  }
  if (!canChangeDriveSettings() ||
      controlSettings.putBool(kHallInversionKey, inverted) != sizeof(uint8_t) ||
      controlSettings.getBool(kHallInversionKey, !inverted) != inverted) {
    return false;
  }
  hallInputsInverted = inverted;
  if (automaticMode) {
    if (autoFeed.armed()) {
      disableAutoFeed("Hall mapping changed");
    }
    autoArming = AutoArmCondition::Neutral;
  }
  return true;
}

bool setAutoReadyAtStop(bool allowed) {
  if (autoReadyAtStop == allowed) {
    return true;
  }
  if (!canChangeDriveSettings() ||
      controlSettings.putBool(kAutoReadyAtStopKey, allowed) != sizeof(uint8_t) ||
      controlSettings.getBool(kAutoReadyAtStopKey, !allowed) != allowed) {
    return false;
  }
  autoReadyAtStop = allowed;
  if (!allowed && autoFeed.armed() && !autoFeed.waitingForRelease() &&
      readHallPosition() == HallPosition::AtBmg) {
    disableAutoFeed("AUTO ready position changed");
    autoArming = AutoArmCondition::Neutral;
  }
  return true;
}

bool setAutoStartInNeutral(bool enabled) {
  if (autoStartInNeutral == enabled) {
    return true;
  }
  if (!canChangeDriveSettings() ||
      controlSettings.putBool(kAutoStartInNeutralKey, enabled) != sizeof(uint8_t) ||
      controlSettings.getBool(kAutoStartInNeutralKey, !enabled) != enabled) {
    return false;
  }
  autoStartInNeutral = enabled;
  return true;
}

bool saveDriveFrequency(const char* key, uint32_t frequency) {
  return controlSettings.getUInt(key, 0) == frequency ||
         (controlSettings.putUInt(key, frequency) == sizeof(uint32_t) &&
          controlSettings.getUInt(key, 0) == frequency);
}

// Сохраняет скорость выбранного режима и отделяет ручную уставку при первом изменении AUTO.
bool setFeedHz(bool automatic, uint32_t frequency) {
  const uint32_t maxFeedHz = automatic ? kMaxFeedHz : kMaxManualFeedHz;
  if (frequency < kMinFeedHz || frequency > maxFeedHz || !canChangeDriveSettings()) {
    return false;
  }
  if (automatic && !saveDriveFrequency(kManualFrequencyKey, manualFeedHz)) {
    return false;
  }
  if (!saveDriveFrequency(automatic ? kFeedFrequencyKey : kManualFrequencyKey, frequency)) {
    return false;
  }
  (automatic ? autoFeedHz : manualFeedHz) = frequency;
  return true;
}

// Сохраняет ноль сразу, чтобы после перезапуска счёт новой катушки продолжился с нуля.
bool resetFilamentTotal() {
  if (!canChangeDriveSettings()) {
    return false;
  }
  if (controlSettings.putLong64(kFilamentTotalKey, 0) != sizeof(int64_t) ||
      controlSettings.getLong64(kFilamentTotalKey, 1) != 0) {
    return false;
  }
  savedFilamentStepMicros = 0;
  filamentStepMicros = 0;
  return true;
}

// Записывает накопленную длину в паузах и объединяет частые короткие ходы.
void saveFilamentTotal() {
  static uint32_t lastAttempt = 0;
  const uint32_t now = millis();
  if (filamentStepMicros == savedFilamentStepMicros ||
      now - lastAttempt < 10000U || !canChangeDriveSettings()) {
    return;
  }
  lastAttempt = now;
  if (controlSettings.putLong64(kFilamentTotalKey, filamentStepMicros) == sizeof(int64_t)) {
    savedFilamentStepMicros = filamentStepMicros;
  }
}

// Публикует состояние податчика для сетевой задачи HTTP.
void serviceWebInterface() {
  if (!webStarted) {
    return;
  }
  AutoStatus autoStatus = AutoStatus::Manual;
  if (automaticMode) {
    if (autoFeed.feeding()) {
      autoStatus = AutoStatus::Feeding;
    } else if (autoFeed.waitingForRelease()) {
      autoStatus = AutoStatus::WaitingForRelease;
    } else if (autoFeed.armed()) {
      autoStatus = AutoStatus::Ready;
    } else {
      autoStatus = autoArming == AutoArmCondition::None ? AutoStatus::Unavailable
                                                       : AutoStatus::WaitingForNeutral;
    }
  }
  const bool hallAHigh = digitalRead(kHallAPin) == HIGH;
  const bool hallBHigh = digitalRead(kHallBPin) == HIGH;
  const int64_t now = esp_timer_get_time();
  const auto uptimeMs = static_cast<uint64_t>(now / 1000);
  const bool modeEditable = canChangeControlMode();
  updateBmgWeb({automaticMode, hallAHigh, hallBHigh,
                manualButtonsInverted, hallInputsInverted, autoReadyAtStop, autoStartInNeutral,
                modeEditable && controlSettingsOpen,
                modeEditable, driveMotion, autoStatus,
                driverLink, autoFeedHz, manualFeedHz, uptimeMs, totalStepMicros(now) / (1000000.0 * kStepsPerMm)},
               setManualButtonsInverted, setHallInputsInverted, setAutoReadyAtStop,
               setAutoStartInNeutral, setFeedHz,
               setWebControlMode, resetFilamentTotal);

  static bool lastA = false;
  static bool lastB = false;
  static uint64_t lastHallSample = 0;
  if (!lastHallSample || lastA != hallAHigh || lastB != hallBHigh ||
      uptimeMs - lastHallSample >= 1000) {
    logBmgHall(hallAHigh, hallBHigh);
    lastA = hallAHigh;
    lastB = hallBHigh;
    lastHallSample = uptimeMs;
  }
}

// Обрабатывает чтение инверсии кнопок и принимает только 0 или 1 при записи.
void updateDirectionSetting(const char* input) {
  while (*input == ' ') {
    ++input;
  }
  if (*input != '\0') {
    const char value = *input++;
    while (*input == ' ') {
      ++input;
    }
    if ((value != '0' && value != '1') || *input != '\0') {
      Serial.println("SETTINGS ERROR: use D 0 or D 1.");
      return;
    }
    const bool inverted = value == '1';
    if (inverted != manualButtonsInverted) {
      if (!setManualButtonsInverted(inverted)) {
        Serial.println("SETTINGS ERROR: could not apply DIR_INVERTED.");
        return;
      }
      Serial.print("SAVED ");
    }
  }
  Serial.printf("DIR_INVERTED=%u\n", unsigned(manualButtonsInverted));
}

// Принимает команды USB-порта, не останавливая цикл для ожидания следующего символа.
void serviceConsole(bool idle) {
  static int settingCommand = 0;
  static bool overflow = false;
  static char setting[16];
  static size_t length = 0;
  const int character = Serial.read();
  if (character == 'X' && automaticMode && settingCommand == 0) {
    selectControlMode(AutoArmCondition::None);
    return;
  }
  if (!idle || autoFeed.feeding()) {
    settingCommand = 0;
    return;
  }
  if (character < 0) {
    return;
  }
  if (settingCommand != 0) {
    if (character == '\n' || character == '\r') {
      if (overflow) {
        Serial.println("SETTINGS ERROR: command too long.");
      } else {
        setting[length] = '\0';
        if (settingCommand == 'T') {
          updateHoldSetting(setting);
        } else {
          updateDirectionSetting(setting);
        }
      }
      settingCommand = 0;
    } else if (length < sizeof(setting) - 1) {
      setting[length++] = static_cast<char>(character);
    } else {
      overflow = true;
    }
    return;
  }
  if (character == 'A') {
    const auto condition = automaticMode ? AutoArmCondition::Neutral
                                         : AutoArmCondition::NeutralOrDemand;
    if (autoFeed.armed()) {
      Serial.println("AUTO is already armed");
    } else if ((automaticMode || manualJog.idle()) && readButtons() == 0 &&
               AutoFeed::canArmAt(readHallPosition(), condition)) {
      selectControlMode(condition);
    } else {
      Serial.println("AUTO OFF: release buttons and return Hall inputs to HIGH/HIGH");
    }
  } else if (character == 'T' || character == 'D') {
    settingCommand = character;
    overflow = false;
    length = 0;
  } else if (character == 'I') {
    reportNetworkStatus();
  } else if (!automaticMode && (character == 'H' || character == 'J')) {
    driveMotion = DriveMotion::Diagnostic;
    serviceWebInterface();
    if (character == 'H') {
      runHoldTest();
    } else {
      runMotionTest();
    }
    driveMotion = DriveMotion::Stopped;
  }
}

// Выводит уровни Холлов при изменении и повторяет их раз в секунду.
void reportHallInputs(uint32_t now) {
  static int previousA = -1;
  static int previousB = -1;
  static uint32_t lastReport = 0;
  const int outA = digitalRead(kHallAPin);
  const int outB = digitalRead(kHallBPin);
  if (outA == previousA && outB == previousB && now - lastReport < 1000U) {
    return;
  }
  previousA = outA;
  previousB = outB;
  lastReport = now;
  Serial.printf("HALL: OUT_A=%s OUT_B=%s\n",
                outA == LOW ? "LOW" : "HIGH", outB == LOW ? "LOW" : "HIGH");
}

// Запускает защищённую резервную сеть и направляет DNS-запросы на портал.
void serviceFallbackAccessPoint(uint32_t now) {
  static bool attempted = false;
  static uint32_t lastAttempt = 0;
  if (accessPointActive || !ap_password[0] ||
      (attempted && now - lastAttempt < kWifiRetryMs)) {
    return;
  }
  attempted = true;
  lastAttempt = now;
  IPAddress ip;
  ip.fromString(kBmgAccessPointHost);
  if (!WiFi.softAPConfig(ip, ip, IPAddress(255, 255, 255, 0), IPAddress(), ip) ||
      !WiFi.softAP(kBmgAccessPointName, ap_password) ||
      !captiveDns.start(53, "*", ip)) {
    captiveDns.stop();
    WiFi.enableAP(false);
    Serial.println("AP ERROR: could not start captive portal");
    return;
  }
  accessPointActive = true;
  Serial.printf("AP READY: SSID=%s URL=%s\n", kBmgAccessPointName, kBmgAccessPointUrl);
}

// Начинает подключение к Wi-Fi и настраивает OTA, если задан пароль.
void beginNetwork() {
  WiFi.persistent(false);
  stationDisconnectedAt = stationLastAttempt = millis();
  if (!wifi_ssid[0]) {
    reportNetworkStatus();
    serviceFallbackAccessPoint(stationDisconnectedAt);
    return;
  }

  WiFi.setHostname(kNetworkName);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(wifi_ssid, wifi_password);
  Serial.println("WIFI: connecting");

  if (!ota_password[0]) {
    Serial.println("OTA OFF: set ota_password in wifi_credentials.json");
    return;
  }
  ArduinoOTA.setHostname(kNetworkName);
  ArduinoOTA.setPort(3232);
  ArduinoOTA.setPassword(ota_password);
  // Перед записью обновления снимаем ток с двигателя и сбрасываем активные команды.
  ArduinoOTA.onStart([] {
    digitalWrite(kEnablePin, HIGH);
    if (autoArming != AutoArmCondition::None || autoFeed.armed()) {
      autoArming = AutoArmCondition::Neutral;
    }
    autoFeed.disarm();
    manualJog.cancel(millis());
    Serial.println("OTA START: motor disabled");
  });
  // Сообщаем об успешной записи перед автоматическим перезапуском.
  ArduinoOTA.onEnd([] { Serial.println("OTA OK: restarting"); });
  // Ошибки обновления остаются доступны в журнале USB-порта.
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("OTA ERROR: %u\n", static_cast<unsigned>(error));
  });
}

// Поддерживает Wi-Fi и обрабатывает OTA только между ходами двигателя.
void serviceNetwork() {
  const uint32_t now = millis();
  if (!wifi_ssid[0]) {
    serviceFallbackAccessPoint(now);
    return;
  }
  static bool connected = false;
  if (WiFi.status() != WL_CONNECTED) {
    if (connected) {
      connected = false;
      stationDisconnectedAt = stationLastAttempt = now;
      if (ota_password[0]) {
        ArduinoOTA.end();
      }
      Serial.println("WIFI: disconnected");
    }
    if (now - stationDisconnectedAt >= kWifiRetryMs) {
      serviceFallbackAccessPoint(now);
    }
    if (now - stationLastAttempt >= kWifiRetryMs) {
      stationLastAttempt = now;
      WiFi.reconnect();
    }
    return;
  }

  if (accessPointActive && WiFi.enableAP(false)) {
    captiveDns.stop();
    accessPointActive = false;
    Serial.println("AP OFF: Wi-Fi connected");
  }
  if (!connected) {
    connected = true;
    reportNetworkStatus();
    if (ota_password[0]) {
      ArduinoOTA.begin();
      Serial.printf("OTA READY: %s.local:3232\n", kNetworkName);
    }
  }
  if (ota_password[0]) {
    ArduinoOTA.handle();
  }
}

// Отключает силовые выходы, настраивает вводы и запускает контроллер в AUTO.
void setup() {
  pinMode(kEnablePin, INPUT_PULLUP);
  digitalWrite(kEnablePin, HIGH);
  pinMode(kEnablePin, OUTPUT);
  pinMode(kStepPin, OUTPUT);
  digitalWrite(kStepPin, LOW);
  pinMode(kDirPin, OUTPUT);
  digitalWrite(kDirPin, LOW);
  pinMode(kFeedPin, INPUT_PULLUP);
  pinMode(kStopPin, INPUT_PULLUP);
  pinMode(kRetractPin, INPUT_PULLUP);
  pinMode(kHallAPin, INPUT);
  pinMode(kHallBPin, INPUT);
  Serial.begin(115200);
  Serial.setTxTimeoutMs(10);
  controlSettingsOpen = controlSettings.begin("bmg-jog", false);
  if (controlSettingsOpen) {
    manualJog.setHoldMs(controlSettings.getUInt(kHoldSettingKey, ManualJog::kDefaultHoldMs));
    manualButtonsInverted = controlSettings.getBool(kButtonsInversionKey, false);
    hallInputsInverted = controlSettings.getBool(kHallInversionKey, false);
    autoReadyAtStop = controlSettings.getBool(kAutoReadyAtStopKey, autoReadyAtStop);
    autoStartInNeutral = controlSettings.getBool(kAutoStartInNeutralKey, autoStartInNeutral);
    const uint32_t storedFrequency = controlSettings.getUInt(kFeedFrequencyKey, kDefaultFeedHz);
    if (storedFrequency >= kMinFeedHz && storedFrequency <= kMaxFeedHz) {
      autoFeedHz = storedFrequency;
    }
    const uint32_t storedManualFrequency = controlSettings.getUInt(kManualFrequencyKey, kDefaultManualFeedHz);
    manualFeedHz = storedManualFrequency >= kMinFeedHz && storedManualFrequency <= kMaxManualFeedHz
      ? storedManualFrequency : kDefaultManualFeedHz;
    filamentStepMicros = controlSettings.getLong64(kFilamentTotalKey, 0);
    savedFilamentStepMicros = filamentStepMicros;
  }

  // Три чистых цвета RGB для проверки светодиода при включении.
  constexpr uint8_t startupColors[][3] = {{22, 0, 0}, {0, 22, 0}, {0, 0, 22}};
  for (const auto& color : startupColors) {
    rgbLedWriteOrdered(kStatusLed, kStatusLedOrder, color[0], color[1], color[2]);
    delay(400);
    rgbLedWriteOrdered(kStatusLed, kStatusLedOrder, 0, 0, 0);
    delay(120);
  }

  Serial1.begin(kDriverBaud, SERIAL_8N1, kDriverRx, kDriverTx);
  selectControlMode(AutoArmCondition::Neutral);
  beginNetwork();
  if (wifi_ssid[0] || ap_password[0]) {
    webStarted = beginBmgWeb();
    Serial.println(webStarted ? "HTTP: ready on port 80" : "HTTP ERROR: failed to start");
    if (webStarted) {
      logBmgEvent(LogEvent::Mode, "AUTO");
    }
  }
}

// Обслуживает привод и кнопки, затем выполняет диагностику и сетевые задачи в паузах.
void loop() {
  const uint8_t buttons = readButtons();
  bool jogBusy = false;
  if (automaticMode) {
    serviceAutoFeed(buttons);
  } else {
    jogBusy = serviceButtons();
  }
  if (modeButton.update(buttons & kStopPressed, millis())) {
    selectControlMode(automaticMode ? AutoArmCondition::None
                                    : AutoArmCondition::NeutralOrDemand);
  }
  serviceWebInterface();
  serviceConsole(!jogBusy);
  if (jogBusy) {
    delay(1);
    return;
  }

  const uint32_t now = millis();
  reportHallInputs(now);
  if (autoFeed.feeding()) {
    delay(1);
    return;
  }
  saveFilamentTotal();
  serviceNetwork();
  static uint32_t previousReport = 0;
  if (now - previousReport < 1000U) {
    delay(1);
    return;
  }
  previousReport = now;
  unsigned echoes = 0;
  bool answered = false;
  DriverLink link = DriverLink::NoReply;
  for (uint8_t address = 0; address < 4; ++address) {
    uint32_t ioin = 0;
    bool echo = false;
    const bool reply = readRegister(address, kIoinRegister, ioin, &echo);
    echoes += echo;
    if (!reply) {
      continue;
    }

    answered = true;
    const auto version = static_cast<unsigned>(ioin >> 24);
    const auto enn = static_cast<unsigned>(ioin & 1);
    const bool expectedVersion = version == kTmc2209Version;
    if (address == kMotionAddress) {
      link = expectedVersion ? DriverLink::Connected : DriverLink::UnexpectedVersion;
    }
    const char* result = expectedVersion ? "TMC2209 OK" : "Unexpected version";
    Serial.printf("%s: addr=%u IOIN=0x%08lX VERSION=0x%02X ENN=%u echo=%s MODE=%s\n",
                  result, static_cast<unsigned>(address), static_cast<unsigned long>(ioin),
                  version, enn, echo ? "yes" : "no", automaticMode ? "AUTO" : "MANUAL");
    if (expectedVersion) {
      break;
    }
  }
  updateDriverLink(link);

  if (!answered) {
    Serial.printf("No TMC2209 reply at addresses 0-3; TX echo %u/4. Check VM, GND and PDN_UART.\n",
                  echoes);
  }
}
