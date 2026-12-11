#ifndef HARDWARE_H
#define HARDWARE_H

#include <stdint.h>
#include "funciones.h"
#include "u8g2.h"

#define PWM_MAX       1023    // resolucion de 10 bits
#define TEMP_SIN_NTC  (-99.0f) // bat.temp cuando no hay termistor conectado

/* ---- Parametros del hardware (ajustar segun la placa) ---- */
#define PIN_TEMP_ADC  0
#define PIN_ENC_CLK   1
#define PIN_ENC_DT    3
#define PIN_ENC_SW    4
#define PIN_I2C_SDA   8
#define PIN_I2C_SCL   9
#define PIN_CHG_PWM   5
#define PIN_DCHG_PWM  10
#define PIN_BUZZER    20

#define I2C_HZ          400000
#define OLED_ADDR       0x3C
#define INA_ADDR        0x40
#define INA_SHUNT_OHM   0.1f     // shunt del modulo INA219 (R100)
#define PWM_HZ          20000
#define BUZZER_HZ       2700
#define ENC_PASOS       4        // transiciones de cuadratura por "click"
#define NTC_R_FIJA      10000.0f
#define NTC_R0          10000.0f
#define NTC_BETA        3950.0f
#define ADC_VREF_MV     3300

/* Registros del INA219 */
#define INA_REG_CONFIG  0x00
#define INA_REG_SHUNT   0x01
#define INA_REG_BUS     0x02
/* 32 V, PGA /8 (+-320 mV), bus y shunt promediando 8 muestras, continuo */
#define INA_CONFIG      0x3DDF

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
