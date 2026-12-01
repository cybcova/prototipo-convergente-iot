# Diseño: publicación MQTT de eventos RFID desde el LilyGO 7070

Estado: implementado y compilado en `LilyGoReceptor/LilyGoReceptor.ino`; **no probado con la red celular ni el broker** (ver `PRUEBAS_MQTT_RFID.md`). Fuente de la conexión: `Ejemplos/lilygoTelcel` (auditado en `AUDITORIA_LILYGO_TELCEL.md`).

## 1. Flujo
```mermaid
flowchart LR
  E[Emisor C6] -- Zigbee 0xFC10 --> C[Coordinador C6] -- "UART 115200, línea $RFID,…*HH" --> L
  subgraph L[LilyGO T-SIM7070G]
    U["loop(): UART Serial2 (GPIO32/33)<br/>valida, muestra, ENCOLA, ACK"] --> Q[(Cola en RAM<br/>32 eventos)]
    Q --> M["mqttTask (core 1): módem Serial1 (GPIO26/27)<br/>red → APN → MQTT → publish"]
  end
  U -- "ACK $ACK,seq*HH (= línea UART válida)" --> C
  M -- "MQTT 1883, QoS0, retain=false" --> B[(broker.hivemq.com)]
```

## 2. Qué se reutiliza del ejemplo y qué cambia
| Aspecto | Ejemplo | Este proyecto |
|---|---|---|
| Librerías | TinyGSM (SIM7070) + PubSubClient | **Las mismas** (0.12.0 / 2.8 instaladas) |
| Pines del módem | PWR=GPIO4, UART RX=26 TX=27, 115200 | **Idénticos** |
| Secuencia de arranque | pulso PWR 1 s → UART → 6 s → `restart()` → IMEI → `setNetworkMode(2)` → `setPreferredMode(3)` → `getOperator()` | **Idéntica** (dentro de `mqttTask`) |
| APN / broker / puerto / sin TLS / sin credenciales MQTT | ver auditoría | **Idénticos** (`mqtt_config.h`, única copia) |
| Client ID | IMEI | **IMEI** (no depende del tópico) |
| Lógica de conexión | red (`waitForNetwork` 180 s) → APN (pausa 10 s si falla) → MQTT (cada 10 s) | **Idéntica**, con `continue` en lugar de `return` |
| Tópico | `GsmClientTest/<imei>/potenciometro` | **Distinto y fijo**: `iot/prototipo-convergente/rfid/events` |
| Dónde se ejecuta | `loop()` (bloqueante) | **Tarea propia** (`mqttTask`, core 1) para no detener la UART |
| `retain` | `true` | **`false`** (justificado: flujo de eventos) |
| Buffer MQTT | 256 B por defecto | **512 B** (`setBufferSize`; el JSON del evento no cabe en 256) |
| Log | texto sin prefijo | prefijo `[MQTT]` y código de estado de PubSubClient al fallar la conexión |

## 3. Tópico
- **`iot/prototipo-convergente/rfid/events`**, constante `MQTT_TOPIC_EVENTS` en `LilyGoReceptor/mqtt_config.h`.
- Fijo: no aleatorio, no depende del IMEI/Client ID, sin comodines.
- **No reutiliza el del ejemplo** (`GsmClientTest/<imei>/potenciometro`): comprobado con `static_assert` en `tests/mqtt_json_selftest.cpp` (no empieza con `GsmClientTest`, no contiene `potenciometro`, sin `+`/`#`).
- **Advertencia**: el broker es público y sin autenticación (igual que el ejemplo). Cualquiera que conozca o adivine el tópico puede leer o **inyectar** eventos. El tópico es genérico; si se necesita aislamiento real, usar un broker privado con usuario/TLS o un prefijo único (cambio fuera del alcance actual).

## 4. Mensaje (JSON, UTF-8, QoS 0, `retain=false`)
Un mensaje por evento. Solo campos que ya existen en la línea UART; sin timestamps inventados.

```json
{"msgId":570,"seq":41,"epc":"E28068940000501234567AC9","rssiReader":-45,"rssiZigbee":-35,"origin":"REAL","status":"V","senderNwk":"0x1CB3","senderIeee":"1011121314151617","coordinatorIeee":"A0A1A2A3A4A5A6A7","coordinatorSession":"DEADBEEF","coordinatorRxUptime":577671,"coordinatorTxUptime":577690}
```
(Valores ilustrativos. Peor caso medido: 366 B con EPC de 32 B y valores máximos; con tópico y cabecera MQTT son 413 B, dentro de los 512 B configurados.)

