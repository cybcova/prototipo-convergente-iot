// LilyGO T-SIM7070G: receptor de eventos RFID con trazabilidad enviados por el ESP32-C6 coordinador.
// Ver PROTOCOLO_C6_LILYGO.md.
//
// Mecanismo heredado de Ejemplos/c6_lilygo/lilyGo (sin cambios de pines ni velocidad):
//   Serial   = monitor USB, 115200
//   Serial2  = UART desde el C6, 115200 8N1, RX=GPIO32, TX=GPIO33
// Diferencias respecto al ejemplo (que usaba readStringUntil('\n') bloqueante, sin validar):
//   - Lectura NO bloqueante carácter a carácter, con límite de longitud y timeout de línea incompleta.
//   - Validación completa de cada línea (prefijo, checksum, campos, hex, rangos).
//   - Detección de pérdidas/duplicados por número de secuencia del enlace.
//   - ACK opcional por GPIO33 (TX) hacia el C6 (el C6 no depende de él para funcionar).
//
// Placa en Arduino IDE: el ejemplo no la documenta. Se verificó la compilación con "ESP32 Dev Module"
// (esp32:esp32:esp32, core 3.3.8); la T-SIM7070G usa un ESP32-WROVER, por lo que "ESP32 Wrover Module"
// también debería servir (sin probar).
//
// MQTT (nuevo): cada evento válido se publica por red celular en un tópico fijo y exclusivo
// (mqtt_config.h), replicando la conexión de Ejemplos/lilygoTelcel (TinyGSM SIM7070 + PubSubClient).
// Ver DISENO_MQTT_RFID.md. Reparto de trabajo:
//   loop()     -> UART del coordinador (Serial2): recibe, valida, muestra, ENCOLA y responde ACK. Nunca espera al módem.
//   mqttTask   -> ÚNICO que toca el módem (Serial1) y MQTT: enciende/inicializa, conecta/reconecta y publica la cola.
// LEDs (GPIO18 verde, GPIO19 rojo): "true"/"false" en response = pulso de 2 s; "red"/"green"/"none" en led/command =
// control manual sin caducidad; el estado físico se publica (retenido) en led/state. Ver DISENO_MQTT_RFID.md §11-12.
// SMS (nuevo): un "false" válido en response genera una alerta SMS (ACCESO NO AUTORIZADO) al número de sms_config.h.
//   REGLA SIMULADA: hoy ese booleano viene de un servicio aleatorio de demostración; se sustituirá por una decisión real.
//   Interruptor general: SMS_ALERTS_ENABLED en sms_config.h (false = ningún SMS aunque haya número configurado).
//   Se envía desde mqttTask (único dueño del módem) con TinyGSM sendSMS(); "aceptado" por el módem NO garantiza entrega.
// SEMÁNTICA: el ACK al coordinador significa "línea UART recibida y válida". NO significa publicado en MQTT.
//            publish() de PubSubClient (QoS 0) devuelve true al escribir en el socket; tampoco es ACK del broker.

#define TINY_GSM_MODEM_SIM7070       // igual que el ejemplo
#define SerialAT Serial1             // UART del módem (GPIO26/27), igual que el ejemplo

#include <Arduino.h>
#include <TinyGsmClient.h>
#include <PubSubClient.h>
#include "trace_link.h"
#include "mqtt_config.h"
#include "rfid_json.h"
#include "mqtt_rx.h"
#include "led_control.h"
#include "sms_config.h"
#include "sms_alert.h"

// Interruptor general (sms_config.h: SMS_ALERTS_ENABLED). Con false NO se encola ni se envía ningún SMS y el número
// se conserva sin comprobarse. Con true el número se valida al COMPILAR (E.164): vacío o mal formado = error.
static_assert(smsalert::configValid(SMS_ALERTS_ENABLED, ALERT_PHONE_NUMBER),
              "SMS_ALERTS_ENABLED=true en sms_config.h exige un ALERT_PHONE_NUMBER valido: formato E.164, p. ej. \"+525500000000\" "
              "(sin espacios ni guiones); esta vacio o mal formado");
// true solo si el interruptor esta activado Y el numero es valido (el static_assert garantiza lo segundo).
constexpr bool SMS_ENABLED = smsalert::mayAlert(SMS_ALERTS_ENABLED, ALERT_PHONE_NUMBER);

#define RX_PIN 32  // desde TX (GPIO10) del C6
#define TX_PIN 33  // hacia RX (GPIO11) del C6 (solo ACK)
#define LINK_BAUD 115200

const unsigned long LINE_TIMEOUT_MS = 1000;   // línea sin '\n' durante este tiempo = incompleta
const unsigned long STATS_EVERY_MS = 30000;
const bool SEND_ACK = true;                   // false = no responder al C6

// ---------------- Estado de recepción ----------------
static char rxBuf[tracelink::LINE_LEN_MAX + 1];
static size_t rxLen = 0;
static bool rxOverflow = false;
static unsigned long lastByteMs = 0;

// ---------------- Contadores / seguimiento de secuencia ----------------
static uint32_t okCount = 0, errCount = 0, gapEvents = 0, lostTotal = 0, dupCount = 0, outOfOrder = 0, incompleteCount = 0;
static uint32_t errByReason[16] = {0};
static bool haveSeq = false;
static uint32_t lastSeq = 0;
static uint32_t lastSession = 0;
static unsigned long lastStats = 0;

static void printHexBytes(const uint8_t *b, size_t n) {
  for (size_t i = 0; i < n; i++) Serial.printf("%02X", b[i]);
}

// Muestra una línea defectuosa sin caracteres de control (máx. 70 caracteres).
static void printSanitized(const char *s, size_t n) {
  const size_t m = n < 70 ? n : 70;
  for (size_t i = 0; i < m; i++) Serial.write((s[i] >= 32 && s[i] < 127) ? s[i] : '.');
  if (n > m) Serial.print("...");
}

static void reportError(tracelink::Parse why, const char *line, size_t n) {
  errCount++;
  errByReason[static_cast<uint8_t>(why) & 0x0F]++;
  Serial.printf("\n[ERROR RX] motivo=%s | %u bytes | linea=\"", tracelink::parseName(why), (unsigned)n);
  printSanitized(line, n);
  Serial.println("\"");
}

static void sendAck(uint32_t seq) {
  if (!SEND_ACK) return;
  char ack[40];
  if (tracelink::buildAck(seq, ack, sizeof(ack)) > 0) Serial2.println(ack);
}

