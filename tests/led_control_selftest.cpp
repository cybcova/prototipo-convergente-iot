// Pruebas sin hardware de la lógica de los LEDs (led_control.h). Se validan con static_assert.
#include "../LilyGoReceptor/led_control.h"

using namespace ledctl;

template <size_t N> constexpr Cmd P(const char (&s)[N]) {   // literal C: sin el NUL terminal
  uint8_t b[16] = {};
  for (size_t i = 0; i + 1 < N; i++) b[i] = static_cast<uint8_t>(s[i]);
  return parse(b, N - 1);
}

// ---- Parseo exacto (longitud y contenido) ----
static_assert(P("true") == Cmd::TRUE_, "true");
static_assert(P("false") == Cmd::FALSE_, "false");
static_assert(P("TRUE") == Cmd::INVALID, "mayusculas no");
static_assert(P("True") == Cmd::INVALID, "capitalizado no");
static_assert(P("tru") == Cmd::INVALID, "prefijo de true");
static_assert(P("truee") == Cmd::INVALID, "true con un caracter extra");
static_assert(P("fals") == Cmd::INVALID, "prefijo de false");
static_assert(P("falsee") == Cmd::INVALID, "false con un caracter extra");
static_assert(P("true\n") == Cmd::INVALID, "con salto de linea no (estricto)");
static_assert(P(" true") == Cmd::INVALID, "con espacio no (estricto)");
static_assert(P("1") == Cmd::INVALID && P("0") == Cmd::INVALID && P("on") == Cmd::INVALID, "otros valores");
static_assert(P("{\"v\":true}") == Cmd::INVALID, "JSON no");
static_assert(P("") == Cmd::INVALID, "vacio");
static_assert(parse(nullptr, 4) == Cmd::INVALID, "puntero nulo");

// El payload NO está terminado en NUL: "true" seguido de basura fuera de la longitud se acepta; dentro, no.
constexpr bool noNulAssumption() {
  const uint8_t a[8] = {'t', 'r', 'u', 'e', 'X', 'Y', 'Z', 'W'};   // longitud 4: solo "true"
  const uint8_t b[8] = {'t', 'r', 'u', 'e', 0, 0, 0, 0};           // longitud 5 con NUL embebido: inválido
  const uint8_t c[8] = {'f', 'a', 'l', 's', 'e', 'X', 0, 0};       // longitud 6: inválido
  return parse(a, 4) == Cmd::TRUE_ && parse(b, 5) == Cmd::INVALID && parse(c, 6) == Cmd::INVALID && parse(c, 5) == Cmd::FALSE_;
}
static_assert(noNulAssumption(), "longitud manda, no el NUL");

// ---- Arranque: ambos apagados ----
static_assert(!Controller().greenOn() && !Controller().redOn(), "inicio apagado");

// ---- true / false ----
constexpr bool basic() {
  Controller c;
  if (!c.apply(Cmd::TRUE_, 1000) || !c.greenOn() || c.redOn()) return false;
  Controller d;
  return d.apply(Cmd::FALSE_, 1000) && d.redOn() && !d.greenOn();
}
static_assert(basic(), "true->verde, false->rojo, exclusivos");

// ---- 2 segundos exactos ----
constexpr bool timing() {
  Controller c;
  c.apply(Cmd::TRUE_, 5000);
  if (c.update(5000) || !c.greenOn()) return false;       // t=0
  if (c.update(6999) || !c.greenOn()) return false;       // t=1999 sigue encendido
  if (!c.update(7000) || c.greenOn() || c.redOn()) return false;  // t=2000 se apaga, ambos OFF
  if (c.update(9000)) return false;                        // ya apagado: no vuelve a "apagarse"
  return true;
}
static_assert(timing(), "apaga a los 2000 ms");

// ---- Nuevo mensaje válido: cambia de LED y REINICIA el contador ----
constexpr bool restart() {
  Controller c;
  c.apply(Cmd::TRUE_, 0);                 // verde desde t=0
  c.update(1500);                         // aún verde
  c.apply(Cmd::FALSE_, 1500);             // llega false a t=1500: rojo, verde apagado, reinicia
  if (!c.redOn() || c.greenOn()) return false;
  if (c.update(3499) || !c.redOn()) return false;   // 1999 ms desde el reinicio: sigue
  if (!c.update(3500) || c.redOn()) return false;   // 2000 ms desde el reinicio: se apaga
  // mismo valor repetido también reinicia
  Controller d;
  d.apply(Cmd::TRUE_, 0);
  d.apply(Cmd::TRUE_, 1900);
  return !d.update(3899) && d.greenOn() && d.update(3900);
}
static_assert(restart(), "reinicio del temporizador y cambio de LED");

