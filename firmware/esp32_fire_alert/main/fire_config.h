#ifndef EMBERWATCH_FIRE_CONFIG_H
#define EMBERWATCH_FIRE_CONFIG_H

#include <stdbool.h>

#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"

#define FIRE_DHT_GPIO GPIO_NUM_4
#define FIRE_MQ2_ADC_UNIT ADC_UNIT_1
#define FIRE_MQ2_ADC_CHANNEL ADC_CHANNEL_6 /* GPIO 34 on the original ESP32 */
#define FIRE_RED_LED_GPIO GPIO_NUM_18
#define FIRE_GREEN_LED_GPIO GPIO_NUM_19
#define FIRE_BUZZER_GPIO GPIO_NUM_26

#define FIRE_TEMP_WARNING_C 30
#define FIRE_TEMP_CRITICAL_C 35
#define FIRE_SMOKE_WARNING_RAW 400
#define FIRE_SMOKE_CRITICAL_RAW 500

#define FIRE_SMOKE_SAMPLE_COUNT 5
#define FIRE_SENSOR_INTERVAL_MS 2500
#define FIRE_WIFI_RETRY_INTERVAL_MS 10000
#define FIRE_WIFI_MAX_RETRIES 8

typedef enum {
    FIRE_STATE_SAFE = 0,
    FIRE_STATE_WARNING = 1,
    FIRE_STATE_FIRE = 2
} fire_state_t;

typedef struct {
    float temperature_c;
    float humidity_percent;
    int smoke_raw;
    bool temperature_ok;
    bool humidity_ok;
    bool smoke_ok;
} fire_reading_t;

#endif
