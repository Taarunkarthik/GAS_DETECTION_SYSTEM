#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <math.h>

#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "dht11.h"
#include "fire_config.h"
#include "fire_system.h"

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAILED_BIT BIT1
#define HTTP_BODY_CAPACITY 320

static const char *TAG = "fire-system";
static const char *WIFI_TAG = "fire-wifi";
static EventGroupHandle_t s_wifi_events;
static adc_oneshot_unit_handle_t s_adc1;
static int s_wifi_retry_count;
static bool s_sntp_started;
static float s_temperature_cache = NAN;
static float s_humidity_cache = NAN;
static bool s_dht_cache_valid;
static bool s_last_smoke_read_ok;

static esp_err_t init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    return err;
}

static esp_err_t init_outputs(void)
{
    const gpio_config_t output_config = {
        .pin_bit_mask = (1ULL << FIRE_RED_LED_GPIO) |
                        (1ULL << FIRE_GREEN_LED_GPIO) |
                        (1ULL << FIRE_BUZZER_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&output_config), TAG, "Could not configure alert outputs");
    ESP_RETURN_ON_ERROR(gpio_set_level(FIRE_GREEN_LED_GPIO, 1), TAG, "Could not set green LED");
    ESP_RETURN_ON_ERROR(gpio_set_level(FIRE_RED_LED_GPIO, 0), TAG, "Could not set red LED");
    ESP_RETURN_ON_ERROR(gpio_set_level(FIRE_BUZZER_GPIO, 0), TAG, "Could not set buzzer");
    return ESP_OK;
}

static esp_err_t init_smoke_adc(void)
{
    const adc_oneshot_unit_init_cfg_t unit_config = {
        .unit_id = FIRE_MQ2_ADC_UNIT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&unit_config, &s_adc1), TAG, "Could not create ADC1 unit");

    const adc_oneshot_chan_cfg_t channel_config = {
        .bitwidth = ADC_BITWIDTH_DEFAULT,
        .atten = ADC_ATTEN_DB_11,
    };
    return adc_oneshot_config_channel(s_adc1, FIRE_MQ2_ADC_CHANNEL, &channel_config);
}

