/*
 * Capa de hardware: ESP32-C3 SuperMini (ESP-IDF 5.x)
 *
 *  - I2C compartido: INA219 (0x40) + OLED 2.42" (driver SSD1306, 0x3C)
 *  - PWM 20 kHz: CHG_PWM (NPN -> P-MOS del buck, alto = conduce)
 *                DCHG_PWM (N-MOS con R de 1 ohm, alto = conduce)
 *  - Encoder rotativo por interrupciones + pulsador por polling
 *  - Termistor NTC 10k (B 3950) contra GND con 10k a 3V3 (opcional)
 *  - Buzzer con onda cuadrada (sirve para buzzer magnetico o activo)
 */

#include "hardware.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"

/* ---- Parametros del hardware (ajustar segun la placa) ---- */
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

static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t dev_oled, dev_ina;
static adc_oneshot_unit_handle_t adc;
static adc_cali_handle_t adc_cali;
static esp_timer_handle_t beep_timer;
static u8g2_t u8g2;
static int ina_ok;

static portMUX_TYPE enc_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile int enc_cuenta;
static uint8_t enc_estado;

/* ------------------------------------------------------------------ */
/* u8g2 <-> ESP-IDF                                                    */
/* ------------------------------------------------------------------ */

static uint8_t u8x8_byte_idf(u8x8_t *u8x8, uint8_t msg, uint8_t arg_int, void *arg_ptr)
{
    static uint8_t buf[64];
    static size_t n;

    switch (msg) {
    case U8X8_MSG_BYTE_INIT:
    case U8X8_MSG_BYTE_SET_DC:
        break;
    case U8X8_MSG_BYTE_START_TRANSFER:
        n = 0;
        break;
    case U8X8_MSG_BYTE_SEND:
        if (n + arg_int <= sizeof(buf)) {
            memcpy(&buf[n], arg_ptr, arg_int);
            n += arg_int;
        }
        break;
    case U8X8_MSG_BYTE_END_TRANSFER:
        i2c_master_transmit(dev_oled, buf, n, 50);   // sin OLED: se ignora el error
        break;
    default:
        return 0;
    }
    return 1;
}

static uint8_t u8x8_gpio_delay_idf(u8x8_t *u8x8, uint8_t msg, uint8_t arg_int, void *arg_ptr)
{
    switch (msg) {
    case U8X8_MSG_DELAY_MILLI:
        esp_rom_delay_us(1000u * arg_int);
        break;
    case U8X8_MSG_DELAY_10MICRO:
        esp_rom_delay_us(10u * arg_int);
        break;
    case U8X8_MSG_DELAY_100NANO:
        esp_rom_delay_us(1);
        break;
    default:   // no hay pines de reset / DC que manejar
        break;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* INA219                                                              */
/* ------------------------------------------------------------------ */

static int ina_escribir(uint8_t reg, uint16_t val)
{
    uint8_t tx[3] = { reg, val >> 8, val & 0xFF };
    return i2c_master_transmit(dev_ina, tx, 3, 50) == ESP_OK;
}

static int ina_leer(uint8_t reg, uint16_t *val)
{
    uint8_t rx[2];
    if (i2c_master_transmit_receive(dev_ina, &reg, 1, rx, 2, 50) != ESP_OK)
        return 0;
    *val = (uint16_t)(rx[0] << 8 | rx[1]);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Encoder                                                             */
/* ------------------------------------------------------------------ */

static void enc_isr(void *arg)
{
    static const int8_t tabla[16] = { 0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0 };
    uint8_t s = (uint8_t)(gpio_get_level(PIN_ENC_CLK) << 1 | gpio_get_level(PIN_ENC_DT));

    enc_estado = (uint8_t)((enc_estado << 2 | s) & 0x0F);
    portENTER_CRITICAL_ISR(&enc_mux);
    enc_cuenta += tabla[enc_estado];
    portEXIT_CRITICAL_ISR(&enc_mux);
}

/* ------------------------------------------------------------------ */

static void beep_fin(void *arg)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2, 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2);
}

static void pwm_init(void)
{
    const ledc_timer_config_t t_pot = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .timer_num = LEDC_TIMER_0,
        .duty_resolution = LEDC_TIMER_10_BIT, .freq_hz = PWM_HZ, .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_timer_config_t t_buz = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .timer_num = LEDC_TIMER_1,
        .duty_resolution = LEDC_TIMER_10_BIT, .freq_hz = BUZZER_HZ, .clk_cfg = LEDC_AUTO_CLK,
    };
    const int pines[3] = { PIN_CHG_PWM, PIN_DCHG_PWM, PIN_BUZZER };

    ledc_timer_config(&t_pot);
    ledc_timer_config(&t_buz);
    for (int ch = 0; ch < 3; ch++) {
        ledc_channel_config_t c = {
            .gpio_num = pines[ch], .speed_mode = LEDC_LOW_SPEED_MODE,
            .channel = (ledc_channel_t)ch, .timer_sel = ch == 2 ? LEDC_TIMER_1 : LEDC_TIMER_0,
            .duty = 0, .hpoint = 0,
        };
        ledc_channel_config(&c);
    }
}

