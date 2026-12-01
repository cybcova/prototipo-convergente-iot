// Lógica pura (sin Arduino) y constexpr de la alerta SMS: validación del número, enmascarado para logs,
// texto del mensaje (ASCII, <= 160 caracteres = un solo SMS), reloj del módem y limitador de intervalo.
// Probada con static_assert en tests/sms_alert_selftest.cpp.
#pragma once
#include "trace_link.h"   // reutiliza tracelink::detail::Writer

namespace smsalert {

constexpr size_t SMS_MAX_CHARS = 160;   // GSM 7 bits, un solo segmento
constexpr size_t EPC_MAX = 32;

// ---------------- Número de teléfono (E.164) ----------------
// "+" seguido de 8 a 15 dígitos, el primero distinto de 0. No acepta espacios ni otros símbolos.
constexpr bool validPhone(const char *s) {
  if (s == nullptr || s[0] != '+') return false;
  size_t n = 0;
  for (size_t i = 1; s[i] != '\0'; i++) {
    if (s[i] < '0' || s[i] > '9') return false;
    if (++n > 15) return false;
  }
  return n >= 8 && s[1] != '0';
}

// Enmascara el número para los logs (es un dato personal): conserva "+" y 2 dígitos del inicio y 2 del final.
// "+525500000078" -> "+52*******78". Devuelve la longitud escrita.
constexpr size_t maskPhone(const char *s, char *out, size_t cap) {
  if (s == nullptr || out == nullptr || cap == 0) return 0;
  size_t len = 0;
  while (s[len] != '\0') len++;
  size_t o = 0;
  for (size_t i = 0; i < len && o + 1 < cap; i++) {
    const bool keep = (i < 3) || (i + 2 >= len);
    out[o++] = (keep && len >= 8) ? s[i] : (i == 0 ? s[i] : '*');
  }
  out[o] = '\0';
  return o;
}

// ---------------- Solicitud y texto ----------------
struct Request {
  bool epcKnown;          // hay una lectura RFID reciente que se asocia a esta alerta
  uint8_t epcLen;
  uint8_t epc[EPC_MAX];
  uint32_t epcAgeMs;      // antigüedad de esa lectura al generar la alerta
  bool simulated;         // origen de esa lectura (REAL / SIM)
  uint32_t suppressed;    // alertas omitidas por el intervalo desde el último SMS
  uint32_t requestedMs;   // millis() al generarse la alerta
};

namespace detail {
using tracelink::detail::Writer;

constexpr void composeInto(Writer &w, const Request &r, const char *dateTime, bool age, bool date, bool sup) {
  w.str("ALERTA RFID - ACCESO NO AUTORIZADO.");
  w.str(" EPC: ");
  if (r.epcKnown && r.epcLen > 0 && r.epcLen <= EPC_MAX) {
    w.hexBytes(r.epc, r.epcLen);
    if (age) {
      w.str(" (ult. lectura hace ");
      w.udec(r.epcAgeMs / 1000);
      w.str(" s, ");
      w.str(r.simulated ? "SIM" : "REAL");
      w.ch(')');
    }
  } else {
    w.str("no disponible");
  }
  w.ch('.');
  if (date && dateTime != nullptr && dateTime[0] != '\0') { w.ch(' '); w.str(dateTime); w.ch('.'); }
  if (sup && r.suppressed > 0) { w.str(" (+"); w.udec(r.suppressed); w.str(" omitidas)"); }
}

constexpr size_t compose(const Request &r, const char *dateTime, bool age, bool date, bool sup, char *out, size_t cap) {
  Writer w(out, cap);
  composeInto(w, r, dateTime, age, date, sup);
  w.terminate();
  return w.ok() ? w.len() : 0;
}
}  // namespace detail

// Texto ASCII de ALERTA. Siempre <= SMS_MAX_CHARS: si no cabe, descarta primero "omitidas", luego fecha/hora y
// luego la antigüedad de la lectura (el EPC y el encabezado siempre se conservan). `dateTime` puede ser nullptr:
// no se inventa fecha/hora. Devuelve la longitud (0 si `cap` es insuficiente).
constexpr size_t buildText(const Request &r, const char *dateTime, char *out, size_t cap) {
  if (out == nullptr || cap <= SMS_MAX_CHARS) return 0;
  size_t n = detail::compose(r, dateTime, true, true, true, out, cap);
  if (n != 0 && n <= SMS_MAX_CHARS) return n;
  n = detail::compose(r, dateTime, true, true, false, out, cap);
  if (n != 0 && n <= SMS_MAX_CHARS) return n;
  n = detail::compose(r, dateTime, true, false, false, out, cap);
  if (n != 0 && n <= SMS_MAX_CHARS) return n;
  n = detail::compose(r, dateTime, false, false, false, out, cap);
  return (n != 0 && n <= SMS_MAX_CHARS) ? n : 0;
}

// ---------------- Reloj del módem (AT+CCLK?) ----------------
// Entrada: "yy/MM/dd,hh:mm:ss" o "yy/MM/dd,hh:mm:ss±zz" (zz = cuartos de hora respecto a UTC).
// Solo se considera VÁLIDA si parece una fecha sincronizada con la red (año 2024..2069): los módems sin
// sincronizar devuelven fechas como 80/01/06 o 70/01/01. Salida: "2026-11-25 14:03:07 UTC-06:00".
constexpr int two(const char *s, size_t i) {
  return (s[i] >= '0' && s[i] <= '9' && s[i + 1] >= '0' && s[i + 1] <= '9') ? (s[i] - '0') * 10 + (s[i + 1] - '0') : -1;
}

constexpr bool formatClock(const char *c, char *out, size_t cap) {
  if (c == nullptr || out == nullptr || cap < 32) return false;
  size_t n = 0;
  while (c[n] != '\0') n++;
  if (n != 17 && n != 20) return false;
  if (c[2] != '/' || c[5] != '/' || c[8] != ',' || c[11] != ':' || c[14] != ':') return false;
  const int yy = two(c, 0), mo = two(c, 3), dd = two(c, 6), hh = two(c, 9), mi = two(c, 12), ss = two(c, 15);
  if (yy < 24 || yy > 69 || mo < 1 || mo > 12 || dd < 1 || dd > 31 || hh < 0 || hh > 23 || mi < 0 || mi > 59 || ss < 0 || ss > 59) return false;
  int tzMin = 0;
  bool tz = false, neg = false;
  if (n == 20) {
    if (c[17] != '+' && c[17] != '-') return false;
    const int q = two(c, 18);
    if (q < 0 || q > 96) return false;
    neg = (c[17] == '-');
    tzMin = q * 15;
    tz = true;
  }
  tracelink::detail::Writer w(out, cap);
  w.str("20");
  w.udec(static_cast<uint32_t>(yy / 10)); w.udec(static_cast<uint32_t>(yy % 10)); w.ch('-');
  w.udec(static_cast<uint32_t>(mo / 10)); w.udec(static_cast<uint32_t>(mo % 10)); w.ch('-');
  w.udec(static_cast<uint32_t>(dd / 10)); w.udec(static_cast<uint32_t>(dd % 10)); w.ch(' ');
  w.udec(static_cast<uint32_t>(hh / 10)); w.udec(static_cast<uint32_t>(hh % 10)); w.ch(':');
  w.udec(static_cast<uint32_t>(mi / 10)); w.udec(static_cast<uint32_t>(mi % 10)); w.ch(':');
  w.udec(static_cast<uint32_t>(ss / 10)); w.udec(static_cast<uint32_t>(ss % 10));
  if (tz) {
    w.str(" UTC"); w.ch(neg ? '-' : '+');
    const int th = tzMin / 60, tm = tzMin % 60;
    w.udec(static_cast<uint32_t>(th / 10)); w.udec(static_cast<uint32_t>(th % 10)); w.ch(':');
    w.udec(static_cast<uint32_t>(tm / 10)); w.udec(static_cast<uint32_t>(tm % 10));
  }
  w.terminate();
  return w.ok();
}

// ---------------- Limitador de intervalo ----------------
// La primera alerta pasa; las siguientes solo si transcurrió `intervalMs`. Aritmética sin signo: correcta al
// desbordar millis(). Las omitidas se cuentan y se reportan en el siguiente SMS.
class AlertLimiter {
public:
  constexpr AlertLimiter() : armed_(false), last_(0), suppressed_(0) {}