static bool read_smoke_average_raw(int *average_raw)
{
    int total = 0;
    for (int sample = 0; sample < FIRE_SMOKE_SAMPLE_COUNT; ++sample) {
        int raw = 0;
        if (adc_oneshot_read(s_adc1, FIRE_MQ2_ADC_CHANNEL, &raw) != ESP_OK) {
            return false;
        }
        total += raw;
        if (sample + 1 < FIRE_SMOKE_SAMPLE_COUNT) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    *average_raw = total / FIRE_SMOKE_SAMPLE_COUNT;
    return true;
}

float readTemperatureData(void)
{
    return s_dht_cache_valid ? s_temperature_cache : NAN;
}

float readHumidityData(void)
{
    return s_dht_cache_valid ? s_humidity_cache : NAN;
}

static void refresh_dht_cache(void)
{
    int temperature_c = 0;
    int humidity_percent = 0;
    const esp_err_t err = dht11_read(FIRE_DHT_GPIO, &temperature_c, &humidity_percent);
    s_dht_cache_valid = err == ESP_OK;
    if (s_dht_cache_valid) {
        s_temperature_cache = (float)temperature_c;
        s_humidity_cache = (float)humidity_percent;
    } else {
        s_temperature_cache = NAN;
        s_humidity_cache = NAN;
        ESP_LOGW(TAG, "DHT11 read failed: %s", esp_err_to_name(err));
    }
}

int readAverageSmokeLevel(void)
{
    int average_raw = 0;
    s_last_smoke_read_ok = read_smoke_average_raw(&average_raw);
    if (!s_last_smoke_read_ok) {
        ESP_LOGE(TAG, "MQ-2 ADC read failed");
        return 0;
    }
    return average_raw;
}

int evaluateFireCondition(float temperature_c, int smoke_raw)
{
    if ((isfinite(temperature_c) && temperature_c >= FIRE_TEMP_CRITICAL_C) ||
        (s_last_smoke_read_ok && smoke_raw >= FIRE_SMOKE_CRITICAL_RAW)) {
        return FIRE_STATE_FIRE;
    }

    if (!isfinite(temperature_c) || !s_last_smoke_read_ok ||
        temperature_c >= FIRE_TEMP_WARNING_C || smoke_raw >= FIRE_SMOKE_WARNING_RAW) {
        return FIRE_STATE_WARNING;
    }
    return FIRE_STATE_SAFE;
}

static void set_alarm_outputs(fire_state_t state)
{
    if (state == FIRE_STATE_FIRE) {
        gpio_set_level(FIRE_GREEN_LED_GPIO, 0);
        for (int pulse = 0; pulse < 4; ++pulse) {
            gpio_set_level(FIRE_RED_LED_GPIO, 1);
            gpio_set_level(FIRE_BUZZER_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(150));
            gpio_set_level(FIRE_RED_LED_GPIO, 0);
            gpio_set_level(FIRE_BUZZER_GPIO, 0);
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        gpio_set_level(FIRE_RED_LED_GPIO, 1);
        return;
    }

    if (state == FIRE_STATE_WARNING) {
        gpio_set_level(FIRE_GREEN_LED_GPIO, 0);
        gpio_set_level(FIRE_RED_LED_GPIO, 1);
        gpio_set_level(FIRE_BUZZER_GPIO, 1);
        vTaskDelay(pdMS_TO_TICKS(200));
        gpio_set_level(FIRE_BUZZER_GPIO, 0);
        return;
    }

    gpio_set_level(FIRE_GREEN_LED_GPIO, 1);
    gpio_set_level(FIRE_RED_LED_GPIO, 0);
    gpio_set_level(FIRE_BUZZER_GPIO, 0);
}

static void log_reading(const fire_reading_t *reading, fire_state_t state)
{
    const char *state_name = state == FIRE_STATE_FIRE ? "CRITICAL FIRE ALERT" :
                             state == FIRE_STATE_WARNING ? "WARNING" : "NORMAL - safe environment";
    if (reading->temperature_ok && reading->humidity_ok) {
        ESP_LOGI(TAG, "Temp: %d C | Humidity: %d %% | Smoke ADC: %d | Status: %s",
                 (int)reading->temperature_c, (int)reading->humidity_percent,
                 reading->smoke_raw, state_name);
    } else {
        ESP_LOGW(TAG, "DHT11 unavailable | Smoke ADC: %d | Status: %s",
                 reading->smoke_raw, state_name);
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_LOGI(WIFI_TAG, "Connecting to configured 2.4 GHz Wi-Fi");
        esp_wifi_connect();
        return;
    }

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = (const wifi_event_sta_disconnected_t *)event_data;
        xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT);
        if (s_wifi_retry_count < FIRE_WIFI_MAX_RETRIES) {
            ++s_wifi_retry_count;
            ESP_LOGW(WIFI_TAG, "Disconnected (reason %d); retry %d/%d",
                     event->reason, s_wifi_retry_count, FIRE_WIFI_MAX_RETRIES);
            esp_wifi_connect();
        } else {
            ESP_LOGE(WIFI_TAG, "Wi-Fi retries exhausted; will retry in 10 seconds");
            xEventGroupSetBits(s_wifi_events, WIFI_FAILED_BIT);
        }
        return;
    }

    if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)event_data;
        s_wifi_retry_count = 0;
        xEventGroupClearBits(s_wifi_events, WIFI_FAILED_BIT);
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
        ESP_LOGI(WIFI_TAG, "Connected. ESP32 IP: " IPSTR, IP2STR(&event->ip_info.ip));
    }
}

