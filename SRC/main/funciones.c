#include "funciones.h"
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

static void select(cargador_t *c, int cant){
    if (c->evento == EV_ABAJO) c->sel = (c->sel + 1) % cant;
    if (c->evento == EV_ARRIBA) c->sel = (c->sel + cant - 1) % cant;
}


void leer_entradas(cargador_t *c){
    uint32_t antes = c->ahora_ms;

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
    select(c, 2);
    if (c->evento != EV_PULSADO)
        return EST_MENU;
    c->carga = (c->sel == 0);
    return c->carga ? EST_MODO_CARGA : EST_MODO_DESCARGA;
}

estado_t f_modo(cargador_t *c){ // Menu de seleccion de modo: Start / Config / Cancel
    select(c, 3);
    if (c->evento != EV_PULSADO) 
        return c->carga ? EST_MODO_CARGA : EST_MODO_DESCARGA;
    switch (c->sel){
    case 0: // Start
        c->bat.mah = c->bat.seg = 0.0f;
        c->fin = 0;
        // TODO: salida enable
        return c->carga ? EST_CARGA : EST_DESCARGA;
    case 1: // Config
        return EST_CONFIG;
    default: // Cancel
        return EST_MENU;
    }
}

estado_t f_config(cargador_t *c){}

estado_t f_proceso(cargador_t *c){}

estado_t f_idle(cargador_t *c){
    if(c->bat.temp >= TEMP_OK){
        return EST_IDLE;
    }
    // TODO: salida enable
    return c->carga ? EST_CARGA : EST_DESCARGA;
}
