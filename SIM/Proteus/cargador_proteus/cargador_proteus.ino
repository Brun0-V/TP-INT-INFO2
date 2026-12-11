/*
 * Cargador Universal de Baterias - version para simular en Proteus
 *
 * Compilar con la placa "ESP32-C3 SuperMini (TEP Proteus)" (TEP Boards for Proteus)
 * y exportar el .hex (Sketch > Export Compiled Binary). En Proteus, U1 > Program File.
 *
 * main.c, funciones.c/h y pantallas.c/h son copias sin cambios de SRC/main.
 * Solo cambia la capa de hardware: hardware.h y hardware_proteus.cpp.
 */

extern "C" void app_main(void);

void setup()
{
    app_main();   // la FSM del firmware: no vuelve nunca
}

void loop()
{
}
