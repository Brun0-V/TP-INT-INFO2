/*
 * Capa de hardware para Proteus: ESP32-C3 SuperMini de TEP (core "TEP Boards
 * for Proteus" 1.3.0, Arduino sobre un ATmega2560 oculto). Implementa hardware.h
 * igual que SRC/main/hardware.c, pero con la API de Arduino:
 *
 *  - I2C compartido (Wire, GPIO8/9): INA219 GY-219 de TEP (0x40) + OLED 2.42"
 *    SSD1309 de TEP en modo I2C (0x3C). Se usa el mismo setup de u8g2 que en la
 *    placa (driver SSD1306); el modelo ignora el comando 0x8D, que el SSD1309 no tiene.
 *  - PWM 20 kHz / 10 bits en GPIO5 (carga) y GPIO10 (descarga).
 *  - Encoder KY-040 de TEP (CLK GPIO1, DT GPIO3, SW GPIO4): misma ISR y misma
 *    tabla de cuadratura que hardware.c. Proteus no corre PCINT, pero el modelo
 *    de la C3 enruta attachInterrupt() de cualquier GPIO.
 *  - NTC: en PCB/Board.kicad_sch el NTC (R6) va de 3V3 a TEMP_ADC y la fija de
 *    10k (R7) a GND. La cuenta de abajo es para ESA conexion (en hardware.c esta
 *    hecha para el NTC contra GND).
 *  - GPIO20 (buzzer) es el RX del monitor serie del modelo: se apaga el RX de la
 *    UART y se usa solo el TX (GPIO21) para hw_log.
 */
#include <Arduino.h>
#include <Wire.h>
#include <math.h>

extern "C" {
#include "hardware.h"
}

/* ---- Parametros del hardware (iguales a hardware.c) ---- */
#define I2C_HZ          400000
#define OLED_ADDR       0x3C
#define INA_ADDR        0x40
#define INA_SHUNT_OHM   0.1f
#define PWM_HZ          20000
#define NTC_R_FIJA      10000.0f
#define NTC_R0          10000.0f
#define NTC_BETA        3950.0f
#define ADC_VREF_MV     3300

#define INA_REG_CONFIG  0x00
#define INA_REG_SHUNT   0x01
#define INA_REG_BUS     0x02
/* 32 V, PGA /8 (+-320 mV), bus y shunt promediando 8 muestras, continuo */
#define INA_CONFIG      0x3DDF

#define ENC_PASOS       4        // transiciones de cuadratura por "click"

static u8g2_t u8g2;
static int ina_ok;
static uint32_t beep_hasta;
static volatile int enc_cuenta;
static volatile uint8_t enc_estado;

/* ------------------------------------------------------------------ */
/* Encoder (igual que enc_isr de hardware.c)                           */
/* ------------------------------------------------------------------ */

static void enc_isr(void)
{
    static const int8_t tabla[16] = { 0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0 };
    uint8_t s = (uint8_t)(digitalRead(PIN_ENC_CLK) << 1 | digitalRead(PIN_ENC_DT));

    enc_estado = (uint8_t)((enc_estado << 2 | s) & 0x0F);
    enc_cuenta += tabla[enc_estado];
}

/* ------------------------------------------------------------------ */
/* u8g2 <-> Wire                                                       */
/* ------------------------------------------------------------------ */

static uint8_t byte_i2c(u8x8_t *u8x8, uint8_t msg, uint8_t arg_int, void *arg_ptr)
{
    switch (msg) {
    case U8X8_MSG_BYTE_INIT:
    case U8X8_MSG_BYTE_SET_DC:
        break;
    case U8X8_MSG_BYTE_START_TRANSFER:
        Wire.beginTransmission(u8x8_GetI2CAddress(u8x8) >> 1);
        break;
    case U8X8_MSG_BYTE_SEND:
        Wire.write((const uint8_t *)arg_ptr, arg_int);   // u8g2 manda bloques de 24 bytes como maximo
        break;
    case U8X8_MSG_BYTE_END_TRANSFER:
        Wire.endTransmission();
        break;
    default:
        return 0;
    }
    return 1;
}