static void showEvent(const tracelink::Event &e, const char *linkState) {
  Serial.println();
  Serial.println("[EVENTO RFID]");
  Serial.printf("MSG ID: %u\n", (unsigned)e.msgId);
  Serial.print("EPC: ");
  printHexBytes(e.epc, e.epcLen);
  Serial.printf(" (%u bytes)\n", (unsigned)e.epcLen);
  Serial.printf("RSSI LECTOR: %d\n", (int)e.rssiReader);
  Serial.printf("RSSI ZIGBEE: %d dBm\n", (int)e.rssiZigbee);
  Serial.printf("ORIGEN: %s\n", e.simulated ? "SIMULADO" : "REAL");
  Serial.print("COORDINADOR: ESP32-C6");
  if (e.coordKnown) { Serial.print(" (IEEE "); printHexBytes(e.coordIeee, 8); Serial.print(")"); }
  Serial.printf(" sesion %08lX\n", (unsigned long)e.session);
  Serial.printf("DISPOSITIVO ORIGEN: 0x%04X", e.srcNwk);
  if (e.ieeeKnown) { Serial.print(" (IEEE "); printHexBytes(e.srcIeee, 8); Serial.print(")"); }
  Serial.println();
  Serial.printf("ESTADO ZIGBEE: %s\n",
                e.status == 'V' ? "VALIDO" : e.status == 'D' ? "DUPLICADO (MSG ID repetido en Zigbee)" : "VALIDO TRAS SALTO DE MSG ID (posible perdida en Zigbee)");
  // Tiempos: uptime del COORDINADOR (no hora real; el emisor no informa cuándo leyó la etiqueta).
  Serial.printf("T RECEPCION COORDINADOR: %lu ms (uptime del coordinador)\n", (unsigned long)e.tRxMs);
  Serial.printf("T TRANSMISION SERIAL: %lu ms (uptime del coordinador)\n", (unsigned long)e.tTxMs);
  Serial.printf("T RECEPCION LILYGO: %lu ms (uptime del LilyGO)\n", millis());
  Serial.println();
  Serial.println("[TRANSPORTE SERIAL]");
  Serial.printf("SEQ: %lu\n", (unsigned long)e.seq);
  Serial.printf("ESTADO: %s\n", linkState);
  Serial.println("CHECKSUM: OK");
}

// =====================================================================================
// LEDs: pulsos ("true"/"false" en response) y control MANUAL ("red"/"green"/"none" en led/command)
// =====================================================================================
// El callback MQTT (corre en mqttTask, que puede quedar minutos esperando red) NO controla el tiempo ni los GPIO:
// solo valida y deposita la orden en una cola. loop() (cada ~1 ms) es el ÚNICO dueño de los GPIO, del millis()
// y de ledctl::Controller. Gana la última orden válida; una orden manual cancela el temporizador de un pulso.
//
// Estado FÍSICO publicado en led/state: lo escribe ledWrite() (lo realmente aplicado a los GPIO) y lo lee mqttTask.
// ledAppliedMask se escribe ANTES de incrementar ledStateVersion; mqttTask lee primero la versión y luego la máscara
// (si la máscara es más nueva que la versión, solo se vuelve a publicar el mismo estado: inofensivo).
enum LedOp : uint8_t { OP_PULSE_TRUE = 1, OP_PULSE_FALSE = 2, OP_MANUAL_RED = 3, OP_MANUAL_GREEN = 4, OP_MANUAL_NONE = 5 };
static QueueHandle_t ledQueue = nullptr;
static ledctl::Controller leds;
static volatile uint32_t ledQueueFull = 0, ledIgnored = 0;
static volatile uint8_t ledAppliedMask = 0;      // bit0 = GPIO18 (verde) en HIGH, bit1 = GPIO19 (rojo) en HIGH
static volatile uint32_t ledStateVersion = 0;    // +1 en cada orden válida aplicada y en cada apagado por temporizador

static void ledWrite(bool green, bool red) {
  // Primero se apaga lo que debe apagarse y después se enciende: nunca ambos encendidos, ni un instante.
  if (!green) digitalWrite(ledctl::GREEN_PIN, LOW);
  if (!red) digitalWrite(ledctl::RED_PIN, LOW);
  if (green) digitalWrite(ledctl::GREEN_PIN, HIGH);
  if (red) digitalWrite(ledctl::RED_PIN, HIGH);
  ledAppliedMask = static_cast<uint8_t>((green ? 1 : 0) | (red ? 2 : 0));   // lo aplicado a los GPIO
  ledStateVersion = ledStateVersion + 1;                                    // avisa a mqttTask para publicar
}

// Encola una orden (desde el callback MQTT). Nunca bloquea.
static void ledPost(uint8_t raw) {   // uint8_t y no LedOp: el generador de prototipos de Arduino los pone antes del enum
  if (ledQueue == nullptr || xQueueSend(ledQueue, &raw, 0) != pdTRUE) {
    ledQueueFull = ledQueueFull + 1;
    Serial.println("[LED] AVISO: cola de ordenes llena; mensaje no aplicado");
  }
}

static void ledPoll() {
  uint8_t raw;
  while (ledQueue != nullptr && xQueueReceive(ledQueue, &raw, 0) == pdTRUE) {
    const uint32_t now = millis();
    bool applied = false;
    switch (static_cast<LedOp>(raw)) {
      case OP_PULSE_TRUE:   applied = leds.apply(ledctl::Cmd::TRUE_, now); break;       // verde 2 s
      case OP_PULSE_FALSE:  applied = leds.apply(ledctl::Cmd::FALSE_, now); break;      // rojo 2 s
      case OP_MANUAL_RED:   applied = leds.applyManual(ledctl::Manual::RED); break;     // sin caducidad
      case OP_MANUAL_GREEN: applied = leds.applyManual(ledctl::Manual::GREEN); break;
      case OP_MANUAL_NONE:  applied = leds.applyManual(ledctl::Manual::NONE); break;
    }
    if (!applied) continue;
    ledWrite(leds.greenOn(), leds.redOn());
    const bool pulse = (raw == OP_PULSE_TRUE || raw == OP_PULSE_FALSE);
    Serial.printf("[LED] %s -> GPIO%d(verde)=%s GPIO%d(rojo)=%s | estado fisico: %s%s\n",
                  raw == OP_PULSE_TRUE ? "Pulso 'true'" : raw == OP_PULSE_FALSE ? "Pulso 'false'" :
                  raw == OP_MANUAL_RED ? "Comando manual 'red'" : raw == OP_MANUAL_GREEN ? "Comando manual 'green'" : "Comando manual 'none'",
                  ledctl::GREEN_PIN, leds.greenOn() ? "HIGH" : "LOW", ledctl::RED_PIN, leds.redOn() ? "HIGH" : "LOW",
                  ledctl::physicalName(leds.greenOn(), leds.redOn()),
                  pulse ? " (se apaga en 2000 ms)" : " (sin limite de tiempo)");
  }
  if (leds.update(millis())) {                // se cumplieron los 2 s de un PULSO: ambos apagados
    ledWrite(false, false);
    Serial.println("[LED] 2000 ms cumplidos: ambos LEDs apagados | estado fisico: none");
  }
}