void connectToWiFi(void)
{
    const size_t ssid_length = strlen(CONFIG_FIRE_WIFI_SSID);
    const size_t password_length = strlen(CONFIG_FIRE_WIFI_PASSWORD);
    if (ssid_length == 0 || ssid_length > 32 || password_length > 63) {
        ESP_LOGE(WIFI_TAG, "Set a valid SSID and password in idf.py menuconfig first");
        return;
    }

    s_wifi_events = xEventGroupCreate();
    if (s_wifi_events == NULL) {
        ESP_LOGE(WIFI_TAG, "Could not allocate Wi-Fi event group");
        return;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    const wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_config));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL));

    wifi_config_t wifi_config = {0};
    memcpy(wifi_config.sta.ssid, CONFIG_FIRE_WIFI_SSID, ssid_length);
    memcpy(wifi_config.sta.password, CONFIG_FIRE_WIFI_PASSWORD, password_length);
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;

    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

void initFireSystem(void)
{
    ESP_ERROR_CHECK(init_outputs());
    ESP_ERROR_CHECK(init_smoke_adc());
    ESP_LOGI(TAG, "SMART FIRE DETECTION & ALERT SYSTEM (ESP-IDF C)");
    ESP_LOGI(TAG, "MQ-2 readings are raw ADC values (0-4095), not ppm");
    ESP_LOGI(TAG, "Smoke thresholds: warning %d, critical %d ADC",
             FIRE_SMOKE_WARNING_RAW, FIRE_SMOKE_CRITICAL_RAW);
}

static bool url_uses_https(void)
{
    return strncmp(CONFIG_FIRE_API_URL, "https://", 8) == 0;
}

static bool system_time_is_valid(void)
{
    time_t now = 0;
    time(&now);
    return now > (time_t)1704067200; /* 2024-01-01 UTC */
}

static void start_sntp_if_needed(void)
{
    if (!s_sntp_started) {
        const esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        const esp_err_t err = esp_netif_sntp_init(&config);
        if (err == ESP_OK) {
            s_sntp_started = true;
            ESP_LOGI(TAG, "Started NTP time sync for HTTPS certificate checks");
        } else {
            ESP_LOGE(TAG, "Could not start NTP time sync: %s", esp_err_to_name(err));
        }
    }
}