// ---- Mensaje inválido: no cambia nada ni reinicia ----
constexpr bool ignoreInvalid() {
  Controller c;
  c.apply(Cmd::TRUE_, 0);
  if (c.apply(Cmd::INVALID, 1500)) return false;      // ignorado
  if (!c.greenOn()) return false;                     // sigue verde
  if (!c.update(2000) || c.greenOn()) return false;   // el temporizador original NO se reinició
  Controller d;                                       // inválido con todo apagado: sigue apagado
  return !d.apply(Cmd::INVALID, 100) && !d.greenOn() && !d.redOn();
}
static_assert(ignoreInvalid(), "inválido se ignora sin reiniciar");

// ---- Desbordamiento de millis() (uint32) ----
constexpr bool wrap() {
  Controller c;
  c.apply(Cmd::FALSE_, 0xFFFFFC00u);          // 1024 ms antes del desbordamiento
  if (c.update(0xFFFFFFFFu) || !c.redOn()) return false;   // 1023 ms
  if (c.update(0x000003CFu) || !c.redOn()) return false;   // 1999 ms (cruzó 0)
  return c.update(0x000003D0u) && !c.redOn();              // 2000 ms
}
static_assert(wrap(), "correcto al desbordar millis()");

// ---- Invariante: nunca ambos encendidos en ninguna secuencia ----
constexpr bool neverBoth() {
  Controller c;
  const Cmd seq[6] = {Cmd::TRUE_, Cmd::FALSE_, Cmd::INVALID, Cmd::TRUE_, Cmd::FALSE_, Cmd::TRUE_};
  uint32_t t = 0;
  for (Cmd x : seq) {
    c.apply(x, t);
    if (c.greenOn() && c.redOn()) return false;
    t += 700;
    c.update(t);
    if (c.greenOn() && c.redOn()) return false;
  }
  return true;
}
static_assert(neverBoth(), "nunca ambos encendidos");

// ---- Pines pedidos ----
static_assert(GREEN_PIN == 18 && RED_PIN == 19 && ON_MS == 2000, "pines y duracion");

// =====================================================================================
// Control MANUAL (tópico led/command) y convivencia con los pulsos
// =====================================================================================
template <size_t N> constexpr Manual M(const char (&s)[N]) {
  uint8_t b[16] = {};
  for (size_t i = 0; i + 1 < N; i++) b[i] = static_cast<uint8_t>(s[i]);
  return parseManual(b, N - 1);
}

// ---- Parseo: exacto por longitud/contenido, sin distinguir mayúsculas ----
static_assert(COMMAND_IGNORE_CASE, "comandos manuales sin distinguir mayusculas");
static_assert(M("red") == Manual::RED && M("green") == Manual::GREEN && M("none") == Manual::NONE, "minusculas");
static_assert(M("RED") == Manual::RED && M("Green") == Manual::GREEN && M("NoNe") == Manual::NONE, "otras mayusculas");
static_assert(M("re") == Manual::INVALID && M("redd") == Manual::INVALID && M("gree") == Manual::INVALID, "prefijos/extras");
static_assert(M("greens") == Manual::INVALID && M("non") == Manual::INVALID && M("nonee") == Manual::INVALID, "mas prefijos/extras");
static_assert(M("red\n") == Manual::INVALID && M(" red") == Manual::INVALID && M("red ") == Manual::INVALID, "sin espacios ni saltos");
static_assert(M("true") == Manual::INVALID && M("false") == Manual::INVALID, "los pulsos no son comandos manuales");
static_assert(M("blue") == Manual::INVALID && M("off") == Manual::INVALID && M("") == Manual::INVALID, "otros valores");
static_assert(parseManual(nullptr, 3) == Manual::INVALID, "puntero nulo");
// ...y los comandos manuales no son pulsos
static_assert(P("red") == Cmd::INVALID && P("none") == Cmd::INVALID, "red/none no son pulsos");
// La longitud manda, no el NUL: "red" seguido de basura fuera de la longitud se acepta; dentro, no
constexpr bool manualNoNul() {
  const uint8_t a[6] = {'r', 'e', 'd', 'X', 'Y', 'Z'};
  const uint8_t b[6] = {'r', 'e', 'd', 0, 0, 0};
  return parseManual(a, 3) == Manual::RED && parseManual(b, 4) == Manual::INVALID && parseManual(a, 6) == Manual::INVALID;
}
static_assert(manualNoNul(), "longitud manda en manual");
// Los pulsos siguen siendo estrictos en minúsculas aunque los manuales no lo sean
static_assert(P("TRUE") == Cmd::INVALID && P("FALSE") == Cmd::INVALID, "pulsos siguen estrictos");

// ---- Manual: estados ----
constexpr bool manualStates() {
  Controller c;
  if (!c.applyManual(Manual::RED) || !c.redOn() || c.greenOn()) return false;
  if (!c.applyManual(Manual::GREEN) || !c.greenOn() || c.redOn()) return false;
  if (!c.applyManual(Manual::NONE) || c.greenOn() || c.redOn()) return false;
  return !c.applyManual(Manual::INVALID) && !c.greenOn() && !c.redOn();
}
static_assert(manualStates(), "red/green/none");

