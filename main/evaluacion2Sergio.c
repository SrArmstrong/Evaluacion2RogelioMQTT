#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "esp_ota_ops.h"
#include "esp_https_ota.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "protocol_examples_common.h"
#include "esp_tls.h"
#include "driver/gpio.h"
#include "cJSON.h"
#include "mqtt_client.h"
#include "dht11.h"
#include "ssd1306.h"
#include "time_sync.h"
#include "esp_crt_bundle.h"

// ==================== CERTIFICADOS EMBEBIDOS ====================
//extern const uint8_t server_root_cert_pem_start[] asm("_binary_server_root_cert_pem_start");
//extern const uint8_t server_root_cert_pem_end[]   asm("_binary_server_root_cert_pem_end");

extern const uint8_t emqxsl_ca_pem_start[] asm("_binary_emqxsl_ca_pem_start");
extern const uint8_t emqxsl_ca_pem_end[]   asm("_binary_emqxsl_ca_pem_end");

// ==================== CONFIGURACIONES GENERALES ====================
// OTA
#define WEB_SERVER_DOMAIN "esp32repoendp-app-215597987518.us-central1.run.app"
#define WEB_SERVER_URL "https://" WEB_SERVER_DOMAIN "/download_bin/evaluacion2.bin"
#define OTA_TAG "OTA_UPDATE"
#define BLINK_GPIO 2
#define BLINK_INTERVAL_MS 5000
#define OTA_CHECK_INTERVAL_MS 60000
#define FIRMWARE_VERSION "v1.1.2"

// DHT11
#define CONFIG_DHT11_PIN GPIO_NUM_4
#define CONFIG_CONNECTION_TIMEOUT 5

// MQTT
#define MQTT_URI "mqtts://l46d1e5e.ala.us-east-1.emqxsl.com:8883"
#define MQTT_USER "big-data-001"
#define MQTT_PASS "1Q2W3E4R5T6Y"
#define MQTT_CLIENT_ID "2022371061"

static const char *TAG = "MAIN_APP";
static esp_mqtt_client_handle_t mqtt_client = NULL;

// ==================== TAREA PARPADEO LED ====================
static void blink_task(void *pvParameters) {
    gpio_reset_pin(BLINK_GPIO);
    gpio_set_direction(BLINK_GPIO, GPIO_MODE_OUTPUT);
    while (1) {
        gpio_set_level(BLINK_GPIO, 1);
        ESP_LOGI(TAG, "LED ON");
        vTaskDelay(pdMS_TO_TICKS(500));
        gpio_set_level(BLINK_GPIO, 0);
        ESP_LOGI(TAG, "LED OFF");
        vTaskDelay(pdMS_TO_TICKS(BLINK_INTERVAL_MS - 500));
    }
}

// ==================== FUNCIONES OTA ====================
static esp_err_t set_custom_headers(esp_http_client_handle_t http_client) {
    esp_http_client_set_header(http_client, "X-ESP32-Version", FIRMWARE_VERSION);
    return ESP_OK;  // Igual que en la versión base
}

static esp_err_t _http_event_handler(esp_http_client_event_t *evt) {
    return ESP_OK;  // Igual que en la versión base
}

static void perform_ota_update() {
    esp_http_client_config_t config = {
        .url = WEB_SERVER_URL,
        //.cert_pem = (const char *)server_root_cert_pem_start,        
        .crt_bundle_attach = esp_crt_bundle_attach,
        .cert_pem = NULL,
        .timeout_ms = 30000,
        .event_handler = _http_event_handler,
        .user_data = NULL,
        .keep_alive_enable = true,
    };
    esp_https_ota_config_t ota_config = {
        .http_config = &config,
        .http_client_init_cb = set_custom_headers
    };

    ESP_LOGI(TAG, "Iniciando OTA desde: %s", WEB_SERVER_URL);
    ESP_LOGI(TAG, "Versión actual: %s", FIRMWARE_VERSION);

    esp_err_t ret = esp_https_ota(&ota_config);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "OTA exitosa, reiniciando...");
        esp_restart();
    } else {
        ESP_LOGE(TAG, "Error OTA: %s", esp_err_to_name(ret));
    }
}

