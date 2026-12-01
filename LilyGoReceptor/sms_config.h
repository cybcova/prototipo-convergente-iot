// =====================================================================================
//  CONFIGURACIÓN DE LA ALERTA SMS  (único archivo que hay que editar para cambiar el destinatario)
// =====================================================================================
// Ver DISENO_MQTT_RFID.md §13 y PRUEBAS_SMS.md.
#pragma once
#include <stddef.h>
#include <stdint.h>

// >>>>>>>>>>>>>>>>>>>>>>>>>>>>  INTERRUPTOR GENERAL DE LAS ALERTAS SMS  <<<<<<<<<<<<<<<<<<<<<<<<<<<<
//   false = NO se encola ni se envía NINGÚN SMS, aunque haya un número configurado (el número se conserva).
//           Los eventos "false" de response siguen procesándose igual (LED, MQTT, etc.).
//   true  = habilita las alertas SMS usando ALERT_PHONE_NUMBER como destinatario. Exige un número VÁLIDO:
//           si está vacío o mal formado, el firmware NO COMPILA (ver static_assert en LilyGoReceptor.ino).
// Valor por defecto: false (seguro: no se envía nada hasta que se active explícitamente).
constexpr bool SMS_ALERTS_ENABLED = false;

// >>>>>>>>>>>>>>>>>>>>>>>>>>>>  CAMBIAR AQUÍ EL NÚMERO DESTINATARIO  <<<<<<<<<<<<<<<<<<<<<<<<<<<<
// Formato E.164: signo "+", código de país y número, SOLO dígitos, sin espacios, guiones ni paréntesis.
//   México (móvil):  "+52" + 10 dígitos           -> ejemplo FICTICIO:  "+525500000000"
//   EE. UU.:         "+1"  + 10 dígitos           -> ejemplo FICTICIO:  "+15550000000"
// Solo se valida cuando SMS_ALERTS_ENABLED es true; con false se conserva sin comprobarse.
// No subas un número real al repositorio.
constexpr char ALERT_PHONE_NUMBER[] = "";
// >>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>

// Intervalo de protección: mínimo entre dos SMS (cada SMS puede costar y el booleano actual es aleatorio).
// Las alertas que lleguen antes se omiten (se registran en Serial y se cuentan en el siguiente SMS).
constexpr unsigned long SMS_MIN_INTERVAL_MS = 300000UL;      // 5 minutos

// Solo se incluye el EPC si la última lectura RFID llegó hace menos de esto: la respuesta MQTT solo trae
// true/false (sin identificador del tag), así que la asociación es una HEURÍSTICA por cercanía en el tiempo.
constexpr unsigned long SMS_EPC_MAX_AGE_MS = 30000UL;        // 30 s

// Una alerta que no pudo enviarse (p. ej. sin red) se descarta pasado este tiempo: una alerta vieja confunde.
constexpr unsigned long SMS_REQUEST_MAX_AGE_MS = 600000UL;   // 10 minutos
// Si el envío falla, un único reintento tras esta pausa (sin bloquear).
constexpr unsigned long SMS_RETRY_PAUSE_MS = 30000UL;