| Campo | Origen | Notas |
|---|---|---|
| `msgId` | MSG ID original del emisor | sin modificar; **se reinicia a 1 si el emisor se reinicia** |
| `seq` | secuencia del enlace UART | la asigna el coordinador al encolar; se reinicia con cada arranque del coordinador (ver `coordinatorSession`) |
| `epc` | EPC completo en hex | 1–32 bytes |
| `rssiReader` | RSSI del lector | byte crudo como int8; unidad no verificada |
| `rssiZigbee` | RSSI del enlace Zigbee | medido en el coordinador |
| `origin` | `FLAG_SIMULATED` | `"REAL"` o `"SIMULADO"` |
| `status` | estado de validación del coordinador | `"V"` válido · `"D"` MSG ID repetido en Zigbee · `"G"` válido tras un salto de MSG ID |
| `senderNwk` | dirección NWK del emisor | puede cambiar si se reasocia |
| `senderIeee` | IEEE del emisor | `null` si el coordinador no pudo resolverla; no verificado en hardware |
| `coordinatorIeee` | IEEE del coordinador | `null` si desconocida |
| `coordinatorSession` | sesión aleatoria de arranque del coordinador | hex de 8 dígitos; identifica el "mundo" de `seq` y de los tiempos |
| `coordinatorRxUptime` | `millis()` del coordinador al recibir el mensaje Zigbee | **ms de uptime, no hora real** |
| `coordinatorTxUptime` | `millis()` del coordinador al serializar la línea | **ms de uptime, no hora real** |

Decisiones de contenido: **no se publica el IMEI ni el APN** (el broker es público); se añade `senderNwk` (los demás campos del listado ya estaban) porque es el único identificador de origen cuando la IEEE es `null`. No hay hora absoluta: el único reloj real disponible es el del suscriptor al recibir el mensaje. El JSON se construye con código propio (`rfid_json.h`, sin `String` ni ArduinoJson) y todos los valores son números, hex o enumeraciones fijas, por lo que no necesita escape (comprobado).

## 5. Qué confirma cada cosa (semántica)
| Señal | Qué confirma | Qué NO confirma |
|---|---|---|
| `ACK $ACK,<seq>*HH` (LilyGO → coordinador) | El LilyGO **recibió por UART** una línea **completa y válida** (checksum, campos, rangos). Se envía de inmediato. | Que el evento esté publicado, ni siquiera encolado con éxito para MQTT en todos los casos (la cola descarta el más antiguo si está llena). |
| Mensaje `[MQTT] Evento encolado…` | El evento entró a la cola en RAM. | Publicación. |
| `publish()` = true / `[MQTT] Publicado seq N` | PubSubClient **escribió** el paquete en el socket (QoS 0). | Que el broker lo recibiera o lo entregara (no hay PUBACK en QoS 0). |
| Mensaje visto por un suscriptor | Entrega real al broker y al suscriptor. | — |

Son operaciones independientes: el ACK **no** espera ni refleja MQTT.

## 6. Comportamiento ante fallos
| Situación | Comportamiento |
|---|---|
| Módem iniciando (≈ 6 s + `restart`) | La UART ya funciona (la inicialización va en `mqttTask`); los eventos se encolan. |
| Sin red celular | `mqttTask` espera `waitForNetwork(180 s)` y reintenta; `loop()` sigue recibiendo, mostrando, encolando y haciendo ACK. Estado `sin red celular`. |
| Sin datos (APN) | Pausa de 10 s entre intentos, como el ejemplo. |
| Sin MQTT | Intento cada 10 s (como el ejemplo). Los eventos permanecen en la cola. |
| Cola llena (32 eventos ≈ 4 min a 1 evento/8 s) | Se descarta el **más antiguo**, registrando su `seq` y MSG ID en el monitor; el contador `descartados_cola` sube. Nunca bloquea la UART. |
| `publish()` falla con la conexión caída | El evento **se conserva** y se reintenta tras reconectar. |
| `publish()` falla con la conexión activa | Se reintenta; tras 3 fallos seguidos se descarta ese evento (para no atascar la cola) y se cuenta como `abandonados`. |
| Duplicado de enlace (mismo `seq`) | Se muestra pero **no se vuelve a publicar**. |
| Reinicio del LilyGO | La cola está en RAM: **se pierden los eventos pendientes** (sin persistencia, por requisito). |

