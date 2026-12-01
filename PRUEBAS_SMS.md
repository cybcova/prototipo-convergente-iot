# Alerta SMS por ACCESO NO AUTORIZADO — pruebas y puesta en marcha

Fecha: 2026-11-25. Diseño: `DISENO_MQTT_RFID.md` §13. Firmware: `LilyGoReceptor/LilyGoReceptor.ino`.
**Ningún SMS se ha enviado físicamente.** Todo lo marcado "PASA" es compilación o prueba de lógica local.

> **REGLA SIMULADA.** Hoy el booleano de `iot/prototipo-convergente/response` proviene de un **servicio aleatorio de demostración**. Interpretar `false` como "RFID NO AUTORIZADO" es una regla de negocio **simulada**; se sustituirá por una decisión real de autorización. La alerta SMS, por tanto, hoy **no indica un acceso realmente no autorizado**.

## 1. Compatibilidad verificada (TinyGSM 0.12.0 + SIM7070)
- `#define TINY_GSM_MODEM_SIM7070` (igual que el ejemplo) selecciona la clase `TinyGsmSim7080`, que **incluye `TinyGsmSMS`** (`TINY_GSM_MODEM_HAS_SMS`) y `TinyGsmTime`. No hace falta ningún comando AT propio.
- `modem.sendSMS(numero, texto)` ejecuta: `AT+CMGF=1` (modo texto), `AT+CSCS="GSM"` (alfabeto GSM 7 bits), `AT+CMGS="<numero>"`, espera el prompt `>` (1 s), escribe el texto + Ctrl-Z y espera `OK` hasta **60 s**. Devuelve `true` si el módem respondió `OK`.
- `modem.getGSMDateTime(DATE_FULL)` ejecuta `AT+CCLK?` (reloj del módem).
- Se **reutiliza el mismo objeto `modem`**, la misma UART (Serial1, GPIO26/27) y la misma conexión; no se crea otro módem ni otra conexión. El envío ocurre en `mqttTask`, el único contexto que usa el módem (sin acceso concurrente).
- **No verificado (necesita hardware/SIM):** que Telcel permita SMS en LTE-M/NB-IoT con esta SIM, que el centro de mensajes (SMSC) esté configurado y que la SIM tenga saldo/plan de SMS.

## 2. Cómo configurar el número destinatario
- **Archivo:** `LilyGoReceptor/sms_config.h`, **línea 15**, constante **`ALERT_PHONE_NUMBER`** (bloque marcado con `>>> CAMBIAR AQUÍ EL NÚMERO DESTINATARIO <<<`). No hay que tocar la lógica del SMS.
- **Formato (E.164):** `"+"` + código de país + número, **solo dígitos**, sin espacios, guiones ni paréntesis, entre 8 y 15 dígitos.
  - México (móvil): `"+52"` + 10 dígitos. **Ejemplo ficticio:** `"+525500000000"`.
  - EE. UU.: `"+1"` + 10 dígitos. **Ejemplo ficticio:** `"+15550000000"`.
- **Valor inicial:** `""` (vacío) = **SMS desactivado** (no se inventó ningún número). Con vacío, un `false` solo se registra en Serial.
- Un formato inválido (p. ej. `"+52 55 0000 0000"`) produce un **error de compilación** con el mensaje `ALERT_PHONE_NUMBER invalido…` (probado).
- Después de editarlo hay que **recompilar y cargar** el firmware.
- El número es un dato personal: en los logs aparece **enmascarado** (`+52********78`); el texto del SMS no lo incluye. Evita subir al repositorio un número real (considera mantener `sms_config.h` fuera del control de versiones una vez configurado).

## 3. Comportamiento
| Situación | Resultado |
|---|---|
| `false` válido en `response` | Genera alerta SMS (si hay número y no está dentro del intervalo) |
| `true` | No genera SMS |
| Mensaje inválido (`FALSE`, `0`, vacío, JSON, binario…) | No genera SMS; los LEDs tampoco cambian (comportamiento previo) |
| SMS desactivado (número vacío) | Se registra en Serial; no se envía nada |
| Segunda alerta dentro de 5 min (`SMS_MIN_INTERVAL_MS`) | **Omitida** y contada; el siguiente SMS añade `(+N omitidas)` |
| Envío falla | **Un** reintento a los 30 s; si vuelve a fallar se descarta (registrado) |
| Sin red celular al generarse la alerta | Se mantiene en una cola de 4 y se envía al registrarse la red; **se descarta a los 10 min** |
| Primera alerta tras arrancar | Se envía de inmediato (el limitador no es persistente: un reinicio lo reinicia) |

