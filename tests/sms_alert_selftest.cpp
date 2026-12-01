// Pruebas sin hardware de la alerta SMS (sms_alert.h, sms_config.h). Se validan con static_assert.
#include "../LilyGoReceptor/sms_config.h"
#include "../LilyGoReceptor/sms_alert.h"

using namespace smsalert;

constexpr size_t slen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
constexpr bool eq(const char *a, const char *b) { size_t i = 0; for (; a[i] && b[i]; i++) if (a[i] != b[i]) return false; return a[i] == b[i]; }
constexpr bool contains(const char *s, const char *sub) {
  for (size_t i = 0; s[i]; i++) { size_t j = 0; while (sub[j] && s[i + j] == sub[j]) j++; if (!sub[j]) return true; }
  return false;
}

// ---------------- Configuración ----------------
// La prueba NO depende del valor que el usuario haya puesto en sms_config.h (ni de la bandera ni del número):
// solo comprueba que la configuración REAL cumple la misma regla que aplica el firmware al compilar.
static_assert(configValid(SMS_ALERTS_ENABLED, ALERT_PHONE_NUMBER), "configuracion real de sms_config.h valida (bandera + numero)");
static_assert(static_cast<bool>(SMS_ALERTS_ENABLED) == SMS_ALERTS_ENABLED, "SMS_ALERTS_ENABLED es booleana");
static_assert(SMS_MIN_INTERVAL_MS >= 60000UL, "intervalo de proteccion razonable (>= 1 min)");
static_assert(SMS_EPC_MAX_AGE_MS <= 120000UL && SMS_REQUEST_MAX_AGE_MS >= SMS_RETRY_PAUSE_MS, "ventanas coherentes");

// ---------------- Validación del número (E.164) ----------------
static_assert(validPhone("+525500000000"), "Mexico ficticio");
static_assert(validPhone("+15550000000"), "EEUU ficticio");
static_assert(validPhone("+12345678"), "minimo 8 digitos");
static_assert(validPhone("+123456789012345"), "maximo 15 digitos");
static_assert(!validPhone("+1234567"), "7 digitos: corto");
static_assert(!validPhone("+1234567890123456"), "16 digitos: largo");
static_assert(!validPhone("5255000000"), "sin +");
static_assert(!validPhone("+52 55 0000 0000"), "con espacios");
static_assert(!validPhone("+52-5500000000"), "con guion");
static_assert(!validPhone("+(52)5500000000"), "con parentesis");
static_assert(!validPhone("+0525500000000"), "empieza con 0");
static_assert(!validPhone("+52550000000a"), "letra");
static_assert(!validPhone("+"), "solo +");
static_assert(!validPhone(""), "vacio");
static_assert(!validPhone(nullptr), "nulo");
static_assert(!validPhone("00525500000000"), "prefijo 00 no E.164");

// ---------------- Enmascarado para logs ----------------
constexpr bool maskIs(const char *num, const char *want) {
  char b[32] = {};
  size_t n = maskPhone(num, b, sizeof(b));
  return n == slen(want) && eq(b, want);
}
static_assert(maskIs("+525500000078", "+52********78"), "enmascarado MX");
static_assert(maskIs("+15550000099", "+15*******99"), "enmascarado US");
static_assert(!contains("+52********78", "5500"), "no deja digitos intermedios");
constexpr bool maskSmallBuf() { char b[6] = {}; return maskPhone("+525500000078", b, sizeof(b)) == 5 && b[5] == '\0'; }
static_assert(maskSmallBuf(), "buffer pequeno: trunca sin desbordar");
static_assert(maskPhone(nullptr, nullptr, 4) == 0, "nulo");

// ---------------- Texto del SMS ----------------
constexpr Request req(bool known, uint8_t len, bool sim, uint32_t ageMs, uint32_t sup) {
  Request r{};
  r.epcKnown = known; r.epcLen = len; r.simulated = sim; r.epcAgeMs = ageMs; r.suppressed = sup; r.requestedMs = 0;
  const uint8_t base[12] = {0xE2, 0x80, 0x68, 0x94, 0x00, 0x00, 0x50, 0x12, 0x34, 0x56, 0x7A, 0xC9};
  for (size_t i = 0; i < len && i < EPC_MAX; i++) r.epc[i] = (i < 12) ? base[i] : 0xAB;
  return r;
}
constexpr bool textIs(const Request &r, const char *dt, const char *want) {
  char b[200] = {};
  size_t n = buildText(r, dt, b, sizeof(b));
  return n == slen(want) && eq(b, want);
}

static_assert(textIs(req(true, 12, false, 12000, 0), "2026-11-25 14:03:07 UTC-06:00",
  "ALERTA RFID - ACCESO NO AUTORIZADO. EPC: E28068940000501234567AC9 (ult. lectura hace 12 s, REAL). 2026-11-25 14:03:07 UTC-06:00."),
  "texto completo con EPC y fecha");
static_assert(textIs(req(true, 12, true, 3400, 0), nullptr,
  "ALERTA RFID - ACCESO NO AUTORIZADO. EPC: E28068940000501234567AC9 (ult. lectura hace 3 s, SIM)."),
  "sin fecha: no se inventa");
