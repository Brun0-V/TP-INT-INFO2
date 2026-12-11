#ifndef HARDWARE_H
#define HARDWARE_H

/*
 * Capa de hardware para la simulacion en PROTEUS (ESP32-C3 SuperMini de TEP).
 *
 * Misma interfaz y mismos pines que SRC/main/hardware.h: funciones.c, pantallas.c
 * y main.c se compilan sin cambios. Diferencias con la placa real:
 *   - Encoder: modelo KY-040 de TEP (CLK GPIO1, DT GPIO3, SW GPIO4).
 *   - El modelo de TEP corre el firmware en un ATmega2560 oculto, donde int es
 *     de 16 bits: PWM_MAX es long para que PWM_CARGA_MAX no desborde.
 */

#include <stdint.h>
#include "funciones.h"
#include "u8g2.h"

#define PIN_TEMP_ADC  0
#define PIN_ENC_CLK   1   
#define PIN_ENC_DT    3  
#define PIN_ENC_SW    4 
#define PIN_I2C_SDA   8
#define PIN_I2C_SCL   9
#define PIN_CHG_PWM   5
#define PIN_DCHG_PWM  10
#define PIN_BUZZER    20

#define PWM_MAX       1023L    // resolucion de 10 bits (long: int es de 16 bits en el AVR)
#define TEMP_SIN_NTC  (-99.0f) // bat.temp cuando no hay termistor conectado

void hw_init(void);
uint32_t hw_millis(void);
void hw_esperar_ciclo(uint32_t ms);
void hw_log(const char *s);

void hw_beep(uint32_t ms);
evento_t hw_leer(bat_medicion_t *b);
int hw_ina_ok(void);                 // 0 si fallo la ultima lectura del INA219
void hw_salida(salida_t s, int duty); // duty 0..PWM_MAX; la otra salida se apaga
u8g2_t *hw_pantalla(void);

#endif
