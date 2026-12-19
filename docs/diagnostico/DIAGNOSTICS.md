# GATT Diagnostics

The Diagnostics characteristic is in the existing Joya Configuration service
`a407e00a-00c1-464d-9173-2cb8be585200`.

| Characteristic | UUID | Properties | Permissions |
| --- | --- | --- | --- |
| Diagnostics | `a407e00a-00c1-464d-9173-2cb8be585202` | READ, NOTIFY | READ requires the current app-authenticated connection; CCC uses the existing read/write permissions. No characteristic WRITE. |

## Diagnostic notifications and READ value

READ returns two bytes: `A0 MM`. The same two bytes are notified once startup
has finished and both app authentication and Diagnostics notifications are
enabled. `MM` is a success mask; a clear bit means that initialization did
not return success. A fully successful normal boot returns `A0 1F`. Immediately
after `A0 MM` is queued successfully, Joya sends a separate nine-byte
notification `A2 uu uu uu uu bb bb bb bb` on the same Diagnostics TX
characteristic (`...5202`): bytes 1–4 are the current uptime in milliseconds
(`uint32_t`, little endian), captured while preparing that notification; bytes
5–8 are the RAM history `boot_id` (`uint32_t`, little endian). `0xA2` was unused
in this characteristic's message format. The application can associate that
uptime with the phone's absolute time. This notification requires the same
authenticated, subscribed connection as `A0 MM`; it needs neither `0x74` nor
an application request. A transient send failure is recorded as `GATT_ERROR`
and retried up to three times at 150 ms intervals. No timestamp notification
is sent if `A0 MM` cannot be queued. With history disabled at build time,
`boot_id` is 0 (reserved); a normal initialized history uses a nonzero ID.
Un reset manual del historial también cambia `boot_id` y emite un nuevo `A2`
con el uptime actual, sin reiniciar físicamente Joya ni poner el uptime en cero.

| Mask bit | Component | Success criterion |
| ---: | --- | --- |
| 0 (`0x01`) | BLE | `ble_driver_init() == 0`, including its OTA preparation and iBeacon setup |
| 1 (`0x02`) | Button | `button_init() == 0` |
| 2 (`0x04`) | Flash/Settings | `storage_init() == 0` |
| 3 (`0x08`) | Haptic | `haptics_init() == 0` |
| 4 (`0x10`) | Battery | `battery_init()` and `battery_monitor_start()` both return zero |

The original four-bit proposal omitted battery initialization. The second
byte allows it to be represented without conflating it with the four other
components. OTA initialization is included in BLE because its error propagates
through `ble_driver_init()`. A Test image can reboot on a button or BLE
initialization failure before a diagnostic connection is possible.

Runtime errors are one byte. They are emitted only if an app-authenticated
connection currently has Diagnostics notifications enabled. One pending error
may be overwritten by a newer one; failed notifications are dropped. Nothing
is stored for a future connection.

| Byte | Detection point |
| --- | --- |
| `E1` | `settings_save_one()` failed for app ID, emergency phase, pending routine event or name |
| `E2` | `settings_load()` failed; currently boot-only, so normally not transmitted |
| `E3` | `k_msgq_put()` failed for the FSM event queue |
| `E4` | BLE advertising, iBeacon HCI operation or command notification returned an error |
| `E5` | DRV2605 register I²C read/write returned an error |

On-demand haptic actuator diagnostics emit a three-byte notification `A1 RR SS`
when the authenticated client has `Diagnostics` notifications enabled and writes
`0x72` (`COMMAND_HAPTIC_DIAGNOSTIC`) to `Commands RX` (`...5002`). Joya runs the
DRV2605 built-in diagnostic mode (`0x06`, timeout `2500 ms`) and notifies the
result once for that diagnostic session (`SS` is the raw DRV2605 `STATUS`
register `0x00`, or `0xFF` when unavailable):

| `RR` (`haptics_diag_result_t`) | Meaning |
| ---: | --- |
| `0x00` | `HAPTICS_DIAG_OK` — actuator passed diagnostic |
| `0x01` | `HAPTICS_DIAG_ACTUATOR` — `DIAG_RESULT` (`bit 3`) or `OC_DETECT` (`bit 0`) set |
| `0x02` | `HAPTICS_DIAG_I2C` — DRV2605 not ready or I²C transaction failed |
| `0x03` | `HAPTICS_DIAG_TIMEOUT` — `GO` bit did not clear within `2500 ms` |
| `0x04` | `HAPTICS_DIAG_BUSY` — diagnostic already running |
| `0x05` | `HAPTICS_DIAG_OVER_TEMP` — `OVER_TEMP` (`bit 1`) set |

