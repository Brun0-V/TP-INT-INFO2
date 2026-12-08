idf_component_register(
    SRCS "main.c" "funciones.c" "pantallas.c" "hardware.c"
    INCLUDE_DIRS "."
    REQUIRES u8g2 esp_driver_i2c esp_driver_ledc esp_driver_gpio esp_adc esp_timer
)