**Texto** (ASCII, ≤ 160 caracteres = un solo SMS; alfabeto GSM sin acentos):
```
ALERTA RFID - ACCESO NO AUTORIZADO. EPC: E28068940000501234567AC9 (ult. lectura hace 12 s, REAL). 2026-11-25 14:03:07 UTC-06:00.
```
- **Identificación**: `ALERTA RFID`. **Estado**: `ACCESO NO AUTORIZADO`.
- **EPC**: la respuesta MQTT solo trae `true/false` (sin identificador del tag), así que el EPC es una **heurística**: la última lectura RFID válida recibida por UART **si llegó hace ≤ 30 s** (`SMS_EPC_MAX_AGE_MS`); se muestra su antigüedad y si fue `REAL` o `SIM`. Si no hay lectura reciente: `EPC: no disponible`. **Puede no corresponder al tag que originó el `false`.**
- **Fecha y hora**: solo si el reloj del módem (`AT+CCLK?`) devuelve una fecha **sincronizada con la red** (año 2024–2069); los módems sin sincronizar devuelven fechas como 1980/1970 y entonces **se omite** (no se inventa). Es hora local de la red con su desfase UTC.
- Si el texto excediera 160 caracteres se recorta primero lo opcional (omitidas → fecha → antigüedad); el encabezado y el EPC completo siempre se conservan.

## 4. Limitaciones de confirmación (importante)
1. **"ACEPTADO por el módem" = el módem respondió `OK` a `AT+CMGS`.** No hay informe de entrega (no se configuró `AT+CNMI`/status report): **no garantiza** que el SMS llegara al teléfono ni que la red lo entregara.
2. El envío puede tardar segundos o hasta 60 s y **bloquea `mqttTask`** durante ese tiempo: en ese lapso no se publican eventos RFID/estado LED ni se procesan mensajes MQTT entrantes (los eventos quedan en la cola de 32 y se publican después). **UART, LEDs y la recepción RFID (`loop()`) no se detienen.**
3. El keepalive MQTT es de 15 s; si el SMS bloquea más de ~22 s el broker cierra la conexión y **se reconecta solo** (mismo mecanismo de siempre); el firmware avisa en Serial si el envío superó 20 s. Si esto ocurriera con frecuencia, subir el keepalive (`mqtt.setKeepAlive`) sería una mejora (no se hizo para no alterar la configuración MQTT).
4. `CSCS="GSM"`: solo texto ASCII/GSM 7 bits; sin acentos ni emojis.
5. Espera del prompt `>` de solo 1 s (valor fijo de TinyGSM): un módem lento podría fallar el primer intento (hay reintento).
6. Las alertas no se persisten: un reinicio del LilyGO pierde las pendientes.

## 5. Riesgos
- **Abuso por el broker público**: `broker.hivemq.com` no tiene autenticación; **cualquiera que publique `false` en `iot/prototipo-convergente/response` dispara una alerta SMS** (limitada a una cada 5 min, pero con coste y ruido). Mitigaciones fuera del alcance actual: broker privado con credenciales/TLS, o tópico secreto.
- **Coste** de SMS con la SIM; el intervalo mínimo lo acota, no lo elimina.
- **Falsas alertas**: la regla es aleatoria hoy.

