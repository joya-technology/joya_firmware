# ADVERTISING
## Configuración actual
- Actualmente, cuando Joya se desconecta del teléfono, mantiene ambos tipos de advertising indefinidamente con los mismos parámetros

    | Parámetro | Configuración actual |
    | --- | --- |
    | Advertising conectable | 100-150 ms |
    | iBeacon | 1000-1200 ms |
    | Potencia de transmisión | +4 dBm |
    | Reducción de frecuencia con el tiempo | No |
    | Límite de duración | Sin límite |
- Esto significa que Joya sigue intentando facilitar la reconexión con la misma frecuencia, independientemente de si lleva desconectada 10 segundos o 10 horas

## Configuración propuesta
- De https://developer.apple.com/library/archive/qa/qa1931/_index.html se extrae:
    > The recommended advertising pattern and advertising intervals are: first, advertise at 20 ms intervals for at least 30 seconds. If not discovered after 30 seconds, you may change to one of the following longer intervals: 152.5 ms, 211.25 ms, 318.75 ms, 417.5 ms, 546.25 ms, 760 ms, 852.5 ms, 1022.5 ms, 1285 ms

- Implementar advertising conectable adaptativo en función del tiempo transcurrido desde la desconexión

    | Tiempo desconectado | Actual | Propuesta |
    |---|---|---|
    | 0-30 seg | 100-150 ms | 100-150 ms ms |
    | 30 seg - 5 min | 100-150 ms | 211.25 ms |
    | 5-10 min | 100-150 ms | 318.75 ms |
    | 10-60 min | 100-150 ms | 760 ms |
    | > 60 min | 100-150 ms | 1285 ms |

- Actualmente (utilizando el intervalo medio configurado y sin considerar el retardo aleatorio BLE), se generan 8 eventos por segundo
- Con la configuración propuesta, se generan (de forma aproximada)
    - 8 eventos por segundo en los primeros 30 segundos (0 %)
    - 4.73 eventos por segundo entre 30 segundos y 5 minutos (-40.8 %)
    - 3.14 eventos por segundo entre 5 y 10 minutos (-60.8 %)
    - 1.32 eventos por segundo entre 10 y 60 minutos (-83.5 %)
    - 0.78 eventos por segundo para más de una hora (-90.25 %)

## Comportamientos adicionales
- Desconexión: comienza nuevamente con el intervalo rápido
- Pulsación estando desconectado: restablece inmediatamente el intervalo rápido
- Reconexión: cancela la progresión de intervalos
- iBeacon: se mantiene en 1000-1200 ms
- TX Power: se mantiene en +4 dBm pero podría pasarse a adaptativo

# DCDC
- Habilitar DC/DC desde aplicación





# GPIOTE PORT - SENSE
GPIOTE: evaluar el reemplazo de IN por PORT/SENSE para reducir el consumo en reposo. Pendiente de respaldo documental sobre los recursos utilizados, medición experimental del ahorro y validación de la detección de ambos flancos.

> This feature can be used to wake up the CPU from a WFI or WFE type sleep in System ON when all peripherals and the CPU are idle, meaning the lowest power consumption in System ON mode. (https://docs.nordicsemi.com/r/bundle/ps_nrf52832/page/gpiote.html?section=concept_knz_kww_lr)