// =====================================================================================
// MQTT por red celular (réplica de la secuencia de Ejemplos/lilygoTelcel, en su propia tarea)
// =====================================================================================
static TinyGsm modem(SerialAT);
static TinyGsmClient gsmClient(modem);
static PubSubClient mqtt(gsmClient);

// Estado visible desde loop() (escrito solo por mqttTask; loop() NUNCA toca modem/mqtt).
enum MqttPhase : uint8_t { PH_INIT = 0, PH_NO_NETWORK, PH_NO_DATA, PH_NO_MQTT, PH_READY };
static volatile uint8_t mqttPhase = PH_INIT;
static volatile uint32_t mqttPublished = 0, mqttPublishFail = 0, mqttGaveUp = 0, mqttBuildErr = 0;
static volatile uint32_t pendDropped = 0, mqttDupSkipped = 0;
// Recepción MQTT (solo mqttTask escribe estos contadores; el callback corre dentro de mqtt.loop()).
static volatile uint32_t mqttRxCount = 0, mqttRxBinary = 0, mqttSubscribeOk = 0, mqttSubscribeFail = 0;
static volatile bool mqttSubscribed = false;
static String imei = "";
static String tipoDeRedActual;

// ---- Cola de pendientes en RAM (anillo con mutex; sin persistencia) ----
// Productor: loop() (UART). Consumidor: mqttTask. Sección crítica = solo copiar un Event.
static tracelink::Event pend[PENDING_QUEUE_LEN];
static size_t pHead = 0, pCount = 0;
static SemaphoreHandle_t pMutex = nullptr;

// Lleno: descarta el MÁS ANTIGUO (registrando su seq y MSG ID) para no bloquear nunca la recepción UART.
static void pendPush(const tracelink::Event &e) {
  uint32_t dropSeq = 0;
  uint16_t dropMsg = 0;
  bool dropped = false;
  xSemaphoreTake(pMutex, portMAX_DELAY);
  if (pCount == PENDING_QUEUE_LEN) {
    dropSeq = pend[pHead].seq;
    dropMsg = pend[pHead].msgId;
    dropped = true;
    pHead = (pHead + 1) % PENDING_QUEUE_LEN;
    pCount--;
    pendDropped = pendDropped + 1;
  }
  pend[(pHead + pCount) % PENDING_QUEUE_LEN] = e;
  pCount++;
  xSemaphoreGive(pMutex);
  if (dropped) {
    Serial.printf("[MQTT] Cola de pendientes llena: descartado el mas antiguo (seq %lu, MSG ID %u) sin publicar\n",
                  (unsigned long)dropSeq, (unsigned)dropMsg);
  }
}

static bool pendPeek(tracelink::Event &e) {
  xSemaphoreTake(pMutex, portMAX_DELAY);
  const bool any = pCount > 0;
  if (any) e = pend[pHead];
  xSemaphoreGive(pMutex);
  return any;
}

// Quita la cabeza SOLO si sigue siendo el mismo evento que se publicó (el productor pudo haberla descartado).
static void pendPopIfHead(const tracelink::Event &e) {
  xSemaphoreTake(pMutex, portMAX_DELAY);
  if (pCount > 0 && pend[pHead].seq == e.seq && pend[pHead].session == e.session) {
    pHead = (pHead + 1) % PENDING_QUEUE_LEN;
    pCount--;
  }
  xSemaphoreGive(pMutex);
}

static size_t pendCount() {
  xSemaphoreTake(pMutex, portMAX_DELAY);
  const size_t c = pCount;
  xSemaphoreGive(pMutex);
  return c;
}

// ---- Copia fiel de identificarTecnologiaRed() del ejemplo ----
static void identificarTecnologiaRed() {
  modem.sendAT("+CPSI?");
  if (modem.waitResponse(2000L, "+CPSI: ") == 1) {
    String r = modem.stream.readStringUntil('\n');
    r.trim();
    modem.waitResponse();

    if (r.startsWith("GSM"))              tipoDeRedActual = "2G (GPRS)";
    else if (r.startsWith("LTE CAT-M1"))  tipoDeRedActual = "4G (LTE-M)";
    else if (r.startsWith("LTE NB-IOT"))  tipoDeRedActual = "4G (NB-IoT)";
    else {
      int c = r.indexOf(',');
      tipoDeRedActual = (c > 0) ? r.substring(0, c) : r;
    }
    Serial.println("[MQTT] Red: " + tipoDeRedActual);
  } else {
    modem.waitResponse();
    Serial.println("[MQTT] No se pudo leer la tecnologia de red.");
  }
}

// ---- Igual que mqttConnect() del ejemplo: Client ID = IMEI, sin usuario/clave; se añade el código de estado al log ----
static bool mqttConnect() {
  Serial.print("[MQTT] Conectando a MQTT...");
  if (!mqtt.connect(imei.c_str())) {
    Serial.printf(" fallo (estado %d)\n", mqtt.state());
    return false;
  }
  Serial.println(" exito!");
  return true;
}