## nRF Connect checks

1. Connect, discover the existing Configuration service, and verify that Name
   retains READ/WRITE and Diagnostics has READ/NOTIFY with no WRITE.
2. Before app authentication, READ Diagnostics: expect ATT authorization error.
3. Enable Diagnostics notifications, then enable command notifications and send
   the valid APP_ID. Expect `A0 MM`, followed by `A2` with uptime and `boot_id`,
   after authentication.
4. READ Diagnostics again. Expect the same two bytes (normally `A0 1F`).
5. Disconnect and reconnect. No prior `Ex` message should be replayed; after
   authentication and enabling Diagnostics notifications, expect current `A0 MM`
   followed by a new `A2` reference.
6. With an authenticated subscribed connection, induce a recoverable I²C or
   Settings save failure in a controlled test and expect the corresponding
   `Ex` notification. Normal behavior must continue if that notification fails.

Existing command, authentication, Name and battery UUIDs and characteristic
properties are unchanged. Adding Diagnostics can change numeric GATT handles;
clients should rediscover the service.

## Historial RAM de eventos (etapa 1)

Este historial es independiente de la característica GATT anterior. Está habilitado con
`CONFIG_JOYA_DIAG_HISTORY=y` y tiene `CONFIG_JOYA_DIAG_CAPACITY=256` por defecto.
El anillo no se persiste y no hay RTC; el informe acotado de reinicio se describe
más abajo. La descarga BLE se describe en la etapa 2. La estructura `diag_record_t`
de `include/diag_history.h` ocupa exactamente 20 bytes, verificados en compilación.
Los enteros son nativos de la CPU (little endian en nRF52). La descarga BLE serializa explícitamente los campos en little endian. `uptime_ms` es módulo 2^32.

`seq` empieza en 1 por arranque o reset manual. `diag_boot_id()` entrega un identificador aleatorio
de 32 bits generado al iniciar y regenerado por el reset manual (no se almacena en cada registro). Sin almacenamiento
persistente no es posible garantizar matemáticamente que no se repita tras muchos
arranques. `diag_get_range()` devuelve `[first, next)` y el total de sobrescrituras;
si el cliente pide una secuencia menor que `first`, ha perdido registros. `diag_read()`
copia un registro y retorna `-ERANGE` si fue sobrescrito, `-ENOENT` si todavía no
existe. `diag_read_many()` copia hasta la capacidad indicada y devuelve la próxima
secuencia; el llamador compara `from` con `first` para detectar huecos. La lectura
por lotes toma el spinlock durante toda la copia, para que el reset no mezcle
registros anteriores y posteriores. `diag_discard_through()` avanza el límite inferior sin
alterar `seq` ni el total de sobrescrituras.

`battery_mv=0xffff` significa que aún no hubo medida válida. `fsm_state=0xff`
significa que la FSM no publicó estado. En `context`, bit 0 = rutina pendiente,
bit 1 = emergencia activa, bit 2 = autenticación, bit 3 = suspensión; bits 5:4
codifican batería (0 desconocida, 1 normal, 2 nivel 1, 3 nivel 2). Bits 7:6
reservados. Los valores de `fsm_state` son los de `app_state_t`. Los códigos de
error `int` se guardan en `arg32` con conversión a `uint32_t` (complemento a dos).
No se guardan APP_ID, nombres, direcciones BLE ni credenciales.

### Catálogo estable de eventos

`arg16` y `arg32` tienen los siguientes significados. Los valores no usados son 0.
En `COMMAND_RX`, el resultado 0 es aceptado, 1 offset inválido, 2 longitud cero,
3 longitud distinta de 1, 4 comando desconocido y 5 rechazo por falta de
sesión autenticada. Los comandos usan los bytes definidos en `app_comm.h`.