static_assert(textIs(req(false, 0, false, 0, 0), nullptr,
  "ALERTA RFID - ACCESO NO AUTORIZADO. EPC: no disponible."), "sin EPC");
static_assert(textIs(req(false, 0, false, 0, 0), "2026-11-25 14:03:07 UTC-06:00",
  "ALERTA RFID - ACCESO NO AUTORIZADO. EPC: no disponible. 2026-11-25 14:03:07 UTC-06:00."), "sin EPC con fecha");
static_assert(textIs(req(true, 12, false, 0, 4), nullptr,
  "ALERTA RFID - ACCESO NO AUTORIZADO. EPC: E28068940000501234567AC9 (ult. lectura hace 0 s, REAL). (+4 omitidas)"),
  "con alertas omitidas");
static_assert(textIs(req(true, 12, false, 0, 0), "", "ALERTA RFID - ACCESO NO AUTORIZADO. EPC: E28068940000501234567AC9 (ult. lectura hace 0 s, REAL)."),
  "fecha vacia = sin fecha");

// Siempre <= 160 caracteres, solo ASCII imprimible, para el peor caso (EPC de 32 B, todo presente)
constexpr bool worstCaseFits() {
  const uint32_t sups[3] = {0, 7, 4000000000u};
  for (uint32_t sup : sups) {
    const uint8_t lens[4] = {1, 12, 24, 32};
    for (uint8_t len : lens) {
      Request r = req(true, len, true, 4000000000u, sup);
      char b[200] = {};
      size_t n = buildText(r, "2026-11-25 14:03:07 UTC-06:00", b, sizeof(b));
      if (n == 0 || n > SMS_MAX_CHARS || slen(b) != n) return false;
      for (size_t i = 0; i < n; i++) if (b[i] < 32 || b[i] > 126) return false;
      if (!contains(b, "ACCESO NO AUTORIZADO")) return false;
      if (!contains(b, "EPC: ")) return false;
    }
  }
  return true;
}
static_assert(worstCaseFits(), "nunca excede 160 caracteres ni sale del ASCII");

// El EPC completo se conserva aunque haya que recortar lo opcional (EPC de 32 B)
constexpr bool longEpcKept() {
  Request r = req(true, 32, false, 5000, 3);
  char b[200] = {};
  size_t n = buildText(r, "2026-11-25 14:03:07 UTC-06:00", b, sizeof(b));
  // 32 bytes = 64 caracteres hex: E280...C9 ABAB...
  return n != 0 && n <= SMS_MAX_CHARS && contains(b, "E28068940000501234567AC9ABABABABABABABABABABABABABABABABABABABAB");
}
static_assert(longEpcKept(), "EPC completo preservado");

// Buffer insuficiente o nulo
constexpr bool smallBuffers() {
  char b[100] = {};
  return buildText(req(true, 12, false, 0, 0), nullptr, b, sizeof(b)) == 0 &&
         buildText(req(true, 12, false, 0, 0), nullptr, nullptr, 200) == 0;
}
static_assert(smallBuffers(), "buffer insuficiente rechazado");

// ---------------- Reloj del módem ----------------
constexpr bool clockIs(const char *in, const char *want) {
  char b[48] = {};
  if (!formatClock(in, b, sizeof(b))) return false;
  return eq(b, want);
}
static_assert(clockIs("26/11/25,14:03:07-24", "2026-11-25 14:03:07 UTC-06:00"), "con zona negativa (-24 cuartos = -6 h)");
static_assert(clockIs("26/11/25,14:03:07+22", "2026-11-25 14:03:07 UTC+05:30"), "zona +5:30");
static_assert(clockIs("26/11/25,14:03:07+00", "2026-11-25 14:03:07 UTC+00:00"), "UTC");
static_assert(clockIs("26/01/05,09:08:07", "2026-01-05 09:08:07"), "sin zona horaria");
constexpr bool clockRejects(const char *in) { char b[48] = {}; return !formatClock(in, b, sizeof(b)); }
static_assert(clockRejects("80/01/06,00:00:12+00"), "reloj sin sincronizar (1980)");
static_assert(clockRejects("70/01/01,00:00:00+00"), "reloj sin sincronizar (1970)");
static_assert(clockRejects("23/12/31,23:59:59+00"), "anterior a 2024");
static_assert(clockRejects("26/13/25,14:03:07-24"), "mes 13");
static_assert(clockRejects("26/11/32,14:03:07-24"), "dia 32");
static_assert(clockRejects("26/11/25,24:03:07-24"), "hora 24");
static_assert(clockRejects("26/11/25,14:60:07-24"), "minuto 60");
static_assert(clockRejects("26/11/25,14:03:60-24"), "segundo 60");
static_assert(clockRejects("26-11-25,14:03:07-24"), "separadores incorrectos");
static_assert(clockRejects("26/11/25,14:03:07*24"), "signo incorrecto");
static_assert(clockRejects("26/11/25 14:03:07-24"), "falta la coma");
static_assert(clockRejects(""), "vacio");
static_assert(clockRejects("ERROR"), "basura");
static_assert(clockRejects("26/11/25,14:03:07-99"), "zona fuera de rango");
static_assert(!formatClock(nullptr, nullptr, 0), "nulo");
constexpr bool clockSmallBuf() { char b[16] = {}; return !formatClock("26/11/25,14:03:07-24", b, sizeof(b)); }
static_assert(clockSmallBuf(), "buffer pequeno");