// =====================================================================================
// Alerta SMS por ACCESO NO AUTORIZADO (REGLA SIMULADA: el booleano de response es aleatorio hoy)
// =====================================================================================
// - Solo un "false" VÁLIDO en response genera alerta; "true" e inválidos NO.
// - El callback MQTT solo ENCOLA (smsRequestAlert); el envío lo hace processSms() desde mqttTask, que es el ÚNICO
//   contexto que usa el módem: no hay acceso concurrente. loop() (UART/LED) nunca espera al SMS.
// - Intervalo de protección: SMS_MIN_INTERVAL_MS entre SMS; las alertas intermedias se omiten y se cuentan.
// - El EPC es la HEURÍSTICA "última lectura RFID reciente": la respuesta no trae identificador del tag.
// - Para sendSMS() se usa TinyGSM tal cual (CMGF=1, CSCS="GSM", CMGS, espera OK hasta 60 s): acepta = el módem
//   respondió OK; NO prueba que el teléfono lo recibiera.
static tracelink::Event lastEvt;          // última lectura RFID válida recibida por UART (protegida por pMutex)
static uint32_t lastEvtAtMs = 0;
static bool haveLastEvt = false;

static void lastEvtSet(const tracelink::Event &e) {
  if (pMutex == nullptr) return;
  xSemaphoreTake(pMutex, portMAX_DELAY);
  lastEvt = e;
  lastEvtAtMs = millis();
  haveLastEvt = true;
  xSemaphoreGive(pMutex);
}

static bool lastEvtGet(tracelink::Event &e, uint32_t &ageMs) {
  if (pMutex == nullptr) return false;
  xSemaphoreTake(pMutex, portMAX_DELAY);
  const bool ok = haveLastEvt;
  if (ok) {
    e = lastEvt;
    ageMs = static_cast<uint32_t>(millis() - lastEvtAtMs);
  }
  xSemaphoreGive(pMutex);
  return ok;
}

static QueueHandle_t smsQueue = nullptr;   // alertas pendientes de enviar (4 como máximo; el limitador permite 1 por intervalo)
static smsalert::AlertLimiter smsLimiter;  // solo se usa desde mqttTask (callback + processSms)
// Un solo escritor cada contador (mqttTask).
static volatile uint32_t smsAlertsSeen = 0, smsRequested = 0, smsSuppressed = 0, smsAccepted = 0, smsFailed = 0,
                         smsExpired = 0, smsDropped = 0;
static uint8_t smsAttempt = 0;
static uint32_t smsNextTryMs = 0;

// Se llama desde el callback MQTT cuando llegó un "false" VÁLIDO. No bloquea: solo decide y encola.
static void smsRequestAlert() {
  smsAlertsSeen = smsAlertsSeen + 1;
  const uint32_t now = millis();
  // decide(): con el interruptor apagado devuelve NOT_ACTIVE SIN tocar el limitador ni la cola.
  const smsalert::Decision d = smsalert::decide(SMS_ALERTS_ENABLED, ALERT_PHONE_NUMBER, smsLimiter, now, SMS_MIN_INTERVAL_MS);
  if (d == smsalert::Decision::NOT_ACTIVE) {
    Serial.println("[SMS] Alerta recibida, pero las alertas SMS estan DESACTIVADAS (SMS_ALERTS_ENABLED=false en sms_config.h): no se encola ni se envia");
    return;
  }
  if (d == smsalert::Decision::SUPPRESSED) {
    smsSuppressed = smsSuppressed + 1;
    Serial.printf("[SMS] Alerta OMITIDA por intervalo de proteccion (proximo SMS posible en %lu s; omitidas pendientes de informar: %lu)\n",
                  (unsigned long)(smsLimiter.remainingMs(now, SMS_MIN_INTERVAL_MS) / 1000), (unsigned long)smsLimiter.suppressed());
    return;
  }
  smsalert::Request r{};
  r.requestedMs = now;
  r.suppressed = smsLimiter.takeSuppressed();
  tracelink::Event e;
  uint32_t ageMs = 0;
  if (lastEvtGet(e, ageMs) && ageMs <= SMS_EPC_MAX_AGE_MS) {   // lectura reciente: se asocia (heurística)
    r.epcKnown = true;
    r.epcLen = e.epcLen;
    memcpy(r.epc, e.epc, e.epcLen);
    r.epcAgeMs = ageMs;
    r.simulated = e.simulated;
  }
  if (smsQueue == nullptr || xQueueSend(smsQueue, &r, 0) != pdTRUE) {
    smsDropped = smsDropped + 1;
    Serial.println("[SMS] AVISO: cola de alertas llena; alerta descartada");
    return;
  }
  smsRequested = smsRequested + 1;
  Serial.printf("[SMS] Alerta encolada (EPC %s); se envia sin bloquear UART/MQTT\n", r.epcKnown ? "asociado" : "no disponible");
}

// Envía la alerta pendiente. SOLO desde mqttTask (dueño del módem). Bloquea esa tarea hasta ~60 s como máximo
// (UART, LEDs y la recepción RFID siguen en loop()). Un único reintento tras SMS_RETRY_PAUSE_MS si falla.
static void processSms() {
  if (!SMS_ENABLED || smsQueue == nullptr) return;   // interruptor apagado: nunca se ejecuta un envio
  smsalert::Request r;
  if (xQueuePeek(smsQueue, &r, 0) != pdTRUE) return;
  const uint32_t now = millis();

  if (static_cast<uint32_t>(now - r.requestedMs) > SMS_REQUEST_MAX_AGE_MS) {   // alerta vieja: ya no es útil
    xQueueReceive(smsQueue, &r, 0);
    smsExpired = smsExpired + 1;
    smsAttempt = 0;
    Serial.println("[SMS] Alerta DESCARTADA por antigua (no se pudo enviar a tiempo)");
    return;
  }
  if (smsAttempt > 0 && static_cast<int32_t>(now - smsNextTryMs) < 0) return;   // pausa entre intentos

  // Fecha/hora SOLO si el reloj del módem está sincronizado con la red (AT+CCLK?); si no, se omite.
  char dt[40];
  bool haveDt = false;
  {
    String clk = modem.getGSMDateTime(DATE_FULL);
    haveDt = smsalert::formatClock(clk.c_str(), dt, sizeof(dt));
  }
  char text[200];
  const size_t n = smsalert::buildText(r, haveDt ? dt : nullptr, text, sizeof(text));
  char masked[32];
  smsalert::maskPhone(ALERT_PHONE_NUMBER, masked, sizeof(masked));   // el número es un dato personal: nunca completo en logs

  smsAttempt++;
  Serial.printf("[SMS] Intentando enviar (intento %u) a %s: %u caracteres, fecha/hora del modem: %s\n",
                (unsigned)smsAttempt, masked, (unsigned)n, haveDt ? "disponible" : "no disponible (se omite)");
  Serial.println(text);

  const uint32_t t0 = millis();
  const bool ok = (n > 0) && modem.sendSMS(String(ALERT_PHONE_NUMBER), String(text));
  const uint32_t dur = static_cast<uint32_t>(millis() - t0);

  if (ok) {
    smsAccepted = smsAccepted + 1;
    xQueueReceive(smsQueue, &r, 0);
    smsAttempt = 0;
    Serial.printf("[SMS] ACEPTADO por el modem en %lu ms (el modem respondio OK; NO garantiza que el telefono lo haya recibido)\n", (unsigned long)dur);
  } else {
    smsFailed = smsFailed + 1;
    if (smsAttempt >= 2) {
      xQueueReceive(smsQueue, &r, 0);
      smsAttempt = 0;
      Serial.printf("[SMS] FALLO definitivo tras 2 intentos (%lu ms); alerta descartada\n", (unsigned long)dur);
    } else {
      smsNextTryMs = millis() + SMS_RETRY_PAUSE_MS;
      Serial.printf("[SMS] FALLO (%lu ms); se reintenta en %lu s\n", (unsigned long)dur, (unsigned long)(SMS_RETRY_PAUSE_MS / 1000));
    }
  }
  if (dur > 20000UL) {   // el keepalive de PubSubClient es de 15 s: el broker cierra tras ~22 s sin tráfico
    Serial.printf("[SMS] AVISO: el envio bloqueo el modem %lu ms; MQTT puede haberse desconectado por keepalive y se reconecta solo\n", (unsigned long)dur);
  }
}

