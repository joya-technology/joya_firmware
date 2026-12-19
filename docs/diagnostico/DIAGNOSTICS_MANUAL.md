# Integración BLE — Historial de diagnóstico Joya

Todos los valores multibyte se transmiten en **little endian**.

## 1. Referencia temporal

Suscribirse a la característica Diagnostics:

`a407e00a-00c1-464d-9173-2cb8be585202`

Después de la autenticación, Joya envía automáticamente:

- `A0 MM`: resultado de inicialización.
- `A2 [uptime_ms:u32] [boot_id:u32]`: referencia temporal de 9 bytes.

Al recibir `A2`, guardar la hora absoluta del teléfono junto con el uptime y el boot_id recibidos.

Esto permite reconstruir la hora estimada de cada evento:

`hora_evento = hora_recepción_A2 + uptime_evento - uptime_A2`

Las referencias deben conservarse por boot_id, incluso después de una desconexión o reinicio.

No es necesario habilitar el servicio de historial para recibir A2.

## 2. Habilitar y deshabilitar historial

Escribir en Commands RX (`...5002`), con Joya autenticada:

| Comando HEX | Función |
|---|---|
| `74` | Habilitar servicio |
| `75` | Deshabilitar servicio |

El servicio se deshabilita automáticamente al desconectarse o después de 120 segundos de inactividad.

Después de enviar `74`, refrescar los servicios GATT, como se hace actualmente con SMP.

## 3. Servicio y características

| Elemento | UUID | Operación |
|---|---|---|
| Service | `a407e00a-00c1-464d-9173-2cb8be585400` | — |
| INFO | `a407e00a-00c1-464d-9173-2cb8be585401` | READ |
| CTRL | `a407e00a-00c1-464d-9173-2cb8be585402` | READ / WRITE |
| DATA | `a407e00a-00c1-464d-9173-2cb8be585403` | NOTIFY |

Suscribirse a DATA antes de iniciar cualquier descarga. Las escrituras en CTRL se realizan con respuesta.

## 4. Historial RAM

### INFO — READ (24 bytes)

| Offset | Tipo | Campo |
|---:|---|---|
| 0 | u8 | Versión del formato (1) |
| 1 | u8 | Tamaño del registro (20) |
| 2 | u8 | Estado de transferencia |
| 3 | u8 | Flags |
| 4 | u32 | boot_id |
| 8 | u32 | first |
| 12 | u32 | next |
| 16 | u32 | uptime_ms actual |
| 20 | u32 | end_next |

Estados:

- 0: inactivo.
- 1: activo.
- 2: finalizado.
- 3: cancelado.
- 4: interrumpido por sobrescritura.

Flags:

- Bit 0: emergencia activa.
- Bit 1: informe persistente disponible.

Cantidad de registros disponibles: `next - first`.

Capacidad máxima actual: 256 registros.

### Descargar historial

Escribir en CTRL:

`02 [boot_id:u32] [from_seq:u32]`

Total: 9 bytes.

Para descargar todos los registros disponibles, utilizar `from_seq = first`.

Los registros se reciben mediante notificaciones DATA. La descarga finaliza cuando INFO indica estado 2 y se recibieron todas las secuencias solicitadas menores que end_next.

### Confirmar historial

Una vez almacenados correctamente los registros, escribir en CTRL:

`03 [boot_id:u32] [through_seq:u32]`

Total: 9 bytes.

Para confirmar una descarga completa, utilizar `through_seq = end_next - 1`, siempre que se haya recibido el prefijo completo desde first.

Esto elimina únicamente los registros confirmados. Los eventos nuevos generados durante la descarga permanecen disponibles.

Una descarga sin confirmación no elimina registros.

## 5. Informe persistente (Flash)

Joya conserva un único informe con hasta 10 eventos anteriores a un reinicio o entrada en batería crítica.

Su disponibilidad se indica mediante el bit 1 de INFO.

### Consultar informe — CTRL READ (24 bytes)

| Offset | Tipo | Campo |
|---:|---|---|
| 0 | u8 | version |
| 1 | u8 | reason |
| 2 | u8 | count |
| 3 | u8 | state |
| 4 | u64 | report_id |
| 12 | u32 | boot_id original |
| 16 | u32 | uptime_ms original |
| 20 | u32 | delivered |

Motivos (reason):

- 1: reinicio por software.
- 2: reinicio MCUmgr/OTA.
- 3: watchdog.
- 4: batería crítica.

Estados: 0 inactivo, 1 activo, 2 finalizado.

Si no existe informe, la lectura de CTRL devuelve error ATT.