## 7. Concurrencia
- `loop()` (core 1): solo UART (`Serial2`), consola y cola. Nunca toca `modem`/`mqtt`.
- `mqttTask` (core 1, prioridad 1): único usuario de `modem`, `Serial1` y `mqtt`. **Se fija al core 1 a propósito**: el core 0 tiene el watchdog de la tarea idle activo (5 s, panic) y TinyGSM espera con `delay(0)`, que no cede a la tarea idle; en el core 1 (donde corría el ejemplo) no hay ese riesgo.
- Cola: anillo de 32 `Event` con **mutex** (secciones críticas = copiar una estructura). El consumidor publica una copia de la cabeza y solo la retira si sigue siendo ese mismo evento (`seq` + `sesión`); así el descarte del productor nunca provoca que se elimine un evento sin publicar.
- Contadores: un solo escritor cada uno; el estado de fase lo escribe solo `mqttTask`.

## 8. Credenciales y seguridad
- APN y broker se copiaron del ejemplo a `LilyGoReceptor/mqtt_config.h` (**única copia en este firmware**). Son valores genéricos del operador y un broker público sin autenticación; no hay secretos propios. **No se imprimen en logs ni se copian a documentos** (el log muestra tópico, broker, puerto y estado).
- Si en el futuro se usan credenciales reales: sacar `mqtt_config.h` del control de versiones y dejar una plantilla.
- Riesgos heredados (ver §3 de `AUDITORIA_LILYGO_TELCEL.md`): sin TLS ni autenticación; el EPC viaja en claro por un broker público.

## 9. Limitaciones
- Sin persistencia; sin QoS > 0; sin confirmación del broker.
- Sin timestamp absoluto; los tiempos son uptime del coordinador.
- Un solo hilo de eventos y un solo emisor soportado en la detección de saltos del coordinador.
- La pulsación de `PWR_PIN` al arrancar es la del ejemplo y podría apagar un módem ya encendido (no verificado).

---

## 10. Recepción MQTT (tópico `iot/prototipo-convergente/response`)

Estado: implementado y compilado; **no probado con el broker real**.

- **Suscripción**: constante `MQTT_TOPIC_RESPONSE` (`mqtt_config.h`), QoS 0, en la **misma conexión** MQTT (mismo módem, broker, puerto y Client ID). Se ejecuta **justo después de cada `mqttConnect()` exitoso**, es decir, en la primera conexión y en cada reconexión (la sesión es *clean*: el broker olvida las suscripciones al caer la conexión). Si `subscribe()` devuelve `false`, se reintenta cada 10 s mientras haya conexión (`[ESTADISTICAS MQTT RX]` muestra `suscrito=si|no`). `subscribe()` true significa "SUBSCRIBE escrito en el socket"; PubSubClient no expone el SUBACK.
- **Callback** (`onMqttMessage`, registrado con `mqtt.setCallback`): lo invoca PubSubClient **dentro de `mqtt.loop()`**, que ya se llamaba continuamente en `mqttTask`; por tanto nunca corre en `loop()` (UART/RFID) y no la retrasa. Imprime: **tópico**, **longitud en bytes**, **tipo** y **contenido**.
- **Qué NO hace**: no encola, no publica y no trata el mensaje como evento RFID. No toca el tópico `iot/prototipo-convergente/rfid/events` (comprobado con `static_assert`: los dos tópicos son distintos y la suscripción no usa comodines, así que el LilyGO no recibe sus propios eventos).
- **Contenido que no es texto JSON** (`mqtt_rx.h`, probado con `static_assert`):

| Tipo detectado | Criterio | Qué se imprime |
|---|---|---|
| VACIO | longitud 0 | `Contenido: (vacio)` |
| TEXTO (parece JSON, sin validar) | UTF-8 válido sin controles (salvo `\t \r \n`) y empieza con `{`/`[` y termina con `}`/`]` | el texto completo |
| TEXTO (no parece JSON) | UTF-8 válido sin controles | el texto completo |
| BINARIO / no es texto UTF-8 | UTF-8 inválido (incompleto, sobrelargo, sustitutos, > U+10FFFF), NUL, ESC u otros controles | **volcado hexadecimal** (máx. 64 bytes, indicando el total); no se escribe crudo para no enviar controles/escapes al terminal |

  "Parece JSON" es solo una heurística de presentación: **no se valida ni se interpreta el JSON**.