// ---- Recepción MQTT: callback de PubSubClient ----
// Se ejecuta DENTRO de mqtt.loop() (en mqttTask), nunca en loop(): no puede retrasar la UART ni el RFID.
// Solo IMPRIME. Un mensaje recibido NO es un evento RFID: no se encola ni se republica. El payload no
// viene terminado en NUL y puede no ser texto: se clasifica antes de mostrarlo (mqtt_rx.h).
// Límite de PubSubClient: un paquete que no cabe en el buffer (MQTT_BUFFER_BYTES) se DESCARTA en
// silencio antes de llegar aquí (≈ 470 B de payload con este tópico).
static void onMqttMessage(char *topic, uint8_t *payload, unsigned int length) {
  mqttRxCount = mqttRxCount + 1;
  const mqttrx::Kind kind = mqttrx::classify(payload, length);

  Serial.println();
  Serial.print("[MQTT RX] Topico: ");
  Serial.println(topic);                         // PubSubClient lo entrega como cadena terminada en NUL
  Serial.printf("[MQTT RX] Longitud: %u bytes\n", length);
  Serial.printf("[MQTT RX] Tipo: %s\n", mqttrx::kindName(kind));

  if (kind == mqttrx::Kind::EMPTY) {
    Serial.println("[MQTT RX] Contenido: (vacio)");
  } else if (kind == mqttrx::Kind::BINARY) {
    mqttRxBinary = mqttRxBinary + 1;
    // No se imprime como texto (podría contener controles/escapes de terminal): volcado hexadecimal.
    const unsigned int shown = length < 64 ? length : 64;
    Serial.print("[MQTT RX] Contenido (hex");
    if (shown < length) Serial.printf(", primeros %u de %u", shown, length);
    Serial.print("): ");
    for (unsigned int i = 0; i < shown; i++) Serial.printf("%02X ", payload[i]);
    Serial.println();
  } else {
    Serial.print("[MQTT RX] Contenido: ");
    Serial.write(payload, length);               // contenido completo (UTF-8 válido, sin NUL ni controles)
    Serial.println();
  }

  // Despacho POR TÓPICO (cada uno con su propia semántica; no se mezclan):
  //   response    : "true"/"false" -> pulso de 2 s (comparación exacta, minúsculas)
  //   led/command : "red"/"green"/"none" -> control manual sin caducidad (exacto, sin distinguir mayúsculas)
  // Cualquier otro payload, o un tópico inesperado, se ignora: no cambia GPIO, ni temporizador, ni estado publicado.
  // Aquí solo se valida y se encola; loop() ejecuta la orden.
  if (strcmp(topic, MQTT_TOPIC_RESPONSE) == 0) {
    const ledctl::Cmd cmd = ledctl::parse(payload, length);
    if (cmd == ledctl::Cmd::INVALID) {
      ledIgnored = ledIgnored + 1;
      Serial.println("[LED] Mensaje ignorado: no es exactamente 'true' ni 'false' (LEDs sin cambios)");
    } else {
      ledPost(cmd == ledctl::Cmd::TRUE_ ? OP_PULSE_TRUE : OP_PULSE_FALSE);
      // REGLA DE NEGOCIO SIMULADA: hoy este booleano proviene de un servicio aleatorio de demostración. Un "false"
      // VÁLIDO se interpreta como RFID NO AUTORIZADO y genera alerta SMS; "true" no. Se sustituirá por una decisión
      // real de autorización. Los mensajes inválidos nunca llegan aquí (cmd == INVALID se ignora arriba).
      if (cmd == ledctl::Cmd::FALSE_) smsRequestAlert();
    }
  } else if (strcmp(topic, MQTT_TOPIC_LED_COMMAND) == 0) {
    const ledctl::Manual m = ledctl::parseManual(payload, length);
    if (m == ledctl::Manual::INVALID) {
      ledIgnored = ledIgnored + 1;
      Serial.println("[LED] Comando ignorado: debe ser exactamente red, green o none (LEDs y estado sin cambios)");
    } else {
      ledPost(m == ledctl::Manual::RED ? OP_MANUAL_RED : m == ledctl::Manual::GREEN ? OP_MANUAL_GREEN : OP_MANUAL_NONE);
    }
  } else {
    Serial.println("[LED] Mensaje en un topico no esperado: ignorado");
  }
}

// Se suscribe a los DOS tópicos de entrada (response y led/command), QoS 0. true = SUBSCRIBE escrito en el
// socket (PubSubClient no expone el SUBACK, así que no confirma que el broker aceptó la suscripción).
// No se suscribe al tópico de estado (evita eco).
static bool subscribeOne(const char *topic) {
  if (mqtt.subscribe(topic)) {
    mqttSubscribeOk = mqttSubscribeOk + 1;
    Serial.printf("[MQTT] Suscrito a %s\n", topic);
    return true;
  }
  mqttSubscribeFail = mqttSubscribeFail + 1;
  Serial.printf("[MQTT] Fallo al suscribirse a %s (se reintenta)\n", topic);
  return false;
}