| ID | Evento | arg16 | arg32 | Condición y origen |
| ---: | --- | --- | --- | --- |
| 1 | BOOT | 0 | `APPVERSION` generado por Zephyr desde `VERSION`: `major<<24 \| minor<<16 \| patch<<8 \| tweak` (actualmente 2.4.0+0) | Inicio de `main()`; `src/diag_history.c:diag_history_init` |
| 2 | RESET_CAUSE | 0 | Valor bruto de `NRF_POWER->RESETREAS` (solo lectura) | Inicio de `main()`, lectura de RESETREAS; `src/diag_history.c:diag_history_init` |
| 3 | INIT_FAIL | Bit `DIAG_INIT_*` del subsistema | Retorno de inicialización | Retorno no cero al iniciar subsistema; `src/main.c:main` |
| 4 | WDT_STALL | 1 FSM ocupada, 2 cola sin avance, 3 error `wdt_feed` | Uptime de detección | Sin progreso de FSM/cola o error de alimentación; `src/wdt_guard.c:guard_work_handler` |
| 5 | REBOOT | 1 fallo de imagen de prueba/inicio BLE, 2 timeout de confirmación, 3 reset de fábrica | Retorno asociado, si existe | Reinicio controlado por fallo/timeout/reset; `src/main.c:main`, `src/test_image_guard.c:confirmation_deadline_handler`, `src/app_state.c:factory_reset_and_reboot` |
| 16 | BLE_CONNECTED | Error de conexión HCI (0 éxito) | 0 | Callback de conexión, éxito o error; `src/ble_driver.c:on_connected` |
| 17 | BLE_DISCONNECTED | Motivo HCI | 0 | Callback de desconexión; `src/ble_driver.c:on_disconnected` |
| 18 | BLE_DISCONNECT_REQUEST | 1 llamada efectiva a `ble_disconnect`, 2 conexión duplicada, 3 reset de fábrica, 4 suspensión, 5 batería crítica | Retorno para 1 y 2; 0 para motivo interno. La entrada a setup no pide desconexión: se identifica mediante `FSM_TRANSITION` a `STATE_SETUP_MODE`. | Solicitud interna o rechazo de segunda conexión; `src/ble_driver.c:on_connected,ble_disconnect`, `src/app_state.c:factory_reset_and_reboot,enter_unpaired_idle` |
| 19 | BLE_PARAMS | Intervalo en unidades de 1,25 ms | Latencia en 16 bits altos, timeout en 16 bajos (10 ms) | Conexión o actualización de parámetros; `src/ble_driver.c:on_connected,on_le_param_updated` |
| 20 | AUTH | 1 aceptada, 2 APP_ID rechazado | 0 | Autenticación aceptada o APP_ID rechazado; `src/ble_driver.c:ble_mark_authenticated_conn`, `src/app_state.c:process_event` |
| 21 | ADV | 1 inicio, 2 detención, 3 cambio de nombre | Retorno (0 éxito) | Inicio/fin de advertising o error de nombre; `src/ble_driver.c:ble_start_setup_advertising,ble_stop_advertising` |
| 22 | IBEACON | 0 stop; 1 off, 2 normal, 3 conexión solicitada | Retorno (0 éxito) | Cambio/fin de iBeacon o error HCI; `src/ble_driver.c:ibeacon_stop,ble_set_ibeacon_mode,ibeacon_stop_on_connection` |
| 23 | GATT_ERROR | 0 comando, 1 batería nivel, 2 batería medida, 3 diagnóstico GATT (`A0 MM`, `A2`, `A1` o error `Ex`) | Retorno | Error en notificación; `src/ble_driver.c:ble_send_event_for_conn,ble_send_battery_value,ble_diagnostics_notify_for_session`. Para `A2`, hasta tres reintentos transitorios en `src/diagnostics.c:send_timestamp` |
| 32 | FSM_TRANSITION | Estado anterior en byte alto, nuevo en bajo | `event_type_t` disparador | Cambio de estado al procesar evento; `src/app_state.c:fsm_thread_loop` |
| 33 | BUTTON | `event_type_t` interpretado | 0 | Pulsación interpretada por FSM; `src/app_state.c:process_event` |
| 44 | BUTTON_PRESS | 0 | 0 | Flanco de pulsación validado por debounce; `uptime_ms` corresponde a la ISR del último flanco de esa transición. |
| 45 | BUTTON_RELEASE | 0 | Duración en ms entre flancos validados | Flanco de liberación validado por debounce; se registra cada click individual. |
| 34 | COMMAND_RX | Byte de comando; para rechazo en FSM, `event_type_t` | Resultado descrito arriba | Comando recibido, inválido o rechazado; `src/app_comm.c:on_rx_write_handler,on_rx_auth_write_handler`, `src/app_state.c:process_event` |
| 35 | COMMAND_TX | Byte de comando | Retorno de notificación, 0 éxito | Comando enviado fuera de flujo agrupado; `src/ble_driver.c:ble_send_event_for_conn,ble_send_payload_authenticated`, `src/app_state.c:process_event` |
| 36 | ROUTINE | 1 activación, 2 ACK/finalización | 0 | Rutina activada o confirmada; `src/app_state.c:handle_routine_button,process_event` |
| 37 | EMERGENCY | 1 activación, 2 ACK, 3 stop, 4 transición de fase | Para 1-3 fase anterior; para 4 fase anterior en 16 bits altos y nueva en bajos | Emergencia activada/confirmada/finalizada o cambio de fase; `src/app_state.c:process_event`, `src/flash_memory.c:storage_save_emergency_phase` |
| 38 | QUEUE_DROP | `event_type_t` descartado | Retorno de `k_msgq_put` | Cola FSM llena; `src/app_state.c:add_event_for_conn` |
| 39 | RETRY_FIRST | Flujo en byte alto y comando en bajo | Resultado del primer intento | Primer intento del flujo; `src/diag_history.c:diag_retry_attempt` desde FSM, I2C o ADC |
| 40 | RETRY_CHANGE | Flujo/comando | Nuevo resultado de un reintento | Cambio de retorno en el flujo; `src/diag_history.c:diag_retry_attempt` |
| 41 | RETRY_SUMMARY | Flujo/comando | Reintentos iguales acumulados desde el último registro del flujo | Cada 60 s con reintentos o al cerrar/cambiar flujo; `src/diag_history.c:diag_retry_attempt,diag_retry_end` |
| 42 | RETRY_END | Flujo/comando | 1 ACK, 2 cancelación, 3 desconexión, 4 cambio de estado/operación | ACK, cancelación, desconexión o cambio de operación; `src/diag_history.c:diag_retry_end` |
| 43 | SUSPEND | 1 entrada, 2 salida | Para entrada: 0 gesto, 1 batería crítica, 2 reset fallido; para salida: 0 setup, 1 ventana crítica, 2 batería recuperada, 3 emergencia | Entrada/salida de suspensión; `src/app_state.c:enter_unpaired_idle,start_setup_from_idle,start_critical_window,process_event` |
| 48 | HAPTIC | `haptics_diag_result_t` | Registro STATUS bruto, 0xff si no disponible | Autodiagnóstico háptico completado; `src/haptics.c:haptics_diagnostic_finish` |
| 53 | HAPTIC_START | ID del patrón en byte bajo, o `0x80 \| effect` para efecto de biblioteca | 0 | Primer RTP no nulo aplicado o comando GO aceptado; `uptime_ms` es el inicio efectivo observado por firmware. |
| 54 | HAPTIC_END | Mismo ID en byte bajo; resultado en byte alto | Duración en ms desde HAPTIC_START | Finalización tras idle, interrupción o fallo. Resultados: 0 completo, 1 interrumpido, 2 error I2C, 3 timeout, 4 error al detener. |
| 49 | I2C | Reservado | 0 | Reservado; no se genera |
| 50 | ADC | Reservado | 0 | Reservado; no se genera |
| 51 | BATTERY_LEVEL | Nivel confirmado 0/1/2 | Nivel anterior (`0xffffffff` desconocido) | Nivel confirmado por votos; `src/battery.c:battery_finish_verification` |
| 52 | BATTERY_SAMPLE | 0 | mV de una lectura existente, como máximo una cada 6 h | Primera medición válida y luego una cada 6 h; `src/battery.c:battery_monitor_work_handler` |
| 64 | STORAGE | Operación en byte alto (1 init, 2 lectura, 3 escritura, 4 delete), clave en bajo (0 subsistema/general, 1 APP_ID, 2 rutina pendiente o emergencia según operación, 3 emergencia, 4 nombre; para delete 0 rutina obsoleta, 1 rutina pendiente, 2 APP_ID, 3 emergencia, 4 nombre) | Retorno exacto de Settings cuando se ejecuta esa operación | Error de Settings; `src/flash_memory.c:app_settings_set,storage_init,storage_save_*,storage_factory_reset` |
| 65 | SMP | 1 habilitar, 2 deshabilitar | Retorno | Registro o baja del servicio SMP; `src/ota_access.c:ota_access_init,ota_access_enable,close_service_locked` |
| 66 | OTA | 1 imagen de prueba, 2 confirmación, 3 timeout, 4 inicio de transferencia, 5 pendiente, 6 detención | Para 6, 1 si quedó pendiente; otros 0 | Imagen de prueba, confirmación/timeout o transferencia OTA; `src/main.c:main`, `src/test_image_guard.c:image_confirmed_handler,confirmation_deadline_handler`, `src/ota_access.c:image_status_handler` |
| 67 | TIME_SYNC | 0 | Timestamp Unix recibido, segundos `uint32` | CTRL 0x01 autenticado; `src/diag_ble.c:ctrl_write`. `uptime_ms` es el instante de recepción |