- **Límite de tamaño**: PubSubClient **descarta en silencio** los paquetes que no caben en su buffer de 512 B (≈ **470 B de payload** con este tópico); el callback no se invoca y no hay forma de detectarlo desde el firmware.
- **Mensajes retenidos**: si alguien publica con `retain`, el broker los reenvía en **cada suscripción** (cada reconexión); el callback de PubSubClient 2.8 no informa si el mensaje es retenido.
- **Seguridad**: broker público sin autenticación: **cualquiera puede publicar** en `…/response` y el contenido aparecerá en el monitor. No se actúa sobre él (solo se imprime), pero no debe usarse para tomar decisiones sin autenticación.

---

## 11. LEDs controlados por MQTT (GPIO18 verde, GPIO19 rojo)

Estado: implementado y compilado; **no probado con LEDs ni con el broker**.

- **Hardware** (según el usuario): GPIO → ánodo → cátodo → resistencia → GND, GND común; se enciende con HIGH. Verde = **GPIO18**, rojo = **GPIO19**. Los pines no se comprobaron contra el esquema de la T-SIM7070G (el ejemplo de referencia usa GPIO4, 26, 27 y 34; el receptor usa 32 y 33).
- **Orden**: payload de `iot/prototipo-convergente/response`, comparación **exacta por longitud y contenido** (no se asume NUL final): solo `true` o `false` en minúsculas, sin espacios ni saltos de línea. `TRUE`, `True`, `true\n`, ` true`, `1`, JSON o vacío se ignoran.

| Payload | Verde (GPIO18) | Rojo (GPIO19) |
|---|---|---|
| `true` | encendido 2000 ms | apagado |
| `false` | apagado | encendido 2000 ms |
| cualquier otro | sin cambios y **sin reiniciar el temporizador** (se imprime `[LED] Mensaje ignorado…`) | sin cambios |

- Pasados 2000 ms ambos se apagan. Un mensaje válido durante ese tiempo apaga el LED anterior, enciende el correspondiente y **reinicia** los 2 s (también si se repite el mismo valor). Nunca hay ambos encendidos: al cambiar se apaga primero y luego se enciende.
- Al arrancar, `setup()` configura ambos pines como `OUTPUT` y los pone en LOW **antes** que cualquier otra cosa.
- **Sin bloqueos**: sin `delay(2000)`. Reparto: el **callback MQTT** (en `mqttTask`, que puede pasar minutos esperando red) solo valida y deposita la orden en una cola de 8 bytes (espera 0). **`loop()`** (cada ~1 ms) es el único dueño de los GPIO y del temporizador (`millis()`, aritmética sin signo, correcta al desbordar). Así el LED se apaga a tiempo aunque MQTT esté reconectando, y el LED no retrasa ni la UART ni MQTT.
- Precisión: el apagado ocurre en la primera vuelta de `loop()` tras cumplirse 2000 ms (≈ 1–2 ms de jitter típico; `loop()` puede tardar algo más mientras imprime un evento, ≈ 60 ms).
- Salida: `[LED] Valor recibido: true -> LED VERDE (GPIO18) encendido 2000 ms, LED rojo apagado` y `[LED] 2000 ms cumplidos: ambos LEDs apagados`.
- Lógica en `LilyGoReceptor/led_control.h` (pura, probada con `static_assert` en `tests/led_control_selftest.cpp`).
- Seguridad: el broker es público; **cualquiera que publique `true`/`false` en ese tópico encenderá los LEDs**. Aceptable para indicadores; no para controlar nada crítico sin autenticación.

---

## 12. Control manual de LEDs desde Node-RED (`led/command` → `led/state`)

Estado: implementado y compilado; **no probado con LEDs ni con el broker**.

### Tópicos (independientes de los anteriores)
| Tópico | Dirección | Contenido | Notas |
|---|---|---|---|
| `iot/prototipo-convergente/led/command` | entrada (el LilyGO se suscribe) | `red` · `green` · `none`, texto plano | publicar **sin** `retain` (ver riesgos) |
| `iot/prototipo-convergente/led/state` | salida (el LilyGO publica) | exactamente `red` · `green` · `none` | `retain=true`, QoS 0 |
| `iot/prototipo-convergente/response` | entrada (sin cambios) | `true`/`false` → pulso de 2 s | comportamiento anterior intacto |
| `iot/prototipo-convergente/rfid/events` | salida (sin cambios) | JSON de eventos RFID | intacto |

