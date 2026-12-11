#include "funciones.h"
#include "hardware.h"
#include "pantallas.h"
#include <stdio.h>


#define QUIM_CANT 8
#define MV_MIN 500
#define MV_MAX 16000
#define MV_PASO 50
#define MA_MIN 100
#define MA_MAX 3000
#define MA_PASO 100
#define BEEP_MS 500

#define PWM_CARGA_MAX   (PWM_MAX * 95 / 100)
#define PWM_DESC_MAX    PWM_MAX
#define PASO_FINO       1
#define PASO_GRUESO     4

const quimica_t quimicas[QUIM_CANT] = {
//    Nombre     Vmin Vmax     Idesc Icarga
    {"Li-Ion",  {3000,4200},   {500,1000}},
    {"LiPo",    {3300,4200},   {500,1000}},
    {"LiFePO4", {2500,3650},   {500,1000}},
    {"SLA",     {10500,14400}, {500,1000}},
    {"AGM",     {10500,14700}, {500,1000}},
    {"Gel",     {10500,14100}, {500,1000}},
    {"NiMH",    {1000,1450},   {300,500}},
    {"NiCd",    {1000,1450},   {300,500}},
};

int limitar(int valor, int min, int max){
    return valor < min ? min : valor > max ? max : valor;
    //Si el valor es menor a min devuelve min, si es mayor a max devuelve max, sino devuelve el valor
}

static void seleccionar(cargador_t *c, int cant){
    if (c->evento == EV_ABAJO) c->sel = (c->sel + 1) % cant;
    if (c->evento == EV_ARRIBA) c->sel = (c->sel + cant - 1) % cant;
}

static void cargar_quimica(bat_config_t *cfg, int q){
    cfg->quimica = q;
    for (int k = 0; k < 2; k++){
        cfg->mv[k] = quimicas[q].mv[k];
        cfg->ma[k] = quimicas[q].ma[k];
    }
}

static estado_t estado_modo(const cargador_t *c){
    return c->carga ? EST_MODO_CARGA : EST_MODO_DESCARGA;
}

static estado_t estado_proceso(const cargador_t *c){
    return c->carga ? EST_CARGA : EST_DESCARGA;
}

static void logf_(const char *fmt, float a, float b){
    char linea[64];
    snprintf(linea, sizeof(linea), fmt, a, b);
    hw_log(linea);
}

// Apaga la salida y deja el resumen en pantalla
static void terminar(cargador_t *c, const char *motivo){
    hw_salida(SAL_APAGADO, 0);
    c->duty = 0;
    c->fin = 1;
    c->editando = 0;
    c->sel = 0;
    hw_log("Fin: ");
    hw_log(motivo);
    hw_log("\r\n");
    hw_beep(BEEP_MS);
}


void leer_entradas(cargador_t *c){
    uint32_t antes = c->ahora_ms;

    hw_esperar_ciclo(CICLO_MS);
    c->evento = hw_leer(&c->bat);
    c->ahora_ms = hw_millis();
    c->dt_ms = c->ahora_ms - antes;
}


void actualizar_pantalla(const cargador_t *c, estado_t estado){
    static const char *nombres[EST_CANT] = {
        "Init", "Menu", "Modo de Carga", "Modo de Descarga",
         "Config", "Carga", "Descarga", "Idle"
    };
    static estado_t estado_anterior = EST_CANT;
    static int marca_anterior;
    static evento_t evento_anterior = EV_NINGUNO;
    int marca = 0;
    char linea[24];
    /* La FSM procesa el evento en el ciclo siguiente al que se lee, por eso
       tambien se redibuja en el ciclo posterior a cada evento. */
    int hubo_evento = c->evento != EV_NINGUNO || evento_anterior != EV_NINGUNO;

    evento_anterior = c->evento;

    if (estado == EST_INIT){
        marca = (int)c->ahora_ms;
    } else if (estado == EST_CARGA || estado == EST_DESCARGA){
        marca = c->fin ? -1 : (int)c->bat.seg;
    } else if (estado == EST_IDLE){
        marca = (int)((c->ahora_ms-c->desde_ms)/500);
    }

    if (estado != estado_anterior){
        snprintf(linea, sizeof(linea), "> %s\r\n", nombres[estado]);
        hw_log(linea);
    } else if (!hubo_evento && marca == marca_anterior){
        return; // No hay cambios, no redibuja
    }
    if ((estado == EST_CARGA || estado == EST_DESCARGA) && !c->fin && marca != marca_anterior && marca % 10 == 0){
        logf_("  V=%.3f V  I=%.3f A", c->bat.v, c->bat.i);
        logf_("  T=%.1f C  %.0f mAh\r\n", c->bat.temp, c->bat.mah);
    }
    estado_anterior = estado;
    marca_anterior = marca;
    pantalla_dibujar(hw_pantalla(), c, estado);
}