Los flujos de reintento son 0 emergencia, 1 rutina, 2 ACK de autenticación,
3 I2C y 4 ADC. Para I2C, el byte bajo identifica el registro: bit 7 = lectura,
bit 7 limpio = escritura. Se emite el primer intento, un registro por cambio de resultado,
y un resumen de reintentos idénticos al pasar 60 segundos o finalizar. Un ACK,
una cancelación, una desconexión o una nueva operación vacía el resumen pendiente
y emite `RETRY_END`. No se actualizan registros publicados. Los reintentos usan
los temporizadores existentes. La emisión es una copia corta bajo spinlock, sin
Flash, BLE ni ADC adicional.
El callback de desconexión cierra los flujos de comunicación de la sesión activa
aun si la cola de la FSM está llena.

Los callbacks fatales mantienen su reinicio inmediato: intentar tomar el spinlock
desde una falla del kernel o del controlador podría bloquear el reset. El rollback
no puede identificarse con certeza entre arranques sin persistencia. El snapshot
de contexto se publica al finalizar cada evento de FSM; los eventos producidos
durante la transición pueden contener el estado previo hasta esa publicación.

## Historial por BLE (etapa 2)

`VERSION` en la raíz es la única fuente de versión: Zephyr genera `APPVERSION`
(usado por `BOOT`) y `CONFIG_MCUBOOT_IMGTOOL_SIGN_VERSION` (usado al firmar OTA)
a partir de ese archivo. El valor actual sigue siendo `2.4.0+0`.

