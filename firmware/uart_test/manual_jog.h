#pragma once

#include <stdint.h>

constexpr uint8_t kFeedPressed = 1U << 0;     // Бит левой кнопки подачи.
constexpr uint8_t kStopPressed = 1U << 1;     // Бит средней кнопки стопа.
constexpr uint8_t kRetractPressed = 1U << 2;  // Бит правой кнопки выгрузки.

// Ожидание отпускания, покой, определение типа нажатия, удержание и непрерывный ход.
enum class JogState { WaitForRelease, Idle, Pressed, Held, Latched };

// Конечный автомат ручного управления двумя направлениями движения.
class ManualJog {
 public:
  static constexpr uint32_t kDefaultHoldMs = 1000;  // Порог длинного нажатия по умолчанию, мс.

  // Проверяет допустимый порог с учётом дребезга и диапазона счётчика времени.
  static constexpr bool validHoldMs(uint32_t ms) {
    return ms >= kDebounceMs && ms <= 0x7FFFFFFFU;
  }

  // Применяет допустимый порог. При ошибке сохраняет текущее значение.
  constexpr void setHoldMs(uint32_t ms) {
    if (validHoldMs(ms)) {
      holdMs_ = ms;
    }
  }

  // Возвращает действующий порог длинного нажатия в миллисекундах.
  constexpr uint32_t holdMs() const { return holdMs_; }

  // Обрабатывает нажатия, дребезг, выбор направления и условия остановки.
  constexpr void update(uint8_t buttons, uint32_t now) {
    if (raw_ != buttons) {
      raw_ = buttons;
      changedAt_ = now;
    }
    const bool settled = now - changedAt_ >= kDebounceMs;
    if (settled) {
      stable_ = raw_;
    }

    switch (state_) {
      case JogState::WaitForRelease:
        if (settled && raw_ == 0) {
          state_ = JogState::Idle;
        }
        break;
      case JogState::Idle:
        if (raw_ != 0 && raw_ != kFeedPressed && raw_ != kRetractPressed) {
          cancel(now);
        } else if (settled && raw_ != 0) {
          direction_ = raw_;
          pressedAt_ = changedAt_;
          state_ = JogState::Pressed;
        }
        break;
      case JogState::Pressed:
        if (raw_ == direction_) {
          if (now - pressedAt_ >= holdMs_) {
            state_ = JogState::Held;
          }
        } else if (raw_ != 0 || changedAt_ - pressedAt_ >= holdMs_) {
          cancel(now);
        } else if (settled) {
          state_ = JogState::Latched;
        }
        break;
      case JogState::Held:
        if (raw_ != direction_) {
          cancel(now);
        }
        break;
      case JogState::Latched:
        if (raw_ != 0) {
          cancel(now);
        }
        break;
    }
  }

  // Снимает запрос движения и ждёт устойчивого отпускания всех кнопок.
  constexpr void cancel(uint32_t now) {
    state_ = JogState::WaitForRelease;
    changedAt_ = now;
  }

  // Сообщает, что автомат запрашивает движение в выбранную сторону.
  constexpr bool wantsMotion() const {
    return state_ == JogState::Pressed || state_ == JogState::Held ||
           state_ == JogState::Latched;
  }

  // Проверяет, что автомат в покое и ни одна кнопка не нажата.
  constexpr bool idle() const { return state_ == JogState::Idle && raw_ == 0; }

  // Возвращает текущее состояние для журнала и проверок.
  constexpr JogState state() const { return state_; }

  // Возвращает бит кнопки, которая задала направление текущего хода.
  constexpr uint8_t direction() const { return direction_; }

  // Возвращает битовую маску кнопок после фильтрации дребезга.
  constexpr uint8_t stableButtons() const { return stable_; }

 private:
  static constexpr uint32_t kDebounceMs = 25;  // Выдержка устойчивого состояния кнопок, мс.

  JogState state_ = JogState::WaitForRelease;
  uint32_t holdMs_ = kDefaultHoldMs;
  uint8_t raw_ = 0;
  uint8_t stable_ = 0;
  uint8_t direction_ = 0;
  uint32_t changedAt_ = 0;
  uint32_t pressedAt_ = 0;
};