bool sendReading(const fire_reading_t *reading, int state)
{
    if (CONFIG_FIRE_API_URL[0] == '\0' || CONFIG_FIRE_DEVICE_API_KEY[0] == '\0') {
        ESP_LOGW(TAG, "Set API URL and device key in idf.py menuconfig; skipping upload");
        return false;
    }

    char temperature_json[16];
    char humidity_json[16];
    if (reading->temperature_ok) {
        snprintf(temperature_json, sizeof(temperature_json), "%d", (int)reading->temperature_c);
    } else {
        snprintf(temperature_json, sizeof(temperature_json), "null");
    }
    if (reading->humidity_ok) {
        snprintf(humidity_json, sizeof(humidity_json), "%d", (int)reading->humidity_percent);
    } else {
        snprintf(humidity_json, sizeof(humidity_json), "null");
    }

    wifi_ap_record_t access_point = {0};
    int rssi = -120;
    if (esp_wifi_sta_get_ap_info(&access_point) == ESP_OK) {
        rssi = access_point.rssi;
    }

    char body[HTTP_BODY_CAPACITY];
    const int body_length = snprintf(
        body, sizeof(body),
        "{\"deviceId\":\"%s\",\"temperatureC\":%s,\"humidity\":%s,\"smokeRaw\":%d,\"sensorState\":%d,\"alarmActive\":%s,\"rssi\":%d,\"uptimeMs\":%lld}",
        CONFIG_FIRE_DEVICE_ID,
        temperature_json,
        humidity_json,
        reading->smoke_raw,
        state,
        state == FIRE_STATE_FIRE ? "true" : "false",
        rssi,
        (long long)(esp_timer_get_time() / 1000));

    if (body_length < 0 || body_length >= (int)sizeof(body)) {
        ESP_LOGE(TAG, "Could not format dashboard payload");
        return false;
    }

    const bool use_https = url_uses_https();
    const esp_http_client_config_t client_config = {
        .url = CONFIG_FIRE_API_URL,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 8000,
        .buffer_size = 512,
        .buffer_size_tx = 512,
        .crt_bundle_attach = use_https ? esp_crt_bundle_attach : NULL,
    };
    esp_http_client_handle_t client = esp_http_client_init(&client_config);
    if (client == NULL) {
        ESP_LOGE(TAG, "Could not create HTTP client");
        return false;
    }

    esp_err_t err = esp_http_client_set_header(client, "Content-Type", "application/json");
    if (err == ESP_OK) {
        err = esp_http_client_set_header(client, "X-Device-Key", CONFIG_FIRE_DEVICE_API_KEY);
    }
    if (err == ESP_OK) {
        err = esp_http_client_set_post_field(client, body, body_length);
    }
    if (err == ESP_OK) {
        err = esp_http_client_perform(client);
    }

    bool delivered = false;
    if (err == ESP_OK) {
        const int status_code = esp_http_client_get_status_code(client);
        if (status_code >= 200 && status_code < 300) {
            ESP_LOGI(TAG, "Dashboard update sent (HTTP %d)", status_code);
            delivered = true;
        } else {
            ESP_LOGE(TAG, "Dashboard update rejected (HTTP %d); check device key and backend", status_code);
        }
    } else {
        ESP_LOGE(TAG, "Dashboard request failed: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    return delivered;
}

void triggerSystemAlerts(float temperature_c, float humidity_percent, int smoke_raw, int state)
{
    const fire_reading_t reading = {
        .temperature_c = temperature_c,
        .humidity_percent = humidity_percent,
        .smoke_raw = smoke_raw,
        .temperature_ok = isfinite(temperature_c),
        .humidity_ok = isfinite(humidity_percent),
        .smoke_ok = s_last_smoke_read_ok,
    };
    const fire_state_t fire_state = (fire_state_t)state;
    log_reading(&reading, fire_state);
    set_alarm_outputs(fire_state);
}

static void monitor_task(void *arg)
{
    (void)arg;
    int64_t last_wifi_retry_us = 0;

    while (true) {
        const int64_t now_us = esp_timer_get_time();
        if (s_wifi_events != NULL &&
            (xEventGroupGetBits(s_wifi_events) & WIFI_FAILED_BIT) != 0 &&
            now_us - last_wifi_retry_us >= (int64_t)FIRE_WIFI_RETRY_INTERVAL_MS * 1000) {
            xEventGroupClearBits(s_wifi_events, WIFI_FAILED_BIT);
            s_wifi_retry_count = 0;
            last_wifi_retry_us = now_us;
            ESP_LOGW(WIFI_TAG, "Retrying Wi-Fi connection");
            esp_wifi_connect();
        }

        refresh_dht_cache();
        fire_reading_t reading = {0};
        reading.temperature_c = readTemperatureData();
        reading.humidity_percent = readHumidityData();
        reading.temperature_ok = isfinite(reading.temperature_c);
        reading.humidity_ok = isfinite(reading.humidity_percent);
        reading.smoke_raw = readAverageSmokeLevel();
        reading.smoke_ok = s_last_smoke_read_ok;

        const int state = evaluateFireCondition(reading.temperature_c, reading.smoke_raw);
        triggerSystemAlerts(reading.temperature_c, reading.humidity_percent, reading.smoke_raw, state);

        if (s_wifi_events != NULL &&
            (xEventGroupGetBits(s_wifi_events) & WIFI_CONNECTED_BIT) != 0) {
            if (url_uses_https()) {
                start_sntp_if_needed();
                if (!system_time_is_valid()) {
                    ESP_LOGW(TAG, "Waiting for network time before verified HTTPS upload");
                    vTaskDelay(pdMS_TO_TICKS(FIRE_SENSOR_INTERVAL_MS));
                    continue;
                }
            }
            sendReading(&reading, state);
        }

        vTaskDelay(pdMS_TO_TICKS(FIRE_SENSOR_INTERVAL_MS));
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(init_nvs());
    initFireSystem();
    connectToWiFi();
    const BaseType_t task_result = xTaskCreate(monitor_task, "fire_monitor", 8192, NULL, 5, NULL);
    if (task_result != pdPASS) {
        ESP_LOGE(TAG, "Could not create sensor monitor task");
        set_alarm_outputs(FIRE_STATE_WARNING);
    }
}