Los UUID disponibles, independientes de la característica Diagnostics antigua, son:

| Elemento | UUID | Propiedad |
| --- | --- | --- |
| Servicio | `a407e00a-00c1-464d-9173-2cb8be585400` | Registro dinámico |
| INFO | `a407e00a-00c1-464d-9173-2cb8be585401` | READ |
| CTRL | `a407e00a-00c1-464d-9173-2cb8be585402` | WRITE |
| DATA | `a407e00a-00c1-464d-9173-2cb8be585403` | NOTIFY |

Tras autenticarse, la aplicación escribe `0x74` en Commands RX para registrar el
servicio; `0x75` lo deshabilita. El cliente debe refrescar la base GATT tras
habilitarlo, como hace para SMP. El servicio pertenece sólo a esa conexión; se
cierra al desconectar o tras 120 segundos sin actividad. Una transferencia que
progresa reinicia ese plazo. La descarga puede continuar durante una emergencia
pendiente de ACK o confirmada. Las operaciones de
INFO y CTRL exigen la conexión autenticada titular. DATA se emite sólo para
esa conexión si está suscripta.

### INFO — 24 bytes, little endian

El MTU ATT mínimo de 23 bytes requiere un Read Blob adicional a partir del
offset 22. El bridge NimBLE devuelve los 24 bytes en una única línea serie.

