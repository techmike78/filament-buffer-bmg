#pragma once

#include <stdint.h>

constexpr uint32_t kStepsPerMm = 415;
constexpr uint32_t kMinFeedHz = 104;
constexpr uint32_t kMaxFeedHz = 10 * kStepsPerMm;
constexpr uint32_t kMaxManualFeedHz = 10 * kStepsPerMm;

enum class DriveMotion { Stopped, Feed, Retract, Diagnostic };
enum class AutoStatus { Manual, WaitingForNeutral, Ready, Feeding, WaitingForRelease, Unavailable };
enum class DriverLink { Unknown, Connected, NoReply, UnexpectedVersion };

struct BmgWebStatus {
  bool automatic;
  bool hallAHigh;
  bool hallBHigh;
  bool directionInverted;
  bool hallInputsInverted;
  bool autoReadyAtStop;
  bool autoStartInNeutral;
  bool directionEditable;
  bool modeEditable;
  DriveMotion motion;
  AutoStatus autoStatus;
  DriverLink driverLink;
  uint32_t autoFeedHz;
  uint32_t manualFeedHz;
  uint64_t uptimeMs;
  double filamentMm;
};

bool beginBmgWeb();
void updateBmgWeb(BmgWebStatus status, bool (*setDirectionInverted)(bool),
                  bool (*setHallInputsInverted)(bool),
                  bool (*setAutoReadyAtStop)(bool),
                  bool (*setAutoStartInNeutral)(bool),
                  bool (*setFeedHz)(bool, uint32_t), bool (*setAutomaticMode)(bool),
                  bool (*resetFilamentTotal)());