static bool is_new_version_available(void) {
    char url[128];
    snprintf(url, sizeof(url), "https://%s/version", WEB_SERVER_DOMAIN);
    esp_http_client_config_t config = {
        .url = url,
        //.cert_pem = (const char *)server_root_cert_pem_start,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .cert_pem = NULL,
        .timeout_ms = 5000
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (esp_http_client_open(client, 0) != ESP_OK) {
        ESP_LOGE(TAG, "Error conectando a %s", url);
        esp_http_client_cleanup(client);
        return false;
    }

    int content_length = esp_http_client_fetch_headers(client);
    if (content_length < 0) {
        ESP_LOGE(TAG, "Error leyendo headers");
        esp_http_client_cleanup(client);
        return false;
    }

    char buffer[128] = {0};
    int read_len = esp_http_client_read(client, buffer, sizeof(buffer) - 1);
    esp_http_client_cleanup(client);
    if (read_len <= 0) {
        ESP_LOGE(TAG, "Error leyendo respuesta");
        return false;
    }

    ESP_LOGI(TAG, "Respuesta de versión: %s", buffer);

    cJSON *root = cJSON_Parse(buffer);
    if (!root) {
        ESP_LOGE(TAG, "Error parseando JSON");
        return false;
    }

    cJSON *ver = cJSON_GetObjectItem(root, "version");
    bool update_needed = false;
    if (cJSON_IsString(ver) && ver->valuestring != NULL) {
        if (strcmp(ver->valuestring, FIRMWARE_VERSION) != 0) {
            update_needed = true;
            ESP_LOGI(TAG, "Nueva versión disponible: %s", ver->valuestring);
        } else {
            ESP_LOGI(TAG, "Versión actualizada: %s", FIRMWARE_VERSION);
        }
    }
    cJSON_Delete(root);
    return update_needed;
}

static void ota_task(void *pvParameters) {
    // Espera inicial de 60s antes de la primera verificación
    vTaskDelay(pdMS_TO_TICKS(OTA_CHECK_INTERVAL_MS));
    
    while (1) {
        ESP_LOGI(TAG, "Verificando actualización OTA...");
        
        if (is_new_version_available()) {
            perform_ota_update();
        } else {
            ESP_LOGI(TAG, "Ya tengo la versión más reciente");
        }
        
        vTaskDelay(pdMS_TO_TICKS(OTA_CHECK_INTERVAL_MS));
    }
}

// ==================== FUNCIONES MQTT ====================
static void publish_sensor_data(int temperature, int humidity) {
    char temp_str[10];
    char hum_str[10];
    snprintf(temp_str, sizeof(temp_str), "%d", temperature);
    snprintf(hum_str, sizeof(hum_str), "%d", humidity);
    esp_mqtt_client_publish(mqtt_client, "/class/idgs11/2022371061/temp", temp_str, 0, 1, 1);
    esp_mqtt_client_publish(mqtt_client, "/class/idgs11/2022371061/hum", hum_str, 0, 1, 1);
    ESP_LOGI(TAG, "Datos publicados: temp=%d°C, hum=%d%%", temperature, humidity);
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data) {
    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "MQTT conectado");
            break;
        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGI(TAG, "MQTT desconectado");
            break;
        default:
            break;
    }
}