estado_t f_init(cargador_t *c){ // Inicializa el hardware y muestra la pantalla de inicio
    *c = (cargador_t){0};
    hw_init();
    c->carga = 1;
    cargar_quimica(&c->cfg, 0);
    c->desde_ms = hw_millis();
    do{
        c->ahora_ms = hw_millis();
        pantalla_dibujar(hw_pantalla(), c, EST_INIT);
    } while ( c->ahora_ms - c->desde_ms < INIT_MS );

    return EST_MENU;
}

estado_t f_menu(cargador_t *c){ // Menu principal: Carga / Descarga
    seleccionar(c, 2);
    if (c->evento != EV_PULSADO)
        return EST_MENU;
    c->carga = (c->sel == 0);
    c->sel = 0;
    return estado_modo(c);
}

estado_t f_modo(cargador_t *c){ // Menu de seleccion de modo: Start / Config / Cancel
    seleccionar(c, 3);
    if (c->evento != EV_PULSADO)
        return estado_modo(c);
    switch (c->sel){
    case 0: // Start
        if (!hw_ina_ok() || c->bat.v * 1000.0f < MV_SIN_BAT){
            hw_log("No se detecta bateria (o falla el INA219)\r\n");
            hw_beep(BEEP_MS / 5);
            return estado_modo(c);
        }
        c->bat.mah = c->bat.seg = 0.0f;
        c->fin = 0;
        c->editando = 0;
        c->duty = 0;
        c->cond_ms = 0;
        c->sel = 0;
        logf_("Inicio: V=%.3f V  (consigna %.0f mV)\r\n", c->bat.v, (float)c->cfg.mv[c->carga]);
        return estado_proceso(c);
    case 1: // Config
        c->sel = 0;
        c->editando = 0;
        return EST_CONFIG;
    default: // Cancel
        c->sel = 0;
        return EST_MENU;
    }
}

estado_t f_config(cargador_t *c){ // Filas: Quimica / Tension / Corriente / OK
    int k = c->carga;
    int d = (c->evento == EV_ABAJO) - (c->evento == EV_ARRIBA);

    if (!c->editando){
        seleccionar(c, 4);
        if (c->evento == EV_PULSADO){
            if (c->sel == 3){
                c->sel = 1; // vuelve con "Config" seleccionado
                return estado_modo(c);
            }
            c->editando = 1;
        }
        return EST_CONFIG;
    }

    switch (c->sel){
    case 0:
        if (d) cargar_quimica(&c->cfg, (c->cfg.quimica + d + QUIM_CANT) % QUIM_CANT);
        break;
    case 1:
        c->cfg.mv[k] = limitar(c->cfg.mv[k] + d * MV_PASO, MV_MIN, MV_MAX);
        break;
    case 2:
        c->cfg.ma[k] = limitar(c->cfg.ma[k] + d * MA_PASO, MA_MIN, MA_MAX);
        break;
    }
    if (c->evento == EV_PULSADO)
        c->editando = 0;
    return EST_CONFIG;
}

// Sostiene la condicion de fin durante FIN_MS antes de terminar
static int condicion_fin(cargador_t *c, int cumple){
    if (!cumple){
        c->cond_ms = 0;
        return 0;
    }
    if (!c->cond_ms)
        c->cond_ms = c->ahora_ms;
    return c->ahora_ms - c->cond_ms >= FIN_MS;
}

