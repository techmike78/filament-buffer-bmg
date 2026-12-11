#pragma once

#include <stdint.h>

// Распознаёт длительное удержание средней кнопки для переключения режима.
class ModeButton {
 public:
  // Возвращает true один раз после достижения порога непрерывного удержания.
  constexpr bool update(bool pressed, uint32_t now) {
    if (pressed != pressed_) {
      pressed_ = pressed;
      changedAt_ = now;
    }
    const uint32_t elapsed = now - changedAt_;
    if (elapsed < kReleaseDebounceMs) {
      return false;
    }
    if (!pressed_) {
      fired_ = false;
    } else if (!fired_ && elapsed >= kHoldMs) {
      fired_ = true;
      return true;
    }
    return false;
  }

  // Проверяет, что средняя кнопка отпущена и выдержка от дребезга прошла.
  constexpr bool released(uint32_t now) const {
    return !pressed_ && now - changedAt_ >= kReleaseDebounceMs;
  }

 private:
  static constexpr uint32_t kHoldMs = 3000;            // Время удержания для смены режима, мс.
  static constexpr uint32_t kReleaseDebounceMs = 25;  // Выдержка после отпускания, мс.
  bool pressed_ = false;
  bool fired_ = false;
  uint32_t changedAt_ = 0;
};
