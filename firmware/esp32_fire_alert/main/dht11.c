#include "dht11.h"

#include <stdbool.h>
#include <stdint.h>

#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

static portMUX_TYPE s_dht_mux = portMUX_INITIALIZER_UNLOCKED;

static bool wait_for_level(gpio_num_t pin, int expected_level, uint32_t timeout_us)
{
    const int64_t started_at = esp_timer_get_time();
    while (gpio_get_level(pin) != expected_level) {
        if ((uint64_t)(esp_timer_get_time() - started_at) >= timeout_us) {
            return false;
        }
        esp_rom_delay_us(1);
    }
    return true;
}

esp_err_t dht11_read(gpio_num_t data_pin, int *temperature_c, int *humidity_percent)
{
    if (temperature_c == NULL || humidity_percent == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const gpio_config_t open_drain_config = {
        .pin_bit_mask = 1ULL << data_pin,
        .mode = GPIO_MODE_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&open_drain_config);
    if (err != ESP_OK) {
        return err;
    }

    gpio_set_level(data_pin, 1);
    gpio_set_level(data_pin, 0);
    esp_rom_delay_us(18000);
    gpio_set_level(data_pin, 1);
    esp_rom_delay_us(30);
    gpio_set_direction(data_pin, GPIO_MODE_INPUT);
    gpio_set_pull_mode(data_pin, GPIO_PULLUP_ONLY);

    uint8_t frame[5] = {0};
    bool frame_ok = true;

    /* Keep the short DHT11 pulse measurements clear of task and interrupt jitter. */
    portENTER_CRITICAL(&s_dht_mux);
    frame_ok = wait_for_level(data_pin, 0, 120) && /* sensor response low */
               wait_for_level(data_pin, 1, 120) && /* sensor response high */
               wait_for_level(data_pin, 0, 120);   /* first data-bit low */

    for (int bit_index = 0; frame_ok && bit_index < 40; ++bit_index) {
        frame_ok = wait_for_level(data_pin, 1, 120);
        if (!frame_ok) {
            break;
        }

        const int64_t pulse_started_at = esp_timer_get_time();
        frame_ok = wait_for_level(data_pin, 0, 120);
        if (!frame_ok) {
            break;
        }

        const int bit_value = (esp_timer_get_time() - pulse_started_at) > 45 ? 1 : 0;
        frame[bit_index / 8] = (uint8_t)((frame[bit_index / 8] << 1) | bit_value);
    }
    portEXIT_CRITICAL(&s_dht_mux);

    if (!frame_ok) {
        return ESP_ERR_TIMEOUT;
    }

    const uint8_t checksum = (uint8_t)(frame[0] + frame[1] + frame[2] + frame[3]);
    if (checksum != frame[4]) {
        return ESP_FAIL;
    }

    *humidity_percent = (int)frame[0];
    const bool negative_temperature = (frame[2] & 0x80U) != 0U;
    *temperature_c = (int)(frame[2] & 0x7FU);
    if (negative_temperature) {
        *temperature_c = -*temperature_c;
    }
    return ESP_OK;
}
