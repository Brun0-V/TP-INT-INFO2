/*
 * Simulacion "firmware-in-the-loop" del Cargador Universal.
 *
 * Se compila el firmware REAL (main.c, funciones.c, pantallas.c y u8g2) en la
 * PC y se reemplaza solo hardware.c por este archivo, que implementa la misma
 * interfaz (hardware.h) pero contra un modelo del circuito:
 *
 *   - Buck promediado (modo continuo y discontinuo), con el retardo de apagado
 *     del P-MOS medido en la simulacion SPICE (carga.cir): ~7.4 us.
 *   - Descarga sobre R5 = 1 ohm conmutada por el IRLZ44N.
 *   - Celda 18650 de 3000 mAh: OCV(SOC) tipica de Li-Ion + R interna.
 *   - Modelo termico de primer orden de la celda (con NTC simulado).
 *   - INA219: cuantizacion de 4 mV (bus) y 10 uV (shunt).
 *
 * El usuario se simula con una lista de eventos del encoder por escenario.
 * Se guardan un CSV con la evolucion y capturas del OLED (buffer real de u8g2).
 *
 * Uso: ./sim_cargador <escenario> <carpeta_salida>   (la carpeta debe existir)
 *   escenarios: carga | descarga | temperatura | desconexion
 */

#include "hardware.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void app_main(void);

/* ---- Circuito (PCB/Board.kicad_sch) ---- */
#define VCC        20.0     // trigger USB-C PD
#define L_H        100e-6
#define TS         (1.0 / 20000.0)
#define T_OFF_RET  7.4e-6   // retardo de apagado del P-MOS (SPICE)
#define VD         0.35     // caida de los 1N5822 a ~1 A
#define R_SERIE    (0.06 + 0.10 + 0.02)   // bobina + shunt + fusible
#define R_DESC     (1.0 + 0.10 + 0.02 + 0.02)  // R5 + shunt + fusible + Rds(on)

/* ---- Celda 18650 ---- */
#define CAP_MAH    3000.0
#define R_INT      0.07
#define C_TERM     45.0     // J/K  (~45 g de celda)
#define R_TERM     25.0     // K/W  hacia el ambiente

static const double ocv_tabla[][2] = {
    {0.00, 3.00}, {0.05, 3.30}, {0.10, 3.45}, {0.20, 3.55}, {0.30, 3.62}, {0.40, 3.68},
    {0.50, 3.74}, {0.60, 3.82}, {0.70, 3.90}, {0.80, 3.98}, {0.90, 4.08}, {1.00, 4.20},
};

typedef struct { double t; evento_t ev; } accion_t;

static struct {
    const char *nombre;
    double soc0;
    const accion_t *acciones;
    double t_amb_alta;   // instante en que sube la temperatura ambiente (s), <0 nada
    double t_quitar;     // instante en que se desconecta la bateria (s), <0 nada
    double t_max;        // fin de la simulacion (s)
} esc;

static const accion_t acc_carga[] = {
    {2.0, EV_PULSADO},            // Menu: Carga
    {2.5, EV_ABAJO},              // Modo de carga: Config
    {2.8, EV_PULSADO},
    {3.2, EV_ABAJO}, {3.5, EV_ABAJO},  // fila Corriente
    {3.8, EV_PULSADO},            // editar
    {4.0, EV_ABAJO}, {4.2, EV_ABAJO}, {4.4, EV_ABAJO}, {4.6, EV_ABAJO}, {4.8, EV_ABAJO},
    {5.0, EV_ABAJO}, {5.2, EV_ABAJO}, {5.4, EV_ABAJO}, {5.6, EV_ABAJO}, {5.8, EV_ABAJO}, // 1.0 -> 2.0 A
    {6.2, EV_PULSADO},            // fin de edicion
    {6.6, EV_ABAJO},              // OK
    {7.0, EV_PULSADO},
    {7.4, EV_ARRIBA},             // Inicio
    {7.8, EV_PULSADO},
    {-1, EV_NINGUNO}};
static const accion_t acc_descarga[] = {
    {2.0, EV_ABAJO},              // Menu: Descarga
    {2.5, EV_PULSADO},
    {3.0, EV_ABAJO},              // Modo: Config
    {3.5, EV_PULSADO},
    {4.0, EV_ABAJO}, {4.3, EV_ABAJO},  // fila Corriente
    {4.6, EV_PULSADO},            // editar
    {5.0, EV_ABAJO}, {5.3, EV_ABAJO}, {5.6, EV_ABAJO}, {5.9, EV_ABAJO}, {6.2, EV_ABAJO}, // 0.5 -> 1.0 A
    {6.6, EV_PULSADO},            // fin de edicion
    {7.0, EV_ABAJO},              // OK
    {7.4, EV_PULSADO},
    {8.0, EV_ARRIBA},             // Inicio
    {8.4, EV_PULSADO},
    {-1, EV_NINGUNO}};