  constexpr bool allow(uint32_t nowMs, uint32_t intervalMs) {
    if (!armed_ || static_cast<uint32_t>(nowMs - last_) >= intervalMs) {
      armed_ = true;
      last_ = nowMs;
      return true;
    }
    suppressed_++;
    return false;
  }
  constexpr uint32_t remainingMs(uint32_t nowMs, uint32_t intervalMs) const {
    if (!armed_) return 0;
    const uint32_t el = static_cast<uint32_t>(nowMs - last_);
    return el >= intervalMs ? 0 : intervalMs - el;
  }
  // Devuelve y reinicia el contador de alertas omitidas.
  constexpr uint32_t takeSuppressed() { const uint32_t s = suppressed_; suppressed_ = 0; return s; }
  constexpr uint32_t suppressed() const { return suppressed_; }

private:
  bool armed_;
  uint32_t last_;
  uint32_t suppressed_;
};

// ---------------- Interruptor general (SMS_ALERTS_ENABLED) ----------------
// Configuración válida: con SMS DESACTIVADOS no se exige nada del número (se conserva tal cual); con SMS
// ACTIVADOS el número debe ser E.164 válido (vacío o mal formado = configuración inválida).
constexpr bool configValid(bool enabled, const char *number) { return !enabled || validPhone(number); }

// ¿Puede generarse y enviarse una alerta? Solo con el interruptor activado Y un número válido.
constexpr bool mayAlert(bool enabled, const char *number) { return enabled && validPhone(number); }

enum class Decision : uint8_t {
  NOT_ACTIVE = 0,  // (no usar DISABLED: es una macro de Arduino en esp32-hal-gpio.h) interruptor apagado (o número inválido): NO se encola, NO se envía, NO se consume el limitador
  SUPPRESSED,      // dentro del intervalo de protección: se omite y se cuenta
  ENQUEUE          // se encola una alerta para enviar
};

// Decisión ante un "false" VÁLIDO (la regla de negocio simulada; "true" e inválidos nunca llegan aquí).
// Con el interruptor apagado no se toca el limitador: activar el SMS más tarde no hereda estado.
constexpr Decision decide(bool enabled, const char *number, AlertLimiter &limiter, uint32_t nowMs, uint32_t intervalMs) {
  if (!mayAlert(enabled, number)) return Decision::NOT_ACTIVE;
  return limiter.allow(nowMs, intervalMs) ? Decision::ENQUEUE : Decision::SUPPRESSED;
}

}  // namespace smsalert