static bool subscribeInputs() {
  const bool a = subscribeOne(MQTT_TOPIC_RESPONSE);
  const bool b = subscribeOne(MQTT_TOPIC_LED_COMMAND);
  mqttSubscribed = a && b;
  return mqttSubscribed;
}

// ---- Estado FÍSICO de los LEDs -> led/state ("red" | "green" | "none", retenido, QoS 0) ----
// Publica lo aplicado a los GPIO (no la orden recibida) en cada orden válida, en cada apagado por temporizador y
// tras CADA (re)conexión (resincroniza Node-RED). Si falla, reintenta cada 1 s sin bloquear.
// publish() true = escrito en el socket; no hay confirmación del broker (QoS 0).
static bool ledStateResync = true;               // true = publicar el estado actual en cuanto haya conexión
static uint32_t ledStatePublishedVersion = 0;
static volatile uint32_t ledStatePublished = 0, ledStatePublishFail = 0;

static void publishLedState() {
  static uint32_t nextTryMs = 0;
  const uint32_t v = ledStateVersion;            // primero la versión...
  if (!ledStateResync && v == ledStatePublishedVersion) return;
  if (static_cast<int32_t>(millis() - nextTryMs) < 0) return;   // espera tras un fallo
  const uint8_t mask = ledAppliedMask;           // ...y después la máscara
  const char *txt = ledctl::physicalName((mask & 1) != 0, (mask & 2) != 0);
  if (mqtt.publish(MQTT_TOPIC_LED_STATE, txt, true)) {   // retain=true: Node-RED recupera el último estado al suscribirse
    ledStatePublishedVersion = v;
    ledStateResync = false;
    ledStatePublished = ledStatePublished + 1;
    Serial.printf("[LED] Estado publicado: %s (retenido) -> %s\n", txt, MQTT_TOPIC_LED_STATE);
  } else {
    ledStatePublishFail = ledStatePublishFail + 1;
    nextTryMs = millis() + 1000;
    Serial.println("[LED] No se pudo publicar el estado (se reintenta)");
  }
}

// Publica lo pendiente en orden. Un evento solo sale de la cola cuando publish() devolvió true.
// true de publish() = bytes escritos en el socket (QoS 0): NO es confirmación del broker.
static void publishPending() {
  static uint32_t failSeq = 0, failSession = 0;
  static uint8_t failCount = 0;
  tracelink::Event e;
  while (mqtt.connected() && pendPeek(e)) {
    char json[rfidjson::JSON_MAX + 8];
    const size_t n = rfidjson::build(e, json, sizeof(json));
    if (n == 0) {  // no debería ocurrir; no bloquear la cola por un evento inservible
      mqttBuildErr = mqttBuildErr + 1;
      Serial.printf("[MQTT] ERROR: no se pudo construir el JSON de seq %lu (descartado)\n", (unsigned long)e.seq);
      pendPopIfHead(e);
      continue;
    }
    // retained=false (el ejemplo usaba true para un valor "actual"; un flujo de eventos no debe retenerse).
    if (mqtt.publish(MQTT_TOPIC_EVENTS, json, false)) {
      mqttPublished = mqttPublished + 1;
      failCount = 0;
      pendPopIfHead(e);
      Serial.printf("[MQTT] Publicado seq %lu (MSG ID %u) -> %s\n", (unsigned long)e.seq, (unsigned)e.msgId, MQTT_TOPIC_EVENTS);
      Serial.println(json);
    } else {
      mqttPublishFail = mqttPublishFail + 1;
      if (!mqtt.connected()) return;  // se cayó la conexión: el evento se conserva; reconecta el bucle principal
      // Conectado y aun así falla: reintenta; tras PUBLISH_MAX_ATTEMPTS se descarta para no atascar la cola.
      if (failSeq == e.seq && failSession == e.session) failCount++; else { failSeq = e.seq; failSession = e.session; failCount = 1; }
      if (failCount >= PUBLISH_MAX_ATTEMPTS) {
        mqttGaveUp = mqttGaveUp + 1;
        Serial.printf("[MQTT] publish fallo %u veces con la conexion activa: se descarta seq %lu (MSG ID %u)\n",
                      (unsigned)failCount, (unsigned long)e.seq, (unsigned)e.msgId);
        pendPopIfHead(e);
        failCount = 0;
      } else {
        return;
      }
    }
  }
}

