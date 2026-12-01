// Control de dos LEDs por MQTT. Lógica pura (sin Arduino) y constexpr:
// probada con static_assert en tests/led_control_selftest.cpp.
//
// Dos orígenes de órdenes, independientes (ver DISENO_MQTT_RFID.md §11 y §12):
//   PULSO   (iot/prototipo-convergente/response):    "true"  -> verde 2 s ; "false" -> rojo 2 s ; luego ambos OFF.
//   MANUAL  (iot/prototipo-convergente/led/command): "red" / "green" -> ese LED encendido SIN límite de tiempo
//                                                    "none" -> ambos OFF.
// Regla común: gana la ÚLTIMA orden válida. Una orden manual cancela cualquier temporizador de pulso (el
// temporizador anterior no puede apagar un LED activado manualmente); un pulso posterior a una orden manual
// la sustituye y termina con ambos apagados. Una orden inválida no cambia nada.
// Nunca están ambos LEDs encendidos. Sin delay(): se evalúa con millis() desde loop().
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace ledctl {

constexpr int GREEN_PIN = 18;   // GPIO18 -> ánodo del LED verde (HIGH = encendido)
constexpr int RED_PIN = 19;     // GPIO19 -> ánodo del LED rojo   (HIGH = encendido)
constexpr uint32_t ON_MS = 2000;

// Los comandos MANUALES se comparan por longitud y contenido exactos, pero sin distinguir mayúsculas
// ("RED", "Red" y "red" valen). Ni espacios, ni saltos de línea, ni texto adicional. Los pulsos
// "true"/"false" siguen siendo estrictamente en minúsculas (comportamiento previo, sin cambios).
constexpr bool COMMAND_IGNORE_CASE = true;

// ---------------- Pulsos (tópico response) ----------------
enum class Cmd : uint8_t { INVALID = 0, TRUE_ = 1, FALSE_ = 2 };

// Comparación EXACTA por longitud y contenido (el payload MQTT no está terminado en NUL).
constexpr Cmd parse(const uint8_t *p, size_t n) {
  if (p == nullptr) return Cmd::INVALID;
  if (n == 4 && p[0] == 't' && p[1] == 'r' && p[2] == 'u' && p[3] == 'e') return Cmd::TRUE_;
  if (n == 5 && p[0] == 'f' && p[1] == 'a' && p[2] == 'l' && p[3] == 's' && p[4] == 'e') return Cmd::FALSE_;
  return Cmd::INVALID;
}

// ---------------- Manual (tópico led/command) ----------------
enum class Manual : uint8_t { INVALID = 0, RED = 1, GREEN = 2, NONE = 3 };

constexpr uint8_t lower(uint8_t c) { return (c >= 'A' && c <= 'Z') ? static_cast<uint8_t>(c + 32) : c; }

constexpr bool eqWord(const uint8_t *p, size_t n, const char *w) {
  size_t i = 0;
  for (; w[i] != '\0'; i++) {
    if (i >= n) return false;
    const uint8_t c = COMMAND_IGNORE_CASE ? lower(p[i]) : p[i];
    if (c != static_cast<uint8_t>(w[i])) return false;
  }
  return i == n;   // sin caracteres sobrantes
}

constexpr Manual parseManual(const uint8_t *p, size_t n) {
  if (p == nullptr) return Manual::INVALID;
  if (eqWord(p, n, "red")) return Manual::RED;
  if (eqWord(p, n, "green")) return Manual::GREEN;
  if (eqWord(p, n, "none")) return Manual::NONE;
  return Manual::INVALID;
}

// ---------------- Estado de los LEDs ----------------
class Controller {
public:
  enum class State : uint8_t { OFF = 0, GREEN, RED };

  constexpr Controller() : state_(State::OFF), start_(0), timed_(false) {}

  // Pulso de 2 s (INVALID se ignora y devuelve false sin tocar nada). Reinicia el temporizador.
  constexpr bool apply(Cmd c, uint32_t nowMs) {
    if (c == Cmd::TRUE_)  { state_ = State::GREEN; start_ = nowMs; timed_ = true; return true; }
    if (c == Cmd::FALSE_) { state_ = State::RED;   start_ = nowMs; timed_ = true; return true; }
    return false;
  }

  // Orden manual: fija el estado sin límite de tiempo y cancela cualquier temporizador de pulso.
  constexpr bool applyManual(Manual m) {
    if (m == Manual::RED)   { state_ = State::RED;   timed_ = false; return true; }
    if (m == Manual::GREEN) { state_ = State::GREEN; timed_ = false; return true; }
    if (m == Manual::NONE)  { state_ = State::OFF;   timed_ = false; return true; }
    return false;
  }

  // Apaga SOLO un pulso al cumplirse ON_MS (el estado manual no caduca). Aritmética sin signo: correcta
  // al desbordar millis() (~49,7 días). Devuelve true si acaba de apagarse.
  constexpr bool update(uint32_t nowMs) {
    if (timed_ && state_ != State::OFF && static_cast<uint32_t>(nowMs - start_) >= ON_MS) {
      state_ = State::OFF;
      timed_ = false;
      return true;
    }
    return false;
  }

  constexpr bool greenOn() const { return state_ == State::GREEN; }
  constexpr bool redOn() const { return state_ == State::RED; }
  constexpr State state() const { return state_; }
  constexpr bool pulseActive() const { return timed_ && state_ != State::OFF; }

private:
  State state_;
  uint32_t start_;
  bool timed_;
};

// Nombre del estado FÍSICO a partir de lo aplicado a los GPIO (no de la orden recibida).
// Es exactamente el texto que se publica en iot/prototipo-convergente/led/state.
constexpr const char *physicalName(bool greenHigh, bool redHigh) {
  return greenHigh ? (redHigh ? "none" : "green") : (redHigh ? "red" : "none");  // ambos HIGH no debe ocurrir
}

}  // namespace ledctl