static void mqtt_app_start(void) {
    const esp_mqtt_client_config_t mqtt_cfg = {
        .broker = {
            .address.uri = MQTT_URI,
            .verification.certificate = (const char *)emqxsl_ca_pem_start,
        },
        .credentials = {
            .username = MQTT_USER,
            .authentication.password = MQTT_PASS,
            .client_id = MQTT_CLIENT_ID
        },
        .network = {
            .timeout_ms = 10000,
            .disable_auto_reconnect = false,
            .reconnect_timeout_ms = 5000
        }
    };
    mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(mqtt_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_mqtt_client_start(mqtt_client);
}

// ==================== APP_MAIN ==================== v1
/*
void app_main(void) {
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(example_connect());

    mqtt_app_start();

    // Inicializar DHT11 y OLED
    dht11_t dht11_sensor;
    dht11_sensor.dht11_pin = CONFIG_DHT11_PIN;
    init_ssd1306();

    uint8_t prev_temp = 0xFF;
    uint8_t prev_hum = 0xFF;

    // Tareas
    xTaskCreate(&blink_task, "blink_task", 2048, NULL, 5, NULL);
    xTaskCreate(&ota_task, "ota_task", 8192, NULL, 5, NULL);

    while (1) {
        if (!dht11_read(&dht11_sensor, CONFIG_CONNECTION_TIMEOUT)) {
            uint8_t curr_temp = (uint8_t)dht11_sensor.temperature;
            uint8_t curr_hum = (uint8_t)dht11_sensor.humidity;
            if (curr_temp != prev_temp || curr_hum != prev_hum) {
                char temp_str[20], humidity_str[25];
                ssd1306_clear();
                sprintf(temp_str, "Temp: %dC", curr_temp);
                sprintf(humidity_str, "Humidity: %d%%", curr_hum);
                ssd1306_print_str(25, 18, temp_str, false);
                ssd1306_print_str(8, 28, humidity_str, false);
                ssd1306_display();
                prev_temp = curr_temp;
                prev_hum = curr_hum;
            }
            publish_sensor_data(curr_temp, curr_hum);
        }
        vTaskDelay(2000 / portTICK_PERIOD_MS);
    }
}
*/

// ==================== APP_MAIN ==================== v2
/*
void app_main(void) {
    // Inicialización de NVS con manejo de errores
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());  // Borra la partición NVS
        ret = nvs_flash_init();             // Reintenta la inicialización
    }
    ESP_ERROR_CHECK(ret);  // Si hay otro error, se abortará aquí

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    
    // Sincronizar tiempo antes de conectar
    if (update_time_from_nvs() != ESP_OK) {
        ESP_LOGW(TAG, "Falló la sincronización de tiempo inicial");
    }
    
    ESP_ERROR_CHECK(example_connect());

    mqtt_app_start();

    // Inicializar DHT11 y OLED
    dht11_t dht11_sensor;
    dht11_sensor.dht11_pin = CONFIG_DHT11_PIN;
    init_ssd1306();

    uint8_t prev_temp = 0xFF;
    uint8_t prev_hum = 0xFF;

    // Tareas
    xTaskCreate(&blink_task, "blink_task", 2048, NULL, 5, NULL);
    xTaskCreate(&ota_task, "ota_task", 12288, NULL, 5, NULL);

    while (1) {
        if (!dht11_read(&dht11_sensor, CONFIG_CONNECTION_TIMEOUT)) {
            uint8_t curr_temp = (uint8_t)dht11_sensor.temperature;
            uint8_t curr_hum = (uint8_t)dht11_sensor.humidity;
            if (curr_temp != prev_temp || curr_hum != prev_hum) {
                char temp_str[20], humidity_str[25];
                ssd1306_clear();
                sprintf(temp_str, "Temp: %dC", curr_temp);
                sprintf(humidity_str, "Humidity: %d%%", curr_hum);
                ssd1306_print_str(25, 18, temp_str, false);
                ssd1306_print_str(8, 28, humidity_str, false);
                ssd1306_display();
                prev_temp = curr_temp;
                prev_hum = curr_hum;
            }
            publish_sensor_data(curr_temp, curr_hum);
        }
        vTaskDelay(2000 / portTICK_PERIOD_MS);
    }
}
*/

static void network_task(void *pv) {
    ESP_ERROR_CHECK(example_connect());
    mqtt_app_start();
    vTaskDelete(NULL);
}

// ==================== APP_MAIN ==================== v3
void app_main(void) {
    // Inicialización de NVS
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    // Inicializar DHT11 y OLED ANTES de conectarse a la red
    dht11_t dht11_sensor;
    dht11_sensor.dht11_pin = CONFIG_DHT11_PIN;
    init_ssd1306();

    uint8_t prev_temp = 0xFF;
    uint8_t prev_hum = 0xFF;

    // Crear tarea de parpadeo LED
    xTaskCreate(&blink_task, "blink_task", 2048, NULL, 5, NULL);

    // Iniciar OTA en segundo plano
    xTaskCreate(&ota_task, "ota_task", 12288, NULL, 5, NULL);

    // Sincronizar tiempo desde NVS si existe
    if (update_time_from_nvs() != ESP_OK) {
        ESP_LOGW(TAG, "Falló la sincronización de tiempo inicial");
    }

    // Iniciar conexión a red y MQTT en otra tarea para no bloquear la lectura de sensores
    xTaskCreate(network_task, "network_task", 8192, NULL, 5, NULL);

    // Bucle principal: leer y mostrar datos siempre
    while (1) {
        if (!dht11_read(&dht11_sensor, CONFIG_CONNECTION_TIMEOUT)) {
            uint8_t curr_temp = (uint8_t)dht11_sensor.temperature;
            uint8_t curr_hum = (uint8_t)dht11_sensor.humidity;

            if (curr_temp != prev_temp || curr_hum != prev_hum) {
                char temp_str[20], humidity_str[25];
                ssd1306_clear();
                sprintf(temp_str, "Temp: %dC", curr_temp);
                sprintf(humidity_str, "Humidity: %d%%", curr_hum);
                ssd1306_print_str(25, 18, temp_str, false);
                ssd1306_print_str(8, 28, humidity_str, false);
                ssd1306_display();
                prev_temp = curr_temp;
                prev_hum = curr_hum;
            }

            // Solo publica si MQTT está inicializado y conectado
            if (mqtt_client != NULL) {
                publish_sensor_data(curr_temp, curr_hum);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }

    // Sergio Pérez Aldavalde - IDGS11 [2022371061]
}
