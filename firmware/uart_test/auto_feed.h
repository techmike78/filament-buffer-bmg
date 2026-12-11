#pragma once

#include <stdint.h>

// Логические положения каретки после выбора датчика тяги.
enum class HallPosition { Neutral, AtBmg, AtPrinter, Invalid };

// При инверсии запросом подачи становится LOW на OUT A.
constexpr HallPosition decodeHallPosition(bool outALow, bool outBLow, bool inverted) {
  if (outALow == outBLow) {
    return outALow ? HallPosition::Invalid : HallPosition::Neutral;
  }
  return outBLow != inverted ? HallPosition::AtPrinter : HallPosition::AtBmg;
}
// События, по которым скетч управляет двигателем и пишет в журнал.
enum class AutoFeedEvent { None, Start, Stop, Timeout, ReleasedAfterTimeout, Invalid };
// Условия включения автоподачи после старта, стопа или смены режима.
enum class AutoArmCondition { None, Neutral, NeutralOrDemand };

// Конечный автомат подачи по Холлам, без обращения к выводам и таймерам платы.
class AutoFeed {
 public:
  static constexpr uint32_t kHallStableMs = 50;   // Выдержка устойчивого сигнала Холла, мс.
  static constexpr uint32_t kMaxRunMs = 40000;    // Предел одного непрерывного хода, мс.

  // Проверяет, допустимо ли начать наблюдение при текущем положении каретки.
  static constexpr bool canArmAt(HallPosition position, AutoArmCondition condition,
                                 bool allowAtBmg = false) {
    return condition != AutoArmCondition::None &&
           (position == HallPosition::Neutral ||
            (allowAtBmg && position == HallPosition::AtBmg) ||
            (condition == AutoArmCondition::NeutralOrDemand && requestsFeed(position)));
  }

  // Включает ожидание запроса и начинает отсчёт устойчивости исходного сигнала.
  constexpr bool arm(HallPosition position, uint32_t now,
                     AutoArmCondition condition = AutoArmCondition::Neutral,
                     bool allowAtBmg = false) {
    if (armed() || !canArmAt(position, condition, allowAtBmg)) {
      return false;
    }
    previousRequest_ = requestsFeed(position);
    previousPosition_ = position;
    positionChangedAt_ = now;
    sawStopPosition_ = false;
    changedAt_ = now;
    state_ = State::Waiting;
    return true;
  }

  // Выключает обработку запросов до следующего вызова arm.
  constexpr void disarm() { state_ = State::Off; }

  // Сообщает, что автомат следит за датчиками, в том числе в ожидании после тайм-аута.
  constexpr bool armed() const { return state_ != State::Off; }

  // Сообщает, что автомат запрашивает вращение двигателя.
  constexpr bool feeding() const { return state_ == State::Feeding; }

  // После тайм-аута ждёт выхода каретки из зоны датчика тяги.
  constexpr bool waitingForRelease() const { return state_ == State::WaitForRelease; }

  // Запрос подачи соответствует логическому положению тяги со стороны принтера.
  static constexpr bool requestsFeed(HallPosition position) {
    return position == HallPosition::AtPrinter;
  }

  constexpr bool startPermitted(HallPosition position) const {
    return feeding() &&
           (requestsFeed(position) || (startedInNeutral_ && position == HallPosition::Neutral));
  }

  // Обновляет автомат по датчикам и времени, возвращает событие при переходе.
  constexpr AutoFeedEvent update(HallPosition position, uint32_t now, bool startInNeutral = false) {
    if (!armed()) {
      return AutoFeedEvent::None;
    }
    if (position == HallPosition::Invalid) {
      disarm();
      return AutoFeedEvent::Invalid;
    }
    if (position != previousPosition_) {
      previousPosition_ = position;
      positionChangedAt_ = now;
    }
    if (!startInNeutral) {
      sawStopPosition_ = false;
    } else if (state_ == State::Waiting && position == HallPosition::AtBmg &&
               now - positionChangedAt_ >= kHallStableMs) {
      sawStopPosition_ = true;
    }
    const bool earlyRequest = state_ == State::Waiting && startInNeutral &&
                              sawStopPosition_ && position == HallPosition::Neutral;
    const bool requested = requestsFeed(position) || earlyRequest;
    if (requested != previousRequest_) {
      previousRequest_ = requested;
      changedAt_ = now;
    }
    if (feeding()) {
      // Продолжаем подачу через нейтраль до срабатывания противоположного Холла.
      if (position == HallPosition::AtBmg) {
        sawStopPosition_ = false;
        state_ = State::Waiting;
        return AutoFeedEvent::Stop;
      }
      if (now - startedAt_ >= kMaxRunMs) {
        sawStopPosition_ = false;
        state_ = State::WaitForRelease;
        return AutoFeedEvent::Timeout;
      }
    } else if (state_ == State::WaitForRelease) {
      // После тайм-аута новый цикл возможен лишь после устойчивого отпускания датчика тяги.
      if (!requested && now - changedAt_ >= kHallStableMs) {
        state_ = State::Waiting;
        return AutoFeedEvent::ReleasedAfterTimeout;
      }
    } else if (requested && now - changedAt_ >= kHallStableMs) {
      sawStopPosition_ = false;
      startedInNeutral_ = earlyRequest;
      state_ = State::Feeding;
      startedAt_ = now;
      return AutoFeedEvent::Start;
    }
    return AutoFeedEvent::None;
  }

 private:
  enum class State { Off, Waiting, Feeding, WaitForRelease };
  State state_ = State::Off;
  HallPosition previousPosition_ = HallPosition::Neutral;
  bool previousRequest_ = false;
  bool sawStopPosition_ = false;
  bool startedInNeutral_ = false;
  uint32_t changedAt_ = 0;
  uint32_t positionChangedAt_ = 0;
  uint32_t startedAt_ = 0;
};