// Secuencia de encendido/inicialización del ejemplo (setup()) + bucle de conexión/reconexión (loop()),
// movidos a esta tarea para que NINGUNA espera del módem detenga la recepción UART.
static void mqttTask(void *) {
  // --- Encendido del módem (igual que el ejemplo) ---
  pinMode(MODEM_PWR_PIN, OUTPUT);
  digitalWrite(MODEM_PWR_PIN, HIGH);
  vTaskDelay(pdMS_TO_TICKS(MODEM_POWER_PULSE_MS));
  digitalWrite(MODEM_PWR_PIN, LOW);

  Serial.println("[MQTT] Esperando a que el modem inicie...");
  SerialAT.begin(MODEM_BAUD, SERIAL_8N1, MODEM_UART_RX, MODEM_UART_TX);
  vTaskDelay(pdMS_TO_TICKS(MODEM_BOOT_WAIT_MS));

  modem.restart();
  imei = modem.getIMEI();
  Serial.println("[MQTT] IMEI: " + imei);
  if (imei.length() == 0) Serial.println("[MQTT] AVISO: IMEI vacio (el Client ID sera vacio); revisar el modem");

  modem.setNetworkMode(2);    // Automático
  modem.setPreferredMode(3);  // LTE-M > NB-IoT > GSM

  mqtt.setServer(MQTT_BROKER, MQTT_PORT);
  mqtt.setCallback(onMqttMessage);   // recepción de response y led/command (se procesa dentro de mqtt.loop())
  if (!mqtt.setBufferSize(MQTT_BUFFER_BYTES)) Serial.println("[MQTT] ERROR: setBufferSize fallo; las publicaciones fallaran");
  // La red, los datos y MQTT se conectan/reconectan en el bucle, como en el ejemplo.

  tipoDeRedActual = modem.getOperator();

  uint32_t lastReconnectAttempt = 0;
  for (;;) {
    // 1) Red celular
    if (!modem.isNetworkConnected()) {
      mqttPhase = PH_NO_NETWORK;
      Serial.println("[MQTT] Buscando red Telcel...");
      if (!modem.waitForNetwork(NETWORK_WAIT_MS, true)) continue;
      identificarTecnologiaRed();
    }

    // SMS: solo necesita registro en la red (no APN ni MQTT). Mismo hilo que el módem: sin acceso concurrente.
    processSms();

    // 2) Datos (IP)
    if (!modem.isGprsConnected()) {
      mqttPhase = PH_NO_DATA;
      Serial.print("[MQTT] Conectando al APN...");
      if (!modem.gprsConnect(MQTT_APN, MQTT_GPRS_USER, MQTT_GPRS_PASS)) {
        Serial.println(" fallo");
        vTaskDelay(pdMS_TO_TICKS(GPRS_RETRY_PAUSE_MS));
        continue;
      }
      Serial.print(" IP asignada! : ");
      Serial.println(modem.localIP());
    }

    // 3) MQTT
    if (!mqtt.connected()) {
      mqttPhase = PH_NO_MQTT;
      mqttSubscribed = false;   // la sesión es "clean": al reconectar hay que volver a suscribirse
      ledStateResync = true;    // y publicar de nuevo el estado actual de los LEDs para resincronizar Node-RED
      uint32_t t = millis();
      if (t - lastReconnectAttempt > MQTT_RETRY_MS) {
        lastReconnectAttempt = t;
        if (mqttConnect()) {
          lastReconnectAttempt = 0;
          subscribeInputs();     // en CADA conexión/reconexión, justo después de conectar (ambos tópicos)
        }
      }
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }

    mqttPhase = PH_READY;
    // Si la suscripción falló al conectar, reintenta con la misma cadencia que la reconexión.
    static uint32_t lastSubAttempt = 0;
    if (!mqttSubscribed && millis() - lastSubAttempt > MQTT_RETRY_MS) {
      lastSubAttempt = millis();
      subscribeInputs();
    }
    mqtt.loop();   // procesa keepalive y mensajes entrantes (onMqttMessage); no bloquea loop() (UART)
    publishPending();
    publishLedState();   // estado físico de los LEDs (si cambió o si hay que resincronizar)
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

static const char *phaseName(uint8_t p) {
  switch (p) {
    case PH_INIT:       return "iniciando modem";
    case PH_NO_NETWORK: return "sin red celular";
    case PH_NO_DATA:    return "sin datos (APN)";
    case PH_NO_MQTT:    return "sin MQTT";
    case PH_READY:      return "MQTT conectado";
  }
  return "?";
}

static void handleLine(const char *line, size_t n) {
  tracelink::Event e{};
  const tracelink::Parse p = tracelink::parse(line, n, e);
  if (p != tracelink::Parse::OK) {
    reportError(p, line, n);
    return;  // no se hace ACK de líneas inválidas
  }
  okCount++;

  // Seguimiento de secuencia del enlace (se reinicia si cambia la sesión del coordinador).
  const char *state = "RECIBIDO";
  char stateBuf[64];
  bool resync = false;  // true = primer mensaje o nueva sesión: lastSeq se toma de este mensaje
  bool linkDuplicate = false;  // mismo SEQ repetido: ya se encoló/publicó, no se vuelve a publicar
  if (!haveSeq || e.session != lastSession) {
    resync = true;
    if (haveSeq) Serial.println("\n[ENLACE] Nueva sesion del coordinador (reinicio): se reinicia el seguimiento de secuencia");
    lastSession = e.session;
  } else if (e.seq == lastSeq) {
    dupCount++;
    linkDuplicate = true;
    state = "RECIBIDO (DUPLICADO de enlace: mismo SEQ repetido)";
  } else if (e.seq < lastSeq) {
    outOfOrder++;
    state = "RECIBIDO (FUERA DE ORDEN)";
  } else if (e.seq != lastSeq + 1) {
    const uint32_t lost = e.seq - lastSeq - 1;
    gapEvents++;
    lostTotal += lost;
    snprintf(stateBuf, sizeof(stateBuf), "RECIBIDO (SALTO DE SEQ: faltan %lu mensajes)", (unsigned long)lost);
    state = stateBuf;
  }
  if (resync || e.seq > lastSeq) lastSeq = e.seq;
  haveSeq = true;

  showEvent(e, state);
  lastEvtSet(e);   // para asociar el EPC a una posible alerta SMS (heurística por cercanía en el tiempo)

  // Publicación MQTT: aquí solo se ENCOLA (no bloquea); mqttTask publica cuando hay conexión.
  if (linkDuplicate) {
    mqttDupSkipped = mqttDupSkipped + 1;
    Serial.println("[MQTT] Duplicado de enlace: no se vuelve a publicar");
  } else {
    pendPush(e);
    Serial.printf("[MQTT] Evento encolado para publicar (pendientes: %u | estado: %s)\n",
                  (unsigned)pendCount(), phaseName(mqttPhase));
  }

  // ACK al coordinador = "linea UART recibida y valida". Independiente de MQTT: se envía ya, sin esperar publicación.
  sendAck(e.seq);
}

static void pollLink() {
  while (Serial2.available()) {
    const char c = static_cast<char>(Serial2.read());
    lastByteMs = millis();
    if (c == '\n') {
      if (rxOverflow) {
        reportError(tracelink::Parse::TOO_LONG, rxBuf, rxLen);
      } else if (rxLen > 0) {
        handleLine(rxBuf, rxLen);
      }
      rxLen = 0;
      rxOverflow = false;
    } else if (c == '\r') {
      continue;
    } else if (rxOverflow) {
      continue;  // descartar hasta el fin de línea
    } else if (rxLen < tracelink::LINE_LEN_MAX) {
      rxBuf[rxLen++] = c;
    } else {
      rxOverflow = true;  // línea demasiado larga: se descarta entera y se resincroniza en '\n'
    }
  }

  // Línea a medias (cable desconectado, C6 reiniciado a mitad de línea): descartar y resincronizar.
  if ((rxLen > 0 || rxOverflow) && millis() - lastByteMs > LINE_TIMEOUT_MS) {
    incompleteCount++;
    Serial.printf("\n[ERROR RX] motivo=linea_incompleta(timeout %lu ms) | %u bytes descartados | fragmento=\"", LINE_TIMEOUT_MS, (unsigned)rxLen);
    printSanitized(rxBuf, rxLen);
    Serial.println("\"");
    errCount++;
    rxLen = 0;
    rxOverflow = false;
  }
}

void setup() {
  // LEDs: salidas y APAGADOS desde el primer instante (antes que cualquier otra cosa).
  pinMode(ledctl::GREEN_PIN, OUTPUT);
  pinMode(ledctl::RED_PIN, OUTPUT);
  ledWrite(false, false);
  ledQueue = xQueueCreate(8, sizeof(uint8_t));

  Serial.begin(115200);                       // monitor USB (igual que el ejemplo)
  Serial2.setRxBufferSize(1024);              // antes de begin(): margen para ráfagas
  Serial2.begin(LINK_BAUD, SERIAL_8N1, RX_PIN, TX_PIN);  // UART desde el C6 (igual que el ejemplo)
  delay(500);

  Serial.println();
  Serial.println("====================================");
  Serial.println("       RFID TRACEABILITY");
  Serial.println("====================================");
  Serial.println("LilyGO lista, esperando eventos del coordinador...");
  Serial.printf("[ENLACE] UART2 RX=GPIO%d TX=GPIO%d %d 8N1 | linea max %u | ACK %s\n",
                RX_PIN, TX_PIN, LINK_BAUD, (unsigned)tracelink::LINE_LEN_MAX, SEND_ACK ? "activo" : "desactivado");
  lastByteMs = millis();
  lastStats = millis();

  smsQueue = xQueueCreate(4, sizeof(smsalert::Request));
  if (SMS_ENABLED) {
    char masked[32];
    smsalert::maskPhone(ALERT_PHONE_NUMBER, masked, sizeof(masked));
    Serial.printf("[SMS] Alertas SMS: ACTIVADAS hacia %s (intervalo minimo %lu s) | REGLA SIMULADA (booleano aleatorio)\n",
                  masked, (unsigned long)(SMS_MIN_INTERVAL_MS / 1000));
  } else {
    char masked[32];
    smsalert::maskPhone(ALERT_PHONE_NUMBER, masked, sizeof(masked));   // numero conservado; solo enmascarado en logs
    Serial.printf("[SMS] Alertas SMS: DESACTIVADAS (SMS_ALERTS_ENABLED=false en sms_config.h) | no se encolara ni enviara ningun SMS | destinatario %s\n",
                  ALERT_PHONE_NUMBER[0] != '\0' ? masked : "sin configurar");
  }

  // MQTT en su propia tarea: toda espera del módem/red queda fuera de loop() (UART).
  pMutex = xSemaphoreCreateMutex();
  if (pMutex == nullptr) {
    Serial.println("[MQTT] ERROR: sin memoria para el mutex; MQTT desactivado");
    return;
  }
  Serial.printf("[MQTT] Topico fijo: %s | broker %s:%u | cola pendientes %u\n",
                MQTT_TOPIC_EVENTS, MQTT_BROKER, (unsigned)MQTT_PORT, (unsigned)PENDING_QUEUE_LEN);
  // Core 1 (el mismo donde corría loopTask en el ejemplo). NO usar el core 0: este core tiene activo el watchdog de
  // la tarea idle (CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0=y, 5 s, panic) y TinyGSM espera con delay(0), que no cede
  // a la tarea idle: una espera larga del módem (restart/gprsConnect) reiniciaría la placa.
  xTaskCreatePinnedToCore(mqttTask, "mqtt", 10240, nullptr, 1, nullptr, 1);
}

void loop() {
  ledPoll();   // sin bloqueos: millis() + cola; apaga los LEDs a los 2 s aunque MQTT esté reconectando
  pollLink();

  if (millis() - lastStats >= STATS_EVERY_MS) {
    lastStats = millis();
    Serial.printf("\n[ESTADISTICAS] uptime=%lus | ok=%lu | errores=%lu | incompletas=%lu | saltos=%lu (perdidos=%lu) | duplicados=%lu | fuera_de_orden=%lu\n",
                  millis() / 1000, (unsigned long)okCount, (unsigned long)errCount, (unsigned long)incompleteCount,
                  (unsigned long)gapEvents, (unsigned long)lostTotal, (unsigned long)dupCount, (unsigned long)outOfOrder);
    if (pMutex != nullptr) {
      Serial.printf("[ESTADISTICAS MQTT] estado=%s | publicados=%lu | pendientes=%u | descartados_cola=%lu | fallos_publish=%lu | abandonados=%lu | dup_enlace_no_publicados=%lu\n",
                    phaseName(mqttPhase), (unsigned long)mqttPublished, (unsigned)pendCount(), (unsigned long)pendDropped,
                    (unsigned long)mqttPublishFail, (unsigned long)mqttGaveUp, (unsigned long)mqttDupSkipped);
      Serial.printf("[ESTADISTICAS MQTT RX] suscrito=%s (response + led/command) | recibidos=%lu (binarios=%lu) | suscripciones ok=%lu fallo=%lu\n",
                    mqttSubscribed ? "si" : "no", (unsigned long)mqttRxCount,
                    (unsigned long)mqttRxBinary, (unsigned long)mqttSubscribeOk, (unsigned long)mqttSubscribeFail);
      Serial.printf("[ESTADISTICAS LED] estado fisico=%s | estados publicados=%lu (fallos=%lu) | ordenes ignoradas=%lu | cola llena=%lu\n",
                    ledctl::physicalName((ledAppliedMask & 1) != 0, (ledAppliedMask & 2) != 0), (unsigned long)ledStatePublished,
                    (unsigned long)ledStatePublishFail, (unsigned long)ledIgnored, (unsigned long)ledQueueFull);
      Serial.printf("[ESTADISTICAS SMS] %s | alertas false=%lu | encoladas=%lu | omitidas por intervalo=%lu | ACEPTADOS por el modem=%lu | fallos=%lu | caducadas=%lu | descartadas=%lu\n",
                    SMS_ENABLED ? "activado" : "desactivado", (unsigned long)smsAlertsSeen, (unsigned long)smsRequested,
                    (unsigned long)smsSuppressed, (unsigned long)smsAccepted, (unsigned long)smsFailed,
                    (unsigned long)smsExpired, (unsigned long)smsDropped);
    }
  }
  delay(1);
}
