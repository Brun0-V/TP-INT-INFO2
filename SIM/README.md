# Simulación del Cargador Universal

## Parámetros

- Entrada: **20 V** (trigger USB-C PD). PWM de 20 kHz y 10 bits.
- Celda 18650 Li-Ion de 3000 mAh, R interna de 70 mΩ, curva OCV típica.
- Carga a **2.0 A** / 4.20 V (0.67 C para una celda de 3000 mAh). 
- Descarga: 0.5 A en SPICE y 1.0 A en firmware-in-the-loop, con corte a 3.0 V.

## Resultados

### SPICE: etapa de carga

| | Medido | Consigna |
|---|---|---|
| Corriente en CC (celda a 3.6 V) | **1.997 A** | 2.0 A |
| Tensión en CV (celda a 4.15 V) | **4.1998 V** | 4.20 V |
| Corriente en L1 | 1.08 – 2.93 A (modo continuo) | |
| Rendimiento (10.7 W de entrada, 8.0 W en la batería) | ~74 % | |

![arranque](resultados/spice_carga_arranque.png)
![conmutación](resultados/spice_carga_conmutacion.png)
![CV](resultados/spice_carga_cv.png)

### SPICE: etapa de descarga

Corriente promedio de **0.500 A**, con pulsos de 3.03 A por R5. La potencia en
R5 es de ~1.6 W y en Q2 de ~0.06 W.

![descarga](resultados/spice_descarga.png)

### Firmware-in-the-loop

| Escenario | Resultado |
|---|---|
| Carga completa desde 3.0 V | **2923 mAh en 2.3 h**: CC a 2 A durante 0.9 h, CV hasta I < 0.2 A. Temperatura máxima de la celda: 31.6 °C |
| Descarga a 1 A (configurada desde el menú) | Capacidad medida de **2906 mAh**, corte a 3.0 V |
| Sobretemperatura (ambiente a 75 °C) | Pausa (IDLE) al llegar a 45 °C y reanuda debajo de 35 °C |
| Batería desconectada en plena carga | Corte por sobretensión en el ciclo siguiente (40 ms) |

![carga](resultados/fil_carga.png)
![descarga](resultados/fil_descarga.png)
![temperatura](resultados/fil_temperatura.png)
![desconexión](resultados/fil_desconexion.png)
![pantallas](resultados/pantallas_oled.png)