// ---------------- Limitador de intervalo ----------------
constexpr bool limiter() {
  AlertLimiter l;
  const uint32_t I = 300000;
  if (!l.allow(1000, I)) return false;                 // la primera siempre pasa
  if (l.allow(1001, I) || l.allow(200000, I) || l.allow(300999, I)) return false;   // dentro del intervalo
  if (l.suppressed() != 3) return false;
  if (l.remainingMs(1000 + 100000, I) != 200000) return false;
  if (!l.allow(301000, I)) return false;               // justo al cumplirse
  if (l.takeSuppressed() != 3 || l.suppressed() != 0) return false;
  if (l.allow(301001, I)) return false;                // reinicia el conteo del intervalo
  return l.takeSuppressed() == 1;
}
static_assert(limiter(), "limitador");

// Correcto al desbordar millis()
constexpr bool limiterWrap() {
  AlertLimiter l;
  const uint32_t I = 300000;
  l.allow(0xFFFFFF00u, I);
  if (l.allow(0x00001000u, I)) return false;           // ~4 s despues (cruzando 0): suprimida
  return l.allow(0xFFFFFF00u + I, I);                  // exactamente I despues: permitida
}
static_assert(limiterWrap(), "limitador cruza el desbordamiento");

// ---------------- Interruptor general SMS_ALERTS_ENABLED ----------------
// Tabla de verdad de la configuración: (bandera, número) -> ¿configuración válida? ¿puede alertar?
constexpr const char *VALID_NUM = "+525500000000";   // ficticio
constexpr const char *BAD_NUM = "+52 55 0000 0000";
// Bandera apagada: el número se CONSERVA y no se valida (vacío, válido o inválido compilan) y nunca se alerta
static_assert(configValid(false, "") && !mayAlert(false, ""), "apagado + vacio: compila, sin SMS");
static_assert(configValid(false, VALID_NUM) && !mayAlert(false, VALID_NUM), "apagado + numero valido: compila, sin SMS");
static_assert(configValid(false, BAD_NUM) && !mayAlert(false, BAD_NUM), "apagado + numero invalido: compila, sin SMS");
// Bandera encendida: valida y alerta solo con número válido; vacío o inválido = error claro (no compila)
static_assert(configValid(true, VALID_NUM) && mayAlert(true, VALID_NUM), "encendido + numero valido: alerta");
static_assert(!configValid(true, "") && !mayAlert(true, ""), "encendido + vacio: configuracion invalida");
static_assert(!configValid(true, BAD_NUM) && !mayAlert(true, BAD_NUM), "encendido + invalido: configuracion invalida");
static_assert(!configValid(true, nullptr) && !mayAlert(true, nullptr), "encendido + nulo: invalida");

// decide(): ante un "false" valido
constexpr bool decisions() {
  const uint32_t I = 300000;
  // Apagado: NOT_ACTIVE siempre, aunque el numero sea valido; NO consume ni cuenta nada en el limitador
  AlertLimiter off;
  const uint32_t times[4] = {0u, 1u, 1000u, 400000u};
  for (uint32_t t : times) {
    if (decide(false, VALID_NUM, off, t, I) != Decision::NOT_ACTIVE) return false;
  }
  if (off.suppressed() != 0) return false;                       // nada se contabilizo como omitido
  // ...y al activarlo despues, la primera alerta pasa de inmediato (el limitador no heredo estado)
  if (decide(true, VALID_NUM, off, 5, I) != Decision::ENQUEUE) return false;

  // Encendido: el comportamiento actual se conserva (primera pasa, siguientes se omiten, vuelve a pasar al cumplirse)
  AlertLimiter on;
  if (decide(true, VALID_NUM, on, 1000, I) != Decision::ENQUEUE) return false;
  if (decide(true, VALID_NUM, on, 2000, I) != Decision::SUPPRESSED) return false;
  if (decide(true, VALID_NUM, on, 100000, I) != Decision::SUPPRESSED) return false;
  if (on.suppressed() != 2) return false;
  if (decide(true, VALID_NUM, on, 301000, I) != Decision::ENQUEUE) return false;
  if (on.takeSuppressed() != 2) return false;

  // Encendido pero numero invalido o vacio: nunca se encola (defensa si se quitara el static_assert)
  AlertLimiter bad;
  if (decide(true, "", bad, 0, I) != Decision::NOT_ACTIVE || decide(true, BAD_NUM, bad, 0, I) != Decision::NOT_ACTIVE) return false;
  return bad.suppressed() == 0;
}
static_assert(decisions(), "decide(): apagado no encola ni consume el limitador; encendido conserva el comportamiento");

int main() { return 0; }