/* ---- Estado de la planta ---- */
static double t_s;          // tiempo simulado
static double soc, temp_c = 25.0, t_amb = 25.0;
static int conectada = 1;
static salida_t salida = SAL_APAGADO;
static int duty;
static double v_med, i_med;  // lo que "ve" el INA219
static int ultimo_ev;
static u8g2_t u8g2;
static FILE *csv;
static const char *dir;
static double t_fin = -1;
static int capturas;

/* Capturas programadas del OLED: tiempo (s) y nombre. Las de evento se agregan solas. */
static struct { double t; char nombre[40]; int hecha; } cap[32];
static int ncap;

static void programar_captura(double t, const char *nombre)
{
    if (ncap < 32) {
        cap[ncap].t = t;
        snprintf(cap[ncap].nombre, sizeof(cap[ncap].nombre), "%s", nombre);
        cap[ncap].hecha = 0;
        ncap++;
    }
}

static double ocv(double s)
{
    int n = sizeof(ocv_tabla) / sizeof(ocv_tabla[0]);
    if (s <= 0) return ocv_tabla[0][1];
    if (s >= 1) return ocv_tabla[n - 1][1];
    for (int k = 1; k < n; k++)
        if (s <= ocv_tabla[k][0]) {
            double a = (s - ocv_tabla[k - 1][0]) / (ocv_tabla[k][0] - ocv_tabla[k - 1][0]);
            return ocv_tabla[k - 1][1] + a * (ocv_tabla[k][1] - ocv_tabla[k - 1][1]);
        }
    return ocv_tabla[n - 1][1];
}

/* Corriente promedio que entrega el buck a una celda de tension 'vb' (OCV) */
static double corriente_buck(double d, double vb)
{
    if (d <= 0) return 0;
    double deff = fmin(1.0, d + T_OFF_RET / TS);
    double r = R_SERIE + R_INT;
    /* modo continuo: Vo = D*Vin - (1-D)*Vd */
    double i_ccm = (deff * VCC - (1 - deff) * VD - VD - vb) / r;
    if (i_ccm <= 0) return 0;
    /* modo discontinuo: punto fijo de I = D^2 Ts Vin (Vin-Vo) / (2 L Vo) */
    double i = i_ccm;
    for (int k = 0; k < 60; k++) {
        double vo = vb + VD + i * r;
        double i_dcm = deff * deff * TS * VCC * (VCC - vo) / (2 * L_H * (vo + VD));
        i = 0.5 * i + 0.5 * fmin(i_ccm, i_dcm);
    }
    return fmax(0, i);
}

static void planta(double dt)
{
    double d = duty / (double)PWM_MAX;
    double vb = ocv(soc), i = 0;

    if (t_s >= esc.t_quitar && esc.t_quitar >= 0)
        conectada = 0;
    if (esc.t_amb_alta >= 0)
        t_amb = (t_s >= esc.t_amb_alta && t_s < esc.t_amb_alta + 1200) ? 75.0 : 25.0;

    if (!conectada) {
        /* sin bateria: la salida del buck sube hacia VCC con cualquier duty > 0 */
        v_med = salida == SAL_CARGA && d > 0 ? fmin(VCC, fmin(1.0, d + T_OFF_RET / TS) * VCC * 1.3) : 0;
        i_med = 0;
        return;
    }
    if (salida == SAL_CARGA) {
        i = corriente_buck(d, vb);                 // positiva = carga
        v_med = vb + i * (R_INT + 0.02 + 0.10);    // V en BAT+
    } else if (salida == SAL_DESCARGA) {
        i = -d * vb / (R_DESC + R_INT);            // promedio de los pulsos
        v_med = vb + i * (R_INT + 0.02 + 0.10);
    } else {
        v_med = vb;
    }
    soc += i * dt / 3.6 / CAP_MAH;
    temp_c += dt * (i * i * R_INT + (salida == SAL_DESCARGA ? 0 : 0) - (temp_c - t_amb) / R_TERM) / C_TERM;
    /* Cuantizacion del INA219 */
    v_med = floor(v_med / 0.004) * 0.004;
    i_med = round(fabs(i) * 0.1 / 1e-5) * 1e-5 / 0.1;
}

/* ---- Captura del OLED a PBM (buffer de u8g2, 128x64, por paginas) ---- */
static void captura(const char *nombre)
{
    char ruta[256];
    uint8_t *buf = u8g2_GetBufferPtr(&u8g2);
    snprintf(ruta, sizeof(ruta), "%s/oled_%02d_%s.pbm", dir, capturas++, nombre);
    FILE *f = fopen(ruta, "w");
    if (!f) return;
    fprintf(f, "P1\n128 64\n");
    for (int y = 0; y < 64; y++) {
        for (int x = 0; x < 128; x++)
            fprintf(f, "%d ", (buf[(y / 8) * 128 + x] >> (y % 8)) & 1);
        fprintf(f, "\n");
    }
    fclose(f);
}

