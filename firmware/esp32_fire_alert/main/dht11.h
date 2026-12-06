#ifndef EMBERWATCH_DHT11_H
#define EMBERWATCH_DHT11_H

#include "driver/gpio.h"
#include "esp_err.h"

/* Reads one DHT11 frame. Add an external 4.7–10 kΩ pull-up to 3.3 V if the module lacks one. */
esp_err_t dht11_read(gpio_num_t data_pin, int *temperature_c, int *humidity_percent);

#endif