// Un comando manual NO caduca a los 2 s ni mucho después (ni al desbordar millis())
constexpr bool manualSticky() {
  Controller c;
  c.applyManual(Manual::RED);
  const uint32_t times[8] = {0u, 1999u, 2000u, 2001u, 60000u, 600000u, 0xFFFFFFFFu, 5u};
  for (uint32_t t : times) {
    if (c.update(t) || !c.redOn()) return false;
  }
  Controller g;
  g.applyManual(Manual::GREEN);
  return !g.update(2000) && g.greenOn() && !g.pulseActive();
}
static_assert(manualSticky(), "manual sin apagado automatico");

// ---- El temporizador de un pulso anterior NO apaga un LED activado manualmente ----
constexpr bool manualCancelsPulse() {
  Controller c;
  c.apply(Cmd::TRUE_, 0);                 // pulso verde desde t=0
  c.applyManual(Manual::RED);             // t~1900: manual rojo prevalece
  if (!c.redOn() || c.greenOn() || c.pulseActive()) return false;
  if (c.update(2000) || !c.redOn()) return false;       // el pulso anterior ya no apaga nada
  if (c.update(5000) || !c.redOn()) return false;
  // manual NONE durante un pulso: apaga y cancela el temporizador
  Controller d;
  d.apply(Cmd::FALSE_, 100);
  d.applyManual(Manual::NONE);
  if (d.greenOn() || d.redOn() || d.pulseActive()) return false;
  return !d.update(5000);                  // no hay "apagado" posterior (ya estaba apagado)
}
static_assert(manualCancelsPulse(), "manual prevalece sobre el temporizador anterior");

// ---- Un pulso posterior sustituye a lo manual y termina con ambos apagados (comportamiento actual de los pulsos) ----
constexpr bool pulseAfterManual() {
  Controller c;
  c.applyManual(Manual::RED);
  c.apply(Cmd::TRUE_, 10000);              // llega true: verde 2 s
  if (!c.greenOn() || c.redOn() || !c.pulseActive()) return false;
  if (c.update(11999) || !c.greenOn()) return false;
  if (!c.update(12000) || c.greenOn() || c.redOn()) return false;   // termina en OFF, no vuelve a rojo
  return true;
}
static_assert(pulseAfterManual(), "pulso posterior sustituye a lo manual");

// ---- Reinicio de pulsos: comportamiento previo intacto ----
constexpr bool pulseRestartStillWorks() {
  Controller c;
  c.apply(Cmd::TRUE_, 0);
  c.apply(Cmd::FALSE_, 1500);
  return c.redOn() && !c.update(3499) && c.update(3500) && !c.redOn();
}
static_assert(pulseRestartStillWorks(), "reinicio de pulsos intacto");

// ---- Inválido no cambia nada (ni manual ni pulso) ----
constexpr bool invalidNoChange() {
  Controller c;
  c.applyManual(Manual::GREEN);
  c.apply(Cmd::INVALID, 50);
  c.applyManual(Manual::INVALID);
  return c.greenOn() && !c.redOn() && !c.pulseActive();
}
static_assert(invalidNoChange(), "invalidos no cambian el estado");

// ---- Nombre del estado FÍSICO (lo que se publica) ----
constexpr bool cmpName(const char *a, const char *b) { size_t i = 0; for (; a[i] && b[i]; i++) if (a[i] != b[i]) return false; return a[i] == b[i]; }
static_assert(cmpName(physicalName(true, false), "green"), "green");
static_assert(cmpName(physicalName(false, true), "red"), "red");
static_assert(cmpName(physicalName(false, false), "none"), "none");

// El nombre publicado se deriva de los GPIO aplicados, para toda secuencia mezclada de órdenes
constexpr bool physicalMatchesController() {
  Controller c;
  uint32_t t = 0;
  const int seq[9] = {1, 2, 3, 4, 5, 0, 1, 3, 5};   // 1/2 = pulso true/false; 3/4/5 = manual red/green/none; 0 = tiempo
  for (int op : seq) {
    if (op == 1) c.apply(Cmd::TRUE_, t);
    else if (op == 2) c.apply(Cmd::FALSE_, t);
    else if (op == 3) c.applyManual(Manual::RED);
    else if (op == 4) c.applyManual(Manual::GREEN);
    else if (op == 5) c.applyManual(Manual::NONE);
    else t += 2500;
    c.update(t);
    if (c.greenOn() && c.redOn()) return false;
    const char *n = physicalName(c.greenOn(), c.redOn());
    const bool ok = c.greenOn() ? cmpName(n, "green") : c.redOn() ? cmpName(n, "red") : cmpName(n, "none");
    if (!ok) return false;
    t += 100;
  }
  return true;
}
static_assert(physicalMatchesController(), "estado publicado = estado fisico");

int main() { return 0; }
