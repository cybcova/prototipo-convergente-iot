# 🚚 Ruta Segura

> Prototipo IoT para la **trazabilidad RFID** de cajas con ayuda humanitaria y el **envío remoto de eventos y alertas** por red celular.

**Estado en una línea:** el tramo *lector → Zigbee → coordinador → LilyGO* está construido y se validó en hardware con datos **simulados**; MQTT, LEDs y SMS están implementados pero **sin validar físicamente**; Node-RED, detección de movimiento y Edge AI **no existen todavía**. Ver [§G](#g-estado-actual-y-evolución).

---

## A. Presentación

**Problema.** La ayuda humanitaria viaja y se almacena en zonas con poca infraestructura. Es difícil saber qué cajas pasaron por un punto, cuándo, y avisar a distancia si algo no cuadra.

**Propuesta.** Etiquetar cada caja con RFID UHF, leerla en un nodo local, llevar el evento por una red Zigbee hasta un coordinador y subirlo a la nube por red celular con un LilyGO T-SIM7070G.

**Objetivos**
- Registrar lecturas RFID de cajas (trazabilidad).
- Transportar eventos con bajo consumo y sin depender de WiFi (Zigbee local + celular).
- Visualizar eventos remotamente y recibir respuestas/alertas.
- Dejar el diseño listo para sumar sensores y Edge AI.

---

## B. Arquitectura general

```mermaid
flowchart LR
  CAJ["📦 Cajas<br/>con etiqueta RFID UHF"] -. "RF UHF" .-> LEC["Lector UHF<br/>YRM10002"]
  LEC -- "UART 115200" --> EMI["ESP32-C6<br/>EMISOR"]
  EMI -- "Zigbee<br/>cluster custom 0xFC10" --> COO["ESP32-C6<br/>COORDINADOR"]
  COO -- "UART 115200<br/>línea $RFID + ACK" --> LILY["LilyGO<br/>T-SIM7070G"]
  LILY -- "Red celular<br/>LTE-M / NB-IoT" --> BRK[("Broker MQTT<br/>HiveMQ público")]
  BRK -- "MQTT events" --> NR["Node-RED<br/>Dashboard<br/>(no existe aún)"]
  BRK -- "MQTT events" --> SVC["Servicio de respuesta<br/>(DEMO aleatorio)"]
  SVC -- "MQTT response true/false" --> BRK
  BRK -- "MQTT response<br/>led/command" --> LILY
  LILY -.-> LED["LED verde / rojo"]
  LILY -. "SMS (código listo,<br/>nunca enviado)" .-> TEL["📱 Teléfono"]

  classDef pend stroke:#d97706,stroke-dasharray: 4 3;
  class NR,TEL pend;
```

Borde discontinuo naranja = no existe o nunca se ha ejercitado.

| Bloque | Responsabilidad |
|---|---|
| Lector YRM10002 | Lee EPC y RSSI de las etiquetas UHF. |
| C6 Emisor | Parsea el lector, deduplica, encola y envía por Zigbee. |
| C6 Coordinador | Crea la red Zigbee, valida mensajes y los reenvía por UART. |
| LilyGO T-SIM7070G | Frente del sistema: módem celular, publica MQTT, recibe respuestas, controla LEDs, puede enviar SMS. |
| Broker HiveMQ | Punto de encuentro MQTT (público, sin autenticación). |
| Node-RED | Visualización. **No hay flujo ni configuración en el repositorio.** |
| Servicio de respuesta | Demo que contesta `true`/`false` al azar; **simula** una autorización. |

---

## C. Flujo de operación

```mermaid
sequenceDiagram
  autonumber
  participant T as Etiqueta RFID
  participant L as Lector YRM10002
  participant E as C6 Emisor
  participant C as C6 Coordinador
  participant G as LilyGO
  participant B as Broker MQTT
  participant N as Node-RED
  participant S as Servicio respuesta (demo)

  T->>L: Entra al campo UHF
  L->>E: Trama UART (EPC, RSSI)
  E->>C: Zigbee (EPC, RSSI, msgId, REAL/SIMULADO)
  C->>G: UART $RFID,…*HH
  G-->>C: ACK (línea válida recibida)
  G->>B: MQTT rfid/events (JSON)
  B-->>N: Evento (Node-RED aún no implementado)
  B->>S: Evento
  S->>B: response = true o false (aleatorio)
  B->>G: response
  Note over G: true → LED verde 2 s · false → LED rojo 2 s
  opt false y SMS configurado
    G-->>G: Alerta SMS (nunca ejecutada)
  end
```

1. El lector detecta la etiqueta.
2. El emisor la envía por Zigbee.
3. El coordinador la recibe y valida.
4. La pasa al LilyGO por UART.
5. El LilyGO la publica por MQTT.
6. Node-RED la mostraría (pendiente).
7. Llegan respuestas que encienden LEDs y, si se configurara, un SMS.

> El **ACK de UART** solo confirma que el LilyGO recibió una línea válida, **no** que el evento llegó al broker.

---

## D. Componentes principales

| Componente | Función | Tecnología | Estado |
|---|---|---|---|
| Lector YRM10002 | Lectura de etiquetas | UART 115200 8N1 | Código listo; lectura real con **problemas de detección de antena** reportados |
| C6 Emisor | Lector → Zigbee | ESP32-C6, Arduino-ESP32 3.3.8, Zigbee End Device | Validado en hardware (solo datos simulados) |
| C6 Coordinador | Receptor Zigbee → UART | ESP32-C6, Zigbee Coordinator, canal 11 | Validado en hardware (datos simulados) |
| Enlace UART C6→LilyGO | Eventos con checksum y ACK | UART 115200, texto por líneas | Reportado como comprobado; sin log en el repo |
| LilyGO T-SIM7070G | Celular, MQTT, LEDs, SMS | TinyGSM, PubSubClient | Compilado; **sin probar con red/broker** |
| Broker HiveMQ | Mensajería | MQTT 1883, QoS 0, sin TLS | Servicio externo público |
| Servicio de respuesta | Simula autorización | Node.js + `mqtt`, GitHub Actions | **Simulado** (aleatorio) |
| Node-RED Dashboard | Visualización | Node-RED | **No existe** en el repo |
| Sensores de movimiento / Edge AI | Detección de anomalías | — | **No existe** |

---

## E. Comunicación y datos

- **Zigbee:** red propia en canal 11; el emisor envía un comando de cluster personalizado (`0xFC10`, cmd `0x01`) por unicast al coordinador. Lleva versión, id, EPC (1–32 B), RSSI y banderas.
- **UART (C6 → LilyGO):** 115200 8N1, una línea ASCII `$RFID,…*HH` con checksum; el LilyGO responde `$ACK,<seq>*HH`.
- **Celular:** módem SIM7070 con APN de operador (LTE-M/NB-IoT).
- **MQTT:** `broker.hivemq.com:1883`, sin TLS ni autenticación, QoS 0.

| Tópico | Sentido | Uso |
|---|---|---|
| `iot/prototipo-convergente/rfid/events` | LilyGO → broker | Eventos RFID (JSON) |
| `iot/prototipo-convergente/response` | broker → LilyGO | `true` / `false` |
| `iot/prototipo-convergente/led/command` | broker → LilyGO | `red` / `green` / `none` |
| `iot/prototipo-convergente/led/state` | LilyGO → broker | Estado físico del LED (retenido) |

Ejemplo de evento (valores ilustrativos):

```json
{"msgId":570,"seq":41,"epc":"E28068940000501234567AC9","rssiReader":-45,"rssiZigbee":-35,
 "origin":"REAL","status":"V","senderNwk":"0x1CB3","coordinatorSession":"DEADBEEF",
 "coordinatorRxUptime":577671,"coordinatorTxUptime":577690}
```

No incluye hora absoluta (solo uptime del coordinador) ni IMEI. El JSON completo agrega además `senderIeee`, `coordinatorIeee`.

---

## F. Seguridad y alertas

El **LilyGO** es el punto frontal: es el único nodo con salida celular, recibe respuestas remotas, maneja LEDs y puede enviar SMS.

| Capacidad | Realidad |
|---|---|
| **Detección RFID de cajas** | Implementada. Solo identifica etiquetas en el campo del lector; **no detecta movimiento**. |
| **Detección de movimientos extraños** | **No implementada.** No hay acelerómetro, sensor ni regla en el código. |
| **Respuestas true/false** | **Simuladas**: un script aleatorio, no un sistema de autorización ni de anomalías. |
| **LEDs** | `true` → verde, `false` → rojo (2 s), más control manual. Compilado; sin prueba física. |
| **SMS** | El código existe (`sendSMS` de TinyGSM, máximo 1 cada 5 min), pero está **desactivado** (destinatario vacío) y **nunca se ha enviado un SMS**. Se dispararía con cualquier `false`, hoy una regla aleatoria. |

⚠️ **Riesgo conocido:** el broker es público y sin autenticación; cualquiera podría leer eventos o publicar `false` (y disparar LED/SMS). Antes de un uso real: broker privado con TLS y credenciales.

---

## G. Estado actual y evolución

| Categoría | Elementos |
|---|---|
| ✅ **Implementado y probado** | Emisor → Zigbee → Coordinador con EPC **simulado** (2 placas C6, 2026-11-24). Pruebas de lógica y compilación en PC (protocolo, parser, JSON, LEDs, SMS), según los documentos del repo. |
| 🟡 **Implementado, pendiente de validación física o integral** | Lectura real de etiquetas YRM10002; UART con LilyGO (reportado, sin log); conexión celular y publicación MQTT; recepción `response`; LEDs y control manual; SMS; recuperación ante fallos; pruebas de larga duración. |
| ⏳ **Pendiente de desarrollo** | Dashboard Node-RED; sensor y regla de movimiento; autorización real; Edge AI; broker seguro (TLS/credenciales); timestamp de lectura; persistencia de eventos. |

**Siguientes pasos sugeridos (planeados, no existentes)**
1. Probar en hardware la cadena completa con etiquetas reales y red celular.
2. Crear el flujo Node-RED que consuma `rfid/events` y `led/state`.
3. Añadir un sensor de movimiento (p. ej. IMU) y reglas simples de umbral.
4. Evaluar Edge AI sobre esas señales, solo tras tener datos reales.
5. Reemplazar la respuesta aleatoria por una regla real de autorización y asegurar el broker.

---
*Basado en la revisión del repositorio `prototipo-convergente-iot`; ver [AUDITORIA-TECNICA.md](AUDITORIA-TECNICA.md).*