Los cuatro son distintos entre sí (comprobado con `static_assert`), sin comodines, y **el LilyGO no se suscribe a `led/state`** (no hay eco).

### Comandos manuales
| Payload | Acción |
|---|---|
| `red` | GPIO19 HIGH, GPIO18 LOW; **sin límite de tiempo** |
| `green` | GPIO18 HIGH, GPIO19 LOW; sin límite de tiempo |
| `none` | ambos LOW |
| cualquier otro | **ignorado**: no cambia GPIO, ni temporizador, ni publica estado (`[LED] Comando ignorado…`) |

**Comparación**: por longitud y contenido exactos (sin asumir NUL final). Ni espacios, ni salto de línea, ni texto adicional (`red `, ` red`, `red` + `\n`, `redd` se rechazan). **Decisión de interpretación**: el enunciado pedía "comparar exactamente, sin distinguir mayúsculas"; se implementó **sin distinguir mayúsculas** (`RED`, `Red`, `red` valen). Si se prefiere solo minúsculas, basta cambiar `COMMAND_IGNORE_CASE` a `false` en `led_control.h` (una constante). Los pulsos `true`/`false` siguen **estrictamente en minúsculas**, como antes.

Un payload válido de un tópico no sirve en el otro: `red` en `response` o `true` en `led/command` se ignoran.

### Convivencia pulsos / manual (gana la última orden válida)
- Un comando manual **cancela** cualquier temporizador de pulso: un pulso anterior **no puede apagar** un LED activado manualmente (probado con `static_assert`).
- Un pulso (`true`/`false`) posterior a una orden manual la sustituye y, a los 2 s, deja **ambos apagados** (no vuelve al estado manual anterior): es el comportamiento anterior de los pulsos.
- Un pulso durante otro pulso sigue reiniciando los 2 s.
- Nunca hay ambos LEDs encendidos (al cambiar se apaga primero y luego se enciende).

### Estado publicado (`led/state`)
- Representa el estado **físico**: lo escribe `ledWrite()` justo al aplicar los GPIO (no la orden recibida); es el mismo texto para cualquier origen. No es una lectura del pin (`digitalRead`), sino el valor aplicado a la salida.
- Se publica: **(a)** tras cada orden válida aplicada (manual o pulso; también si repite el mismo estado, como acuse); **(b)** cuando un pulso expira y los LEDs se apagan (así el valor retenido no queda obsoleto); **(c)** tras **cada** (re)conexión MQTT, con el estado **actual** (resincroniza Node-RED); **(d)** al arrancar: el primer estado publicado tras conectar es `none` (no se puede publicar antes de tener MQTT).
- **No** se publica si la orden es inválida.
- Si `publish()` falla se reintenta cada 1 s sin bloquear. `publish()` true = escrito en el socket; QoS 0, sin confirmación del broker.
- **Comando recibido ≠ estado confirmado**: son tópicos y flujos separados. El callback solo valida y encola; `loop()` aplica los GPIO y actualiza el estado físico; `mqttTask` publica ese estado.
- Si se aplican varios cambios muy seguidos (< 10 ms) puede publicarse solo el último; el tópico refleja siempre el estado actual.

### Riesgos y limitaciones
- **Comandos retenidos**: si Node-RED publica en `led/command` con `retain=true`, el broker lo reenviará en **cada reconexión** y se reaplicará. Publicar los comandos sin `retain`.
- **Estado obsoleto si se apaga el LilyGO**: sin *Last Will* (no se cambió la conexión del ejemplo), si el dispositivo pierde energía el último estado retenido (p. ej. `red`) permanece aunque los LEDs ya estén apagados, hasta que vuelva a conectar y publique.
- **Broker público sin autenticación**: cualquiera puede publicar comandos o leer/falsificar el estado.