static uint8_t byte_cb(u8x8_t *u, uint8_t msg, uint8_t a, void *p) { return 1; }
static uint8_t gpio_cb(u8x8_t *u, uint8_t msg, uint8_t a, void *p) { return 1; }

/* ---- Interfaz de hardware.h ---- */

void hw_init(void)
{
    u8g2_Setup_ssd1306_i2c_128x64_noname_f(&u8g2, U8G2_R0, byte_cb, gpio_cb);
    u8g2_InitDisplay(&u8g2);
    v_med = ocv(soc);
}

uint32_t hw_millis(void)
{
    /* f_init dibuja en un bucle hasta que pasa INIT_MS: cada llamada avanza 20 ms */
    if (t_s < 1.6)
        t_s += 0.02;
    return (uint32_t)(t_s * 1000.0 + 0.5);
}

void hw_esperar_ciclo(uint32_t ms)
{
    static double t_log = -1;
    const char *nombres[] = {"descarga", "carga", "apagado"};

    planta(ms / 1000.0);
    t_s += ms / 1000.0;

    if (t_s - t_log >= 1.0) {
        t_log = t_s;
        fprintf(csv, "%.2f,%.4f,%.4f,%.2f,%.2f,%d,%s,%.4f\n", t_s, v_med, i_med,
                temp_c, soc * 100, duty, nombres[salida], ocv(soc));
    }
    for (int k = 0; k < ncap; k++)
        if (!cap[k].hecha && t_s >= cap[k].t) {
            cap[k].hecha = 1;
            captura(cap[k].nombre);
        }
    if (t_s > esc.t_max || (t_fin >= 0 && t_s > t_fin + 3)) {
        if (t_fin >= 0)
            captura("resumen");
        fclose(csv);
        printf("Simulacion terminada: t=%.0f s  SOC=%.1f %%\n", t_s, soc * 100);
        exit(0);
    }
}

void hw_log(const char *s)
{
    printf("[%8.1f s] %s", t_s, s);
    if (strstr(s, "Fin: ") == s)
        t_fin = t_s;
}

void hw_beep(uint32_t ms) { (void)ms; }

evento_t hw_leer(bat_medicion_t *b)
{
    b->v = (float)v_med;
    b->i = (float)i_med;
    b->temp = (float)temp_c;
    for (int k = ultimo_ev; esc.acciones[k].t >= 0; k++)
        if (t_s >= esc.acciones[k].t) {
            ultimo_ev = k + 1;
            return esc.acciones[k].ev;
        }
    return EV_NINGUNO;
}

int hw_ina_ok(void) { return 1; }

void hw_salida(salida_t s, int d)
{
    static int en_pausa;
    salida = s;
    duty = s == SAL_APAGADO ? 0 : limitar(d, 0, PWM_MAX);
    /* captura de la pantalla de pausa por temperatura */
    if (esc.t_amb_alta >= 0 && s == SAL_APAGADO && t_fin < 0 && t_s > esc.t_amb_alta && !en_pausa) {
        en_pausa = 1;
        programar_captura(t_s + 1.0, "pausa_temp");
    }
}

u8g2_t *hw_pantalla(void) { return &u8g2; }

int main(int argc, char **argv)
{
    static const accion_t *acc[] = {acc_carga, acc_descarga};
    char ruta[256];

    if (argc < 3) {
        fprintf(stderr, "uso: %s carga|descarga|temperatura|desconexion <dir>\n", argv[0]);
        return 1;
    }
    esc.nombre = argv[1];
    dir = argv[2];
    esc.t_amb_alta = esc.t_quitar = -1;
    esc.t_max = 8 * 3600;
    esc.acciones = acc[0];
    esc.soc0 = 0.0;

    programar_captura(0.8, "inicio");
    programar_captura(1.9, "menu");
    if (!strcmp(esc.nombre, "descarga")) {
        esc.soc0 = 1.0;
        esc.acciones = acc[1];
        programar_captura(3.2, "modo_descarga");
        programar_captura(5.4, "config_editando");
        programar_captura(1800, "descargando");
    } else {
        programar_captura(6.1, "config_carga");
        programar_captura(7.6, "modo_carga");
        programar_captura(1800, "cargando_cc");
        programar_captura(2 * 3600 + 600, "cargando_cv");
    }
    if (!strcmp(esc.nombre, "temperatura"))
        esc.t_amb_alta = 1500;     // a los 25 min el ambiente sube a 75 C (20 min)
    if (!strcmp(esc.nombre, "desconexion"))
        esc.soc0 = 0.4, esc.t_quitar = 1200, esc.t_max = 1300;
    soc = esc.soc0;

    snprintf(ruta, sizeof(ruta), "%s/evolucion.csv", dir);
    csv = fopen(ruta, "w");
    if (!csv) { perror(ruta); return 1; }
    fprintf(csv, "t_s,v,i,temp,soc,duty,salida,ocv\n");

    app_main();   // el main.c real del firmware
    return 0;
}