| Offset | Tipo | Campo |
| ---: | --- | --- |
| 0 | u8 | Versión de formato, `1` |
| 1 | u8 | Tamaño de registro, `20` |
| 2 | u8 | Estado: `0` inactivo, `1` activo, `2` finalizado, `3` cancelado, `4` interrumpido por sobrescritura |
| 3 | u8 | Flags: bit 0 = emergencia activa; bit 1 = informe persistente disponible; restantes reservados |
| 4 | u32 | `boot_id` actual |
| 8 | u32 | Primera secuencia disponible, inclusiva |
| 12 | u32 | Próxima secuencia, exclusiva |
| 16 | u32 | Uptime actual en ms, módulo 2^32 |
| 20 | u32 | `end_next` fijado al comenzar la descarga, exclusivo |

El estado `2` junto con `end_next` indica el fin: el cliente debe haber recibido
cada `seq` solicitada menor que `end_next`. No se envía paquete de fin. Las
secuencias nuevas después de iniciar no se incorporan a la transferencia en
curso. `first > seq` esperada o estado `4` indica hueco por sobrescritura.
INFO describe la transferencia del anillo RAM: muestra estado 0 durante una
transferencia del informe persistente. El estado 2 de cualquiera de las dos
descargas se publica después del callback de su última notificación DATA.

### CTRL — WRITE con respuesta

Todos los enteros son little endian. Las operaciones 2 y 3 nombran el
`boot_id` para evitar confundir historiales anteriores y posteriores a un
arranque o reset manual. Sólo existe el historial actual en esta etapa.

| Comando | Payload exacto | Efecto |
| --- | --- | --- |
| `0x01` | `01 unix_s:u32` (5 bytes) | Genera `TIME_SYNC` con `arg32=unix_s` y `uptime_ms` capturado al recibir la escritura; no cambia el reloj monotónico. |
| `0x02` | `02 boot_id:u32 from_seq:u32` (9 bytes) | Inicia o reanuda desde `from_seq` en `[first,next]`; fija `end_next=next`. |
| `0x03` | `03 boot_id:u32 through_seq:u32` (9 bytes) | Descarta el prefijo hasta `through_seq` sólo si fue transferido consecutivamente, pertenece al arranque y la descarga está activa o finalizada. |
| `0x04` | `04` (1 byte) | Cancela la transferencia activa y limpia su cursor; no descarta registros ni una confirmación ya habilitada del informe. |
| `0x05` | `05` (1 byte) | Reinicia manualmente sólo el historial diagnóstico. |
| `0x06` | `06` (1 byte) | Inicia la descarga independiente del informe persistente por `HISTORY_DATA`. |
| `0x07` | `07 report_id:u64` (9 bytes) | Confirma el informe descargado y lo elimina de NVS sólo si ese ID sigue vigente. |

`0x05` requiere una conexión autenticada y el servicio de historial habilitado.
Se rechaza si hay emergencia activa, actualización OTA en curso, transferencia
activa o una notificación DATA todavía pendiente. Una descarga finalizada no
impide el reset ni exige `0x04`. El reset borra los registros en RAM, deja
`first=next=1` y `overwritten=0`, limpia los acumuladores de reintentos
diagnósticos y genera un `boot_id` nuevo y distinto. Invalida el cursor,
snapshot y prefijo confirmable anteriores; una confirmación con el `boot_id`
anterior recibe error ATT. Envía un nuevo `A2` con el identificador nuevo y el
uptime actual si Diagnostics TX está suscrito; si se suscribe después, recibirá
el `A2` habitual de autenticación con el identificador vigente. Conserva el
contexto del logger (FSM, tensión y flags), y no
reinicia el MCU ni altera uptime, FSM, autenticación, rutina, emergencia o
configuración almacenada. Las retransmisiones funcionales siguen intactas.

El historial circular sigue residiendo sólo en RAM. `0x05` elimina además el
informe persistente de reinicio en NVS, antes de vaciar el historial RAM; si
falla la eliminación, responde error ATT y conserva el historial RAM. No toca
APP_ID, nombre ni estado de emergencia.

### Informe persistente de reinicio