static uint8_t gpio_delay(u8x8_t *u8x8, uint8_t msg, uint8_t arg_int, void *arg_ptr)
{
    (void)u8x8; (void)arg_ptr;
    switch (msg) {
    case U8X8_MSG_DELAY_MILLI:   delay(arg_int); break;
    case U8X8_MSG_DELAY_10MICRO: delayMicroseconds(10u * arg_int); break;
    default:                     break;   // no hay pines de reset / DC que manejar
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* INA219                                                              */
/* ------------------------------------------------------------------ */

static int ina_escribir(uint8_t reg, uint16_t val)
{
    Wire.beginTransmission(INA_ADDR);
    Wire.write(reg);
    Wire.write((uint8_t)(val >> 8));
    Wire.write((uint8_t)(val & 0xFF));
    return Wire.endTransmission() == 0;
}

static int ina_leer(uint8_t reg, uint16_t *val)
{
    Wire.beginTransmission(INA_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0)
        return 0;
    if (Wire.requestFrom((uint8_t)INA_ADDR, (uint8_t)2) != 2)
        return 0;
    uint8_t hi = Wire.read();
    uint8_t lo = Wire.read();
    *val = (uint16_t)(hi << 8 | lo);
    return 1;
}

/* ------------------------------------------------------------------ */

extern "C" void hw_init(void)
{
    /* Primero las salidas de potencia en bajo */
    pinMode(PIN_CHG_PWM, OUTPUT);
    pinMode(PIN_DCHG_PWM, OUTPUT);
    digitalWrite(PIN_CHG_PWM, LOW);
    digitalWrite(PIN_DCHG_PWM, LOW);
    ledcAttach(PIN_CHG_PWM, PWM_HZ, 10);
    ledcAttach(PIN_DCHG_PWM, PWM_HZ, 10);
    ledcWrite(PIN_CHG_PWM, 0);
    ledcWrite(PIN_DCHG_PWM, 0);

    /* Monitor serie solo con TX: GPIO20 (RX) queda libre para el buzzer */
    Serial.begin(115200);
    UCSR0B &= (uint8_t)~_BV(RXEN0);
    pinMode(PIN_BUZZER, OUTPUT);
    digitalWrite(PIN_BUZZER, LOW);

    /* Encoder y pulsador */
    pinMode(PIN_ENC_CLK, INPUT_PULLUP);
    pinMode(PIN_ENC_DT, INPUT_PULLUP);
    pinMode(PIN_ENC_SW, INPUT_PULLUP);
    /* estado inicial real (en hardware.c arranca en 0 y el primer click se pierde) */
    enc_estado = (uint8_t)(digitalRead(PIN_ENC_CLK) << 1 | digitalRead(PIN_ENC_DT));
    attachInterrupt(digitalPinToInterrupt(PIN_ENC_CLK), enc_isr, CHANGE);
    attachInterrupt(digitalPinToInterrupt(PIN_ENC_DT), enc_isr, CHANGE);

    /* I2C */
    Wire.begin();
    Wire.setClock(I2C_HZ);

    ina_ok = ina_escribir(INA_REG_CONFIG, INA_CONFIG);
    if (!ina_ok)
        hw_log("ERROR: INA219 no responde\r\n");

    /* OLED */
    u8g2_Setup_ssd1306_i2c_128x64_noname_f(&u8g2, U8G2_R0, byte_i2c, gpio_delay);
    u8g2_SetI2CAddress(&u8g2, OLED_ADDR << 1);
    u8g2_InitDisplay(&u8g2);
    u8g2_SetPowerSave(&u8g2, 0);
}

extern "C" uint32_t hw_millis(void)
{
    return millis();
}

extern "C" void hw_esperar_ciclo(uint32_t ms)
{
    static uint32_t ultimo;
    uint32_t ahora = millis();

    if (beep_hasta && (int32_t)(ahora - beep_hasta) >= 0) {
        digitalWrite(PIN_BUZZER, LOW);
        beep_hasta = 0;
    }
    if (ultimo == 0)
        ultimo = ahora;
    ultimo += ms;
    if ((int32_t)(ultimo - ahora) > 0)
        delay(ultimo - ahora);
    else
        ultimo = ahora;     // el ciclo se paso de tiempo: no se acumula atraso
}

extern "C" void hw_log(const char *s)
{
    Serial.print(s);
}

extern "C" void hw_beep(uint32_t ms)
{
    /* el buzzer de Proteus es de continua: se prende aca y se apaga en hw_esperar_ciclo */
    digitalWrite(PIN_BUZZER, HIGH);
    beep_hasta = millis() + ms;
    if (!beep_hasta)
        beep_hasta = 1;
}

extern "C" void hw_salida(salida_t s, int duty)
{
    int chg = s == SAL_CARGA ? duty : 0;
    int dch = s == SAL_DESCARGA ? duty : 0;

    ledcWrite(PIN_CHG_PWM, (uint32_t)limitar(chg, 0, PWM_MAX));
    ledcWrite(PIN_DCHG_PWM, (uint32_t)limitar(dch, 0, PWM_MAX));
}

extern "C" int hw_ina_ok(void)
{
    return ina_ok;
}

static float leer_temp(void)
{
    uint32_t suma = 0;
    float mv;

    for (uint8_t k = 0; k < 4; k++)
        suma += analogReadMilliVolts(PIN_TEMP_ADC);
    mv = suma / 4.0f;
    if (mv > ADC_VREF_MV - 50 || mv < 100)   // abierto o en corto: sin termistor
        return TEMP_SIN_NTC;

    /* NTC entre 3V3 y el ADC, 10k fija a GND (PCB/Board.kicad_sch: R6 / R7) */
    float r = NTC_R_FIJA * (ADC_VREF_MV - mv) / mv;
    return 1.0f / (1.0f / 298.15f + logf(r / NTC_R0) / NTC_BETA) - 273.15f;
}

extern "C" evento_t hw_leer(bat_medicion_t *b)
{
    static int sw_antes = 1;
    uint16_t bus_raw, shunt_raw;
    evento_t ev = EV_NINGUNO;
    int sw, n;

    /* Mediciones (igual que hardware.c) */
    ina_ok = ina_leer(INA_REG_BUS, &bus_raw) && ina_leer(INA_REG_SHUNT, &shunt_raw);
    if (ina_ok) {
        b->v = (bus_raw >> 3) * 0.004f;
        /* la corriente circula en un solo sentido en cada modo: se usa el modulo */
        b->i = fabsf((int16_t)shunt_raw * 0.00001f / INA_SHUNT_OHM);
    }
    b->temp = leer_temp();

    /* Pulsador (activo bajo); el periodo del ciclo hace de antirrebote */
    sw = digitalRead(PIN_ENC_SW);
    if (sw_antes && !sw)
        ev = EV_PULSADO;
    sw_antes = sw;
    if (ev != EV_NINGUNO)
        return ev;

    /* Encoder (int es de 16 bits en el AVR: se lee con las interrupciones apagadas) */
    noInterrupts();
    n = enc_cuenta;
    if (n >= ENC_PASOS) {
        enc_cuenta -= ENC_PASOS;
        ev = EV_ABAJO;
    } else if (n <= -ENC_PASOS) {
        enc_cuenta += ENC_PASOS;
        ev = EV_ARRIBA;
    }
    interrupts();
    return ev;
}

extern "C" u8g2_t *hw_pantalla(void)
{
    return &u8g2;
}