## 6. Pruebas locales ejecutadas (`bash tests/run_checks.sh`)
| Categoría | Prueba | Resultado |
|---|---|---|
| Compilación | `LilyGoReceptor` con SMS **desactivado** (valor por defecto): 319 160 B, 25 876 B RAM estática, 0 advertencias | PASA |
| Compilación | Copia temporal con número ficticio **válido** (`+525500000000`): 319 940 B, 0 advertencias (ruta SMS activada compila con TinyGSM/`sendSMS`/`getGSMDateTime`) | PASA |
| Compilación | Copia temporal con número **inválido** (`+52 55 0000 0000`): falla con `static assertion failed: ALERT_PHONE_NUMBER invalido…` | PASA (falla como se espera) |
| Lógica | E.164: válidos (MX/US ficticios, 8 y 15 dígitos) e inválidos (7/16 dígitos, sin `+`, espacios, guion, paréntesis, empieza en 0, letras, `00`, vacío, nulo) | PASA (`static_assert`) |
| Lógica | Enmascarado de logs (`+52********78`); no deja dígitos intermedios; buffer pequeño sin desbordar | PASA |
| Lógica | Texto: con EPC+antigüedad+fecha; sin fecha (no se inventa); sin EPC; con omitidas; **siempre ≤ 160 caracteres y solo ASCII imprimible** para EPC de 1/12/24/32 B y valores máximos; EPC de 32 B completo preservado; buffer insuficiente rechazado | PASA |
| Lógica | Reloj del módem: válido con zona (-6 h, +5:30, UTC) y sin zona; rechaza 1980/1970/2023, mes 13, día 32, hora 24, minuto/segundo 60, separadores/signo/coma incorrectos, vacío, basura, zona fuera de rango, buffer pequeño | PASA |
| Lógica | Limitador: la primera pasa; suprime dentro del intervalo; permite al cumplirse; cuenta y reinicia las omitidas; correcto al desbordar `millis()` | PASA |
| Configuración | `ALERT_PHONE_NUMBER` vacío por defecto (no hay número inventado); intervalo ≥ 1 min | PASA |
| Pruebas pueden fallar | Mutación temporal (`>=` → `>` en el limitador y mínimo de dígitos 8 → 7), fuera del repo | Falla como se espera |
| Revisión de código | `true` e inválidos no llegan a `smsRequestAlert()`; el callback solo decide y encola; `processSms()` solo en `mqttTask`; sin `delay()` nuevo; el número nunca se imprime completo | PASA |
| Archivos intocados | `Ejemplos`, `EmisorC6`, `CoordinadorC6`; tópicos, credenciales y APN sin cambios | PASA (`git status`) |

## 7. Prueba real (pendiente) — procedimiento
**Preparación**
1. Usa **tu propio teléfono** y una SIM con SMS habilitado y saldo/plan. Comprueba con un teléfono que esa SIM puede enviar SMS.
2. Edita `LilyGoReceptor/sms_config.h` línea 15: `ALERT_PHONE_NUMBER = "+52XXXXXXXXXX"` (tu número en E.164). Recompila y carga.
3. En el monitor Serial debe verse `[SMS] Alertas SMS: ACTIVADAS hacia +52********XX (intervalo minimo 300 s)`.
4. Espera a que el LilyGO muestre `[MQTT] Conectando a MQTT... exito!` y `Suscrito a …/response`.

**Pruebas** (MQTT Explorer → Publish, tópico `iot/prototipo-convergente/response`, formato raw, **Retain desmarcado**)
5. Publica `false` → esperado en Serial: `[SMS] Alerta encolada…` → `[SMS] Intentando enviar (intento 1) a +52********XX…` con el texto → `[SMS] ACEPTADO por el modem en N ms`. Anota **N** y confirma que **el teléfono recibe** el SMS (y cuánto tarda).
6. Publica `true` y luego `FALSE`, `0`, un texto vacío: **no** debe haber SMS ni cambios.
7. Publica `false` otra vez antes de 5 min: `[SMS] Alerta OMITIDA por intervalo…`. Pasados 5 min, otro `false` envía un SMS que incluye `(+N omitidas)` si hubo omitidas.
8. **EPC**: con el emisor enviando eventos (modo simulado cada 8 s o etiqueta real), publica `false` dentro de los 30 s siguientes a una lectura: el SMS debe traer el EPC y la antigüedad. Publícalo sin lecturas recientes: debe decir `EPC: no disponible`.
9. **Fecha/hora**: comprueba si el SMS la incluye. Si Serial dice `fecha/hora del modem: no disponible (se omite)`, el módem no tiene hora de red (es normal en algunas redes LTE-M/NB-IoT).
10. **No bloqueo**: durante el envío, `[EVENTO RFID]`, ACK y los LEDs deben seguir respondiendo; observa si MQTT se desconecta y reconecta tras un envío largo (>20 s).
11. **Fallo**: sin cobertura o sin saldo, debe verse `FALLO` y un solo reintento a los 30 s.
12. **Desactivado**: con `ALERT_PHONE_NUMBER = ""`, un `false` solo debe registrar `SMS DESACTIVADO`.
13. Registra los resultados abajo.

## 8. Resultados en hardware
_Pendiente de ejecutar._