Se conserva **un solo informe**, en la clave Settings/NVS `joya_diag/report`,
fuera de las claves `joya/*`. `CONFIG_JOYA_DIAG_REPORT_MAX_RECORDS` limita los
registros capturados (por defecto 10, máximo 10). El valor de formato 1 tiene
longitud fija de 224 bytes, también si se configura un máximo menor:
`report_id:u64`, `boot_id:u32`, `uptime_ms:u32`,
`crc32:u32`, `version:u8` (1), `count:u8`, `reason:u8`, `reserved:u8`, seguidos
por los últimos `count` registros de 20 bytes en orden cronológico y posiciones
no usadas en cero. Los enteros del valor NVS usan el endian nativo nRF52
(little endian). El CRC32 IEEE cubre el valor completo con el campo CRC puesto
a cero. Al arrancar, Settings lo valida y conserva en RAM; una consulta de
disponibilidad no accede a Flash. `report_id` es un número aleatorio de 64 bits,
distinto del informe inmediatamente anterior. No se asume que el informe
corresponda al reinicio físico más reciente: puede proceder de batería crítica.
`reason`: 1 reinicio por software, 2 solicitud de reset MCUmgr/OTA, 3 bloqueo
detectado por watchdog, 4 entrada en batería crítica. `RESETREAS` del arranque
actual es un dato separado. Un guardado válido reemplaza al informe anterior;
el fallo de guardado deja disponible el último válido. No se escribe desde
manejadores fatales ni interrupciones.
La solicitud de reinicio MCUmgr usa el hook `CONFIG_MCUMGR_GRP_OS_RESET_HOOK`
para capturar el informe antes de que se programe el reset OTA.
El respaldo es auxiliar: se captura en RAM y se envía a una cola de trabajo de
baja prioridad. El watchdog y la FSM no esperan a NVS; los reinicios controlados
esperan como máximo 100 ms y continúan aunque el guardado no termine. Una
emergencia activa no impide capturar un informe por watchdog, reinicio u
entrada en batería crítica: esta última captura se encola sin esperar Flash.
Si la cola está ocupada o falla el guardado, permanece el último informe
válido. El reset manual y la confirmación rechazan con error
una operación cuando hay una escritura de informe en curso.

`HISTORY_CTRL` también admite READ autenticado. Devuelve 24 bytes de metadatos
del informe: `version:u8`, `reason:u8`, `count:u8`, `state:u8`,
`report_id:u64`, `boot_id:u32`, `uptime_ms:u32`, `delivered:u32`, little endian.
Sin informe devuelve error ATT. Tras `0x06`, `HISTORY_DATA` notifica sus registros
originales, sin alterar el anillo RAM. `state` vale 0 inactivo, 1 activo y 2
finalizado; después de cancelar una descarga incompleta vuelve a 0. La descarga puede continuar durante una emergencia y
usa el mismo control de flujo BLE que el anillo; sólo una transferencia puede
estar activa. Al completarse, libera ese lugar para otra descarga; conserva
independientemente la posibilidad de confirmar el informe por su ID incluso
después de descargar el anillo RAM. `0x04` cancela la transferencia activa,
sin borrar un informe ya descargado. Para confirmar, el cliente
debe haber recibido los `count` registros, observar estado 2 y escribir `0x07`
con el ID exacto. Si se guardó un informe nuevo o falla la eliminación NVS,
no se informa éxito. Los registros usan el `boot_id` y uptime originales del
informe; no se les aplica el `A2` del arranque actual.

La partición Settings existente mide 24 KiB (`0x6000`, seis páginas de 4 KiB);
NVS utiliza los sectores que caben en ella. El valor máximo ocupa 224 bytes,
aproximadamente 1 % de la partición, más entradas pequeñas de nombre y
metadatos de NVS. APP_ID (16 bytes), nombre (hasta 32) y estado de emergencia
siguen en sus claves y no se reescriben al guardar o borrar un informe.

Una descarga desde una secuencia posterior a `first` es válida para inspeccionar
o reanudar, pero no habilita confirmar registros anteriores omitidos. El servidor
sólo amplía el prefijo confirmable si cada secuencia se envió contiguamente desde
la primera disponible; una sobrescritura invalida ese prefijo hasta iniciar una
nueva descarga desde el nuevo `first`. Una conexión nueva también reinicia el
prefijo confirmable. El éxito de una notificación nunca borra
registros. La confirmación significa que el cliente almacenó el prefijo indicado.
Los comandos inválidos, fuera de rango, de otro arranque o de otra conexión
reciben error ATT.

`CTRL 0x01` es una referencia temporal complementaria para los registros del
historial. Para asociar el uptime de Joya con la hora del teléfono en cada
autenticación, la aplicación puede usar el `A2` automático de Diagnostics TX,
sin habilitar este servicio de historial.