void hw_init(void)
{
    /* Primero las salidas de potencia en bajo */
    gpio_reset_pin(PIN_CHG_PWM);
    gpio_reset_pin(PIN_DCHG_PWM);
    gpio_set_direction(PIN_CHG_PWM, GPIO_MODE_OUTPUT);
    gpio_set_direction(PIN_DCHG_PWM, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_CHG_PWM, 0);
    gpio_set_level(PIN_DCHG_PWM, 0);
    pwm_init();

    const esp_timer_create_args_t bt = { .callback = beep_fin, .name = "beep" };
    esp_timer_create(&bt, &beep_timer);

    /* Encoder y pulsador */
    const gpio_config_t enc = {
        .pin_bit_mask = 1ULL << PIN_ENC_CLK | 1ULL << PIN_ENC_DT,
        .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE, .intr_type = GPIO_INTR_ANYEDGE,
    };
    const gpio_config_t sw = {
        .pin_bit_mask = 1ULL << PIN_ENC_SW,
        .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE, .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&enc);
    gpio_config(&sw);
    gpio_install_isr_service(0);
    gpio_isr_handler_add(PIN_ENC_CLK, enc_isr, NULL);
    gpio_isr_handler_add(PIN_ENC_DT, enc_isr, NULL);

    /* ADC del termistor */
    const adc_oneshot_unit_init_cfg_t ucfg = { .unit_id = ADC_UNIT_1 };
    const adc_oneshot_chan_cfg_t ccfg = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    adc_oneshot_new_unit(&ucfg, &adc);
    adc_oneshot_config_channel(adc, ADC_CHANNEL_0, &ccfg);
    const adc_cali_curve_fitting_config_t cal = {
        .unit_id = ADC_UNIT_1, .chan = ADC_CHANNEL_0,
        .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_curve_fitting(&cal, &adc_cali) != ESP_OK)
        adc_cali = NULL;

    /* I2C */
    const i2c_master_bus_config_t bcfg = {
        .i2c_port = I2C_NUM_0, .sda_io_num = PIN_I2C_SDA, .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_new_master_bus(&bcfg, &bus);
    i2c_device_config_t dcfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = OLED_ADDR, .scl_speed_hz = I2C_HZ,
    };
    i2c_master_bus_add_device(bus, &dcfg, &dev_oled);
    dcfg.device_address = INA_ADDR;
    i2c_master_bus_add_device(bus, &dcfg, &dev_ina);

    ina_ok = ina_escribir(INA_REG_CONFIG, INA_CONFIG);
    if (!ina_ok)
        hw_log("ERROR: INA219 no responde\r\n");

    /* OLED */
    u8g2_Setup_ssd1306_i2c_128x64_noname_f(&u8g2, U8G2_R0, u8x8_byte_idf, u8x8_gpio_delay_idf);
    u8g2_SetI2CAddress(&u8g2, OLED_ADDR << 1);
    u8g2_InitDisplay(&u8g2);
    u8g2_SetPowerSave(&u8g2, 0);
}

uint32_t hw_millis(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void hw_esperar_ciclo(uint32_t ms)
{
    static TickType_t ultimo;
    if (ultimo == 0)
        ultimo = xTaskGetTickCount();
    vTaskDelayUntil(&ultimo, pdMS_TO_TICKS(ms));
}

void hw_log(const char *s)
{
    fputs(s, stdout);
    fflush(stdout);
}

void hw_beep(uint32_t ms)
{
    esp_timer_stop(beep_timer);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2, PWM_MAX / 2);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_2);
    esp_timer_start_once(beep_timer, (uint64_t)ms * 1000);
}

void hw_salida(salida_t s, int duty)
{
    int chg = s == SAL_CARGA ? duty : 0;
    int dch = s == SAL_DESCARGA ? duty : 0;

    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, (uint32_t)limitar(chg, 0, PWM_MAX));
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, (uint32_t)limitar(dch, 0, PWM_MAX));
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
}

int hw_ina_ok(void)
{
    return ina_ok;
}

static float leer_temp(void)
{
    int raw, mv, suma = 0;

    for (int k = 0; k < 4; k++) {
        if (adc_oneshot_read(adc, ADC_CHANNEL_0, &raw) != ESP_OK)
            return TEMP_SIN_NTC;
        if (!adc_cali || adc_cali_raw_to_voltage(adc_cali, raw, &mv) != ESP_OK)
            mv = raw * ADC_VREF_MV / 4095;
        suma += mv;
    }
    mv = suma / 4;
    if (mv > ADC_VREF_MV - 100 || mv < 50)   // abierto o en corto: sin termistor
        return TEMP_SIN_NTC;

    float r = NTC_R_FIJA * mv / (float)(ADC_VREF_MV - mv);
    return 1.0f / (1.0f / 298.15f + logf(r / NTC_R0) / NTC_BETA) - 273.15f;
}

evento_t hw_leer(bat_medicion_t *b)
{
    static int sw_antes = 1;
    uint16_t bus_raw, shunt_raw;
    evento_t ev = EV_NINGUNO;
    int sw, n;

    /* Mediciones */
    ina_ok = ina_leer(INA_REG_BUS, &bus_raw) && ina_leer(INA_REG_SHUNT, &shunt_raw);
    if (ina_ok) {
        b->v = (bus_raw >> 3) * 0.004f;
        /* la corriente circula en un solo sentido en cada modo: se usa el modulo */
        b->i = fabsf((int16_t)shunt_raw * 0.00001f / INA_SHUNT_OHM);
    }
    b->temp = leer_temp();

    /* Pulsador (activo bajo); el periodo del ciclo hace de antirrebote */
    sw = gpio_get_level(PIN_ENC_SW);
    if (sw_antes && !sw)
        ev = EV_PULSADO;
    sw_antes = sw;
    if (ev != EV_NINGUNO)
        return ev;

    /* Encoder */
    portENTER_CRITICAL(&enc_mux);
    n = enc_cuenta;
    if (n >= ENC_PASOS) {
        enc_cuenta -= ENC_PASOS;
        ev = EV_ABAJO;
    } else if (n <= -ENC_PASOS) {
        enc_cuenta += ENC_PASOS;
        ev = EV_ARRIBA;
    }
    portEXIT_CRITICAL(&enc_mux);
    return ev;
}

u8g2_t *hw_pantalla(void)
{
    return &u8g2;
}