### Cómo probar desde MQTT Explorer
1. **Conexión**: Host `broker.hivemq.com`, Port `1883`, Protocol `mqtt://`, **sin** TLS/encryption, sin usuario ni contraseña. En *Advanced* conviene suscribirse solo a `iot/prototipo-convergente/#` (el `#` global inunda el broker público).
2. Con el LilyGO conectado verás en el árbol `iot/prototipo-convergente/led/state` = `none` (retenido) y la línea `Suscrito a …led/command` en su monitor.
3. En el panel *Publish*: Topic `iot/prototipo-convergente/led/command`, formato **raw** (no JSON), QoS 0, **Retain desmarcado**:
   - Payload `red` → GPIO19 HIGH / GPIO18 LOW; `led/state` pasa a `red`; permanece encendido.
   - Payload `green` → GPIO18 HIGH / GPIO19 LOW; `led/state` = `green`.
   - Payload `none` → ambos LOW; `led/state` = `none`.
4. Pulsos: en `iot/prototipo-convergente/response` publicar `true` (verde 2 s) o `false` (rojo 2 s): `led/state` pasa a `green`/`red` y a los 2 s vuelve a `none`.
5. Un payload inválido (`blue`, `red ` con espacio, vacío) no debe cambiar nada ni publicar estado.

### Cómo suscribir Node-RED al estado
- **Nodo `mqtt in`**: Server nuevo → Host `broker.hivemq.com`, Port `1883`, sin TLS, sin credenciales; Topic `iot/prototipo-convergente/led/state`; QoS `0`; Output **a String**. Conéctalo a un nodo `debug`. Al desplegar, recibirá de inmediato el **último estado retenido**; luego cada cambio. Un nodo `switch` sobre `msg.payload` (`red`/`green`/`none`) permite ramificar.
- **Comandos**: nodo `inject` (payload tipo *string* `red`, `green` o `none`) → nodo `mqtt out` con el mismo Server, Topic `iot/prototipo-convergente/led/command`, QoS `0` y **Retain en `false`**.

---

## 13. Alerta SMS por ACCESO NO AUTORIZADO

Estado: implementado y compilado; **ningún SMS enviado físicamente**. Detalle, limitaciones y prueba real: `PRUEBAS_SMS.md`.

- **Regla (SIMULADA)**: un `false` **válido** en `iot/prototipo-convergente/response` genera una alerta SMS; `true` e inválidos no. Hoy ese booleano viene de un servicio aleatorio de demostración; se sustituirá por una decisión real de autorización.
- **Reutiliza** TinyGSM 0.12.0 (`TinyGsmSim7080` incluye `sendSMS()` y `getGSMDateTime()`), el mismo objeto `modem`, la misma UART y la misma conexión; no hay segundo módem. Sin comandos AT propios.
- **Reparto**: el callback MQTT solo decide y encola (`smsRequestAlert`); `processSms()` envía desde `mqttTask`, el único contexto que usa el módem, en cuanto la red celular está registrada (no necesita APN ni MQTT). `loop()` (UART, RFID, LEDs) nunca espera al SMS. El envío bloquea `mqttTask` hasta ~60 s: ese lapso no se publican eventos ni se procesan mensajes entrantes (quedan en cola) y el keepalive MQTT puede vencer (se reconecta solo).
- **Configuración**: `LilyGoReceptor/sms_config.h` (`ALERT_PHONE_NUMBER`, línea 15, formato E.164; vacío = desactivado; inválido = error de compilación), `SMS_MIN_INTERVAL_MS` (5 min), `SMS_EPC_MAX_AGE_MS` (30 s), `SMS_REQUEST_MAX_AGE_MS` (10 min), `SMS_RETRY_PAUSE_MS` (30 s).
- **Contenido** (ASCII, ≤ 160 caracteres): identificación, `ACCESO NO AUTORIZADO`, EPC de la última lectura RFID si fue hace ≤ 30 s (**heurística**: la respuesta no trae identificador del tag; se indica antigüedad y REAL/SIM), y fecha/hora **solo** si el reloj del módem está sincronizado con la red; nunca se inventan.
- **Protección**: intervalo mínimo entre SMS (las omitidas se cuentan y se informan en el siguiente), un reintento si falla, caducidad de alertas pendientes, número **enmascarado** en los logs.
- **Confirmación**: "aceptado" = el módem respondió `OK`; **no** prueba la entrega al teléfono (sin informe de entrega).
- **Riesgo**: el broker es público; cualquiera que publique `false` en `response` puede disparar el SMS (limitado por el intervalo).