### Descargar informe

Escribir en CTRL:

`06`

Los registros se reciben mediante DATA, utilizando el mismo formato que el historial RAM.

La descarga termina cuando CTRL indica estado 2 y se recibieron los count registros.

### Confirmar informe

Una vez almacenado correctamente, escribir en CTRL:

`07 [report_id:u64]`

Total: 9 bytes.

Esto elimina el informe persistente sin modificar el historial RAM.

El report_id debe conservarse como entero de 64 bits, sin pérdida de precisión.

Los registros del informe corresponden a su boot_id original. No utilizar la referencia A2 de un arranque diferente.

## 6. Formato de registros DATA

Cada notificación contiene entre 1 y 4 registros consecutivos de 20 bytes, sin cabecera.

| Offset | Tipo | Campo |
|---:|---|---|
| 0 | u32 | seq |
| 4 | u32 | uptime_ms |
| 8 | u16 | event_id |
| 10 | u16 | battery_mv |
| 12 | u8 | fsm_state |
| 13 | u8 | context |
| 14 | u16 | arg16 |
| 16 | u32 | arg32 |

El boot_id se obtiene de INFO para RAM o de CTRL para el informe persistente.

Para correlacionar con PPK2, usar `uptime_ms` como instante del evento.
`BUTTON_PRESS` (44) y `BUTTON_RELEASE` (45) conservan el instante del flanco
capturado por la ISR y validado tras el debounce; `BUTTON_RELEASE.arg32` es la
duración en ms. Cada click genera ambos registros, aunque la FSM interprete
varios clicks como una sola acción `BUTTON` (33).

`HAPTIC_START` (53) marca el primer RTP no nulo aplicado o el comando GO
aceptado. `HAPTIC_END` (54) marca la finalización. En ambos, el byte bajo de
`arg16` identifica el patrón (`haptics_pattern`) o un efecto de biblioteca
(`0x80 | effect`). El byte alto de `HAPTIC_END.arg16` indica resultado:
0 completo, 1 interrumpido, 2 error I2C, 3 timeout, 4 error al detener.
`HAPTIC_END.arg32` contiene la duración en ms desde START. Si la ejecución
falla antes de aplicar el primer RTP o aceptar GO, no hay START; los errores
I2C se conservan en los eventos de reintento existentes.

Se pueden almacenar los registros binarios originales y sus metadatos para decodificarlos posteriormente.

## 7. Comandos adicionales en CTRL

| Payload | Función |
|---|---|
| `04` | Cancelar transferencia sin eliminar registros |
| `05` | Borrar todo el historial RAM y Flash (uso interno) |
| `01 [unix_s:u32]` | Referencia temporal adicional (opcional) |

No es necesario implementar 05 ni 01 en la aplicación de usuario.

## 8. Flujo recomendado

1. Autenticar normalmente y almacenar la referencia A2.
2. Enviar 74.
3. Descubrir el servicio y suscribirse a DATA.
4. Leer INFO.
5. Si existe informe persistente, descargarlo, almacenarlo y confirmarlo.
6. Descargar el historial RAM, almacenarlo y confirmarlo.
7. Enviar 75.

Las descargas RAM y Flash deben realizarse consecutivamente, nunca simultáneamente.

No confirmar registros incompletos ni ante errores de almacenamiento. Ante una desconexión, volver a habilitar el servicio y consultar los índices actuales.

Frecuencia recomendada:

- Una vez al día.
- Cuando queden menos de 50 registros libres (`next - first > 206`).
- Cuando el usuario reporte un problema.
- Cuando se detecte un informe persistente disponible.

Las transferencias de diagnóstico pueden realizarse durante una emergencia, sin interrumpir el procesamiento normal de Commands RX/TX.

## Inicialización del historial en la primera vinculación

Únicamente durante el onboarding inicial de Joya:

1. Completar la autenticación normalmente.
2. Enviar `74` a Commands RX.
3. Descubrir el servicio de historial.
4. Escribir `05` en CTRL, con respuesta.
5. Verificar mediante INFO:
   - `first = 1`
   - `next = 1`
   - `report_available = false`
   - Nuevo `boot_id`.
6. Guardar la nueva referencia temporal `A2` recibida por Diagnostics TX.
7. Enviar `75` a Commands RX.

Esta operación elimina el historial RAM y cualquier informe persistente previo, sin reiniciar Joya ni modificar su configuración, autenticación o funcionamiento.

Debe realizarse una sola vez durante la vinculación inicial, no en las autenticaciones o reconexiones habituales.