/*
 * Carga CC/CV: se ajusta el PWM del buck para no superar ni la corriente ni la
 * tension configuradas. Por debajo de la tension de corte se precarga a I/10.
 * Termina cuando esta en CV y la corriente cae por debajo de I/10.
 */
static void controlar_carga(cargador_t *c){
    float v = c->bat.v, i = c->bat.i;
    float vset = c->cfg.mv[1] / 1000.0f;
    float iset = c->cfg.ma[1] / 1000.0f;
    float ifin = iset / 10.0f;

    if (v > vset + MV_SOBRE / 1000.0f){
        terminar(c, "sobretension (bateria desconectada?)");
        return;
    }
    if (v * 1000.0f < c->cfg.mv[0])
        iset = ifin; // precarga de bateria muy descargada

    if (i > iset * 1.5f + 0.2f)
        c->duty /= 2; // sobrecorriente: bajada fuerte
    else if (i > iset || v > vset)
        c->duty -= (i > iset * 1.1f || v > vset + 0.02f) ? PASO_GRUESO : PASO_FINO;
    else
        c->duty += (i < iset * 0.9f && v < vset - 0.02f) ? PASO_GRUESO : PASO_FINO;
    c->duty = limitar(c->duty, 0, PWM_CARGA_MAX);
    hw_salida(SAL_CARGA, c->duty);

    if (condicion_fin(c, v * 1000.0f >= c->cfg.mv[1] - MV_MARGEN_CV && i < ifin))
        terminar(c, "carga completa");
}

// Descarga a corriente constante hasta la tension de corte
static void controlar_descarga(cargador_t *c){
    float v = c->bat.v, i = c->bat.i;
    float iset = c->cfg.ma[0] / 1000.0f;

    if (i > iset)
        c->duty -= i > iset * 1.1f ? PASO_GRUESO : PASO_FINO;
    else
        c->duty += i < iset * 0.9f ? PASO_GRUESO : PASO_FINO;
    c->duty = limitar(c->duty, 0, PWM_DESC_MAX);
    hw_salida(SAL_DESCARGA, c->duty);

    if (condicion_fin(c, v * 1000.0f < c->cfg.mv[0]))
        terminar(c, "descarga completa");
}

estado_t f_proceso(cargador_t *c){ // Carga / Descarga
    float dt = c->dt_ms / 1000.0f;

    if (c->fin){ // resumen: OK vuelve al modo
        if (c->evento == EV_PULSADO){
            c->fin = 0;
            c->sel = 0;
            return estado_modo(c);
        }
        return estado_proceso(c);
    }

    // Dialogo "Detener?"
    if (c->editando){
        seleccionar(c, 2);
        if (c->evento == EV_PULSADO){
            c->editando = 0;
            if (c->sel == 1){
                terminar(c, "detenido por el usuario");
                return estado_proceso(c);
            }
        }
    } else if (c->evento == EV_PULSADO){
        c->editando = 1;
        c->sel = 0;
    }

    // Protecciones
    if (!hw_ina_ok()){
        terminar(c, "error de lectura del INA219");
        return estado_proceso(c);
    }
    if (c->bat.temp > MAX_TEMP){
        hw_salida(SAL_APAGADO, 0);
        c->duty = 0;
        c->cond_ms = 0;
        c->editando = 0;
        c->desde_ms = c->ahora_ms;
        hw_beep(BEEP_MS);
        return EST_IDLE;
    }
    if (c->bat.seg > MAX_SEG){
        terminar(c, "tiempo maximo");
        return estado_proceso(c);
    }

    c->bat.seg += dt;
    c->bat.mah += c->bat.i * dt / 3.6f; // A*s -> mAh

    if (c->carga)
        controlar_carga(c);
    else
        controlar_descarga(c);
    return estado_proceso(c);
}

estado_t f_idle(cargador_t *c){
    if (!hw_ina_ok() || c->bat.temp >= TEMP_OK){
        return EST_IDLE;
    }
    c->duty = 0; // el lazo vuelve a arrancar desde cero
    c->cond_ms = 0;
    return estado_proceso(c);
}