### DATA — NOTIFY

Cada valor es la concatenación de 1 a 4 registros de 20 bytes, sin cabecera.
Con MTU 23 se envía un registro exacto. Con MTU mayor se limita a cuatro por
notificación para preservar buffers BLE y tiempo de workqueue. Los campos de
cada registro se serializan en el orden de la tabla de etapa 1, todos los
enteros multibyte little endian. La transferencia sale de un work diferido,
una notificación cada 30 ms como máximo y reintento cada 150 ms ante error.
Sólo mantiene una notificación DATA pendiente: espera el callback de envío
antes de encolar la siguiente. Así deja recursos BLE para Commands TX,
incluidos los reintentos `0x04` y los ACK de `0x41`/`0x42`, sin alterar sus
temporizadores. Si el stack no tiene recursos, conserva el cursor y reintenta;
la recepción de Commands RX y la FSM no esperan a la descarga.
La suscripción, autenticación, cancelación, confirmación y desconexión mantienen
sus reglas anteriores. No se registran sus propios paquetes en el historial.
No se mantienen locks
del anillo durante llamadas BLE.

### Consola y bridge

El bridge `tools/ota/bridge_ota/bridge_ota.ino` acepta `ENABLE_HISTORY`,
`DISABLE_HISTORY` y `DISCOVER_HISTORY`; expone `HISTORY_INFO`, `HISTORY_CTRL`
y `HISTORY_DATA` mediante los comandos GATT existentes. Ya reenvía las
notificaciones `DIAG_RX`, incluido `A2`, sin cambios. La consola se suscribe
automáticamente a Diagnostics al autenticar, muestra `boot_id`, uptime y hora
de recepción de `A2`, y conserva las referencias por `boot_id` durante la
sesión de consola. La hora absoluta estimada puede reconstruirse para eventos
anteriores a la autenticación. `HISTORY_SYNC` sigue siendo una referencia manual
complementaria. La consola añade:

```text
HISTORY_ENABLE
HISTORY_INFO
HISTORY_SYNC                     # usa Unix actual del equipo
HISTORY_SYNC 1796000000
HISTORY_SHOW                    # historial completo en terminal, sin borrar
HISTORY_SHOW 120                # desde la secuencia 120
HISTORY_DOWNLOAD csv campo.csv   # desde first, sin borrar
HISTORY_DOWNLOAD 120 json tramo.json
HISTORY_DOWNLOAD csv campo.csv --confirm
HISTORY_CONFIRM 250             # sólo tras exportar ese prefijo en esta sesión
HISTORY_CANCEL
HISTORY_RESET                   # exige escribir HISTORY_RESET para confirmar el borrado
HISTORY_REPORT_INFO             # disponibilidad y metadatos
HISTORY_REPORT_SHOW             # muestra sin borrar
HISTORY_REPORT_DOWNLOAD json informe.json
HISTORY_REPORT_DOWNLOAD csv informe.csv
HISTORY_REPORT_CONFIRM          # sólo tras exportar en esta sesión
HISTORY_DISABLE
```

CSV y JSON incluyen campos crudos, `raw_hex`, `(boot_id, seq)`, nombres y
argumentos decodificados y el origen de la hora (`A2` o `TIME_SYNC`). La consola
reconstruye el rollover de uptime según la secuencia y usa la referencia del
mismo `boot_id` más cercana en uptime. La hora asociada a `A2` es la de recepción
en la computadora, por lo que incluye la latencia BLE y serie. Detecta huecos y
duplicados; `HISTORY_SHOW`, `HISTORY_INFO` y la descarga normal nunca descartan
registros. Sólo `HISTORY_CONFIRM` o `HISTORY_DOWNLOAD ... --confirm` pueden
descartarlos; si falla la exportación no se confirma nada.
`HISTORY_RESET` también borra registros y descarta cualquier confirmación
pendiente de la sesión; la consola verifica el nuevo `boot_id` y los contadores,
y asocia la nueva referencia `A2` a ese identificador. Esta integración de
la consola no requiere volver a programar el ESP32 si ya ejecuta el bridge de
la etapa 2. El protocolo OTA previo sigue disponible.
La exportación del informe incluye sus metadatos y registros originales. La
consola sólo habilita su confirmación después de una exportación correcta.
