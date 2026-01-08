/**
 * @file main.c
 * @brief ESP32-S3 ThingsBoard OTA via MQTT over SIM7600E LTE
 * 
 * This application implements Over-The-Air (OTA) firmware updates
 * using ThingsBoard IoT platform via MQTT protocol over cellular (LTE)
 * connection using SIM7600E module.
 */

#include <stdio.h>
#include <string.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "esp_system.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include "esp_flash_partitions.h"
#include "esp_partition.h"

// SIM7600E component headers
#include "sim7600e.h"
#include "sim7600e_gsm.h"
#include "sim7600e_tcp.h"

static const char *TAG = "TB_OTA";

// ThingsBoard configuration - update with your settings
#define THINGSBOARD_HOST        "thingsboard.cloud"     // or your ThingsBoard server
#define THINGSBOARD_MQTT_PORT   1883                    // MQTT port (1883 or 8883 for SSL)
#define THINGSBOARD_TOKEN       "YOUR_DEVICE_TOKEN"     // Device access token

// Firmware version
#define FIRMWARE_VERSION        "1.0.0"
#define FIRMWARE_TITLE          "esp32s3-thingsboard-ota"

// Event bits for state machine
#define MODEM_READY_BIT         BIT0
#define NETWORK_CONNECTED_BIT   BIT1
#define MQTT_CONNECTED_BIT      BIT2
#define OTA_IN_PROGRESS_BIT     BIT3

static EventGroupHandle_t s_event_group;

/**
 * @brief Initialize Non-Volatile Storage
 */
static esp_err_t init_nvs(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    return ret;
}

/**
 * @brief Initialize and power on SIM7600E modem
 */
static esp_err_t init_modem(void)
{
    ESP_LOGI(TAG, "Initializing SIM7600E modem...");
    
    // Get default configuration
    sim7600e_config_t config = sim7600e_get_default_config();
    
    // Initialize the modem
    esp_err_t ret = sim7600e_init(&config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize SIM7600E: %s", esp_err_to_name(ret));
        return ret;
    }
    
    // Power on the modem
    ret = sim7600e_power_on();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to power on SIM7600E: %s", esp_err_to_name(ret));
        return ret;
    }
    
    // Get module info
    char imei[20] = {0};
    ret = sim7600e_get_module_info(imei, sizeof(imei));
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Modem IMEI: %s", imei);
    }
    
    xEventGroupSetBits(s_event_group, MODEM_READY_BIT);
    ESP_LOGI(TAG, "SIM7600E modem initialized successfully");
    
    return ESP_OK;
}

/**
 * @brief Connect to cellular network
 */
static esp_err_t connect_network(void)
{
    ESP_LOGI(TAG, "Connecting to cellular network...");
    
    // Wait for network registration
    esp_err_t ret = sim7600e_gsm_wait_for_network(30000);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Network registration failed: %s", esp_err_to_name(ret));
        return ret;
    }
    
    // Enable internet connection with APN
    ret = sim7600e_gsm_enable_internet("internet");
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Internet connection failed: %s", esp_err_to_name(ret));
        return ret;
    }
    
    xEventGroupSetBits(s_event_group, NETWORK_CONNECTED_BIT);
    ESP_LOGI(TAG, "Network connected successfully");
    
    return ESP_OK;
}

/**
 * @brief Print current firmware information
 */
static void print_firmware_info(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_app_desc_t running_app_info;
    
    if (esp_ota_get_partition_description(running, &running_app_info) == ESP_OK) {
        ESP_LOGI(TAG, "========================================");
        ESP_LOGI(TAG, "Firmware Information:");
        ESP_LOGI(TAG, "  Title: %s", running_app_info.project_name);
        ESP_LOGI(TAG, "  Version: %s", running_app_info.version);
        ESP_LOGI(TAG, "  Compile Time: %s %s", running_app_info.date, running_app_info.time);
        ESP_LOGI(TAG, "  IDF Version: %s", running_app_info.idf_ver);
        ESP_LOGI(TAG, "  Running Partition: %s", running->label);
        ESP_LOGI(TAG, "========================================");
    }
    
    // Print partition info
    esp_ota_img_states_t ota_state;
    if (esp_ota_get_state_partition(running, &ota_state) == ESP_OK) {
        const char *state_str = "UNKNOWN";
        switch (ota_state) {
            case ESP_OTA_IMG_NEW:            state_str = "NEW"; break;
            case ESP_OTA_IMG_PENDING_VERIFY: state_str = "PENDING_VERIFY"; break;
            case ESP_OTA_IMG_VALID:          state_str = "VALID"; break;
            case ESP_OTA_IMG_INVALID:        state_str = "INVALID"; break;
            case ESP_OTA_IMG_ABORTED:        state_str = "ABORTED"; break;
            default: break;
        }
        ESP_LOGI(TAG, "OTA Partition State: %s", state_str);
    }
}

/**
 * @brief Mark current firmware as valid after successful boot
 */
static void validate_firmware(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state;
    
    if (esp_ota_get_state_partition(running, &ota_state) == ESP_OK) {
        if (ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
            ESP_LOGI(TAG, "Firmware pending verification, marking as valid...");
            esp_err_t ret = esp_ota_mark_app_valid_cancel_rollback();
            if (ret == ESP_OK) {
                ESP_LOGI(TAG, "Firmware marked as valid");
            } else {
                ESP_LOGE(TAG, "Failed to mark firmware as valid: %s", esp_err_to_name(ret));
            }
        }
    }
}

/**
 * @brief Main application task
 */
static void main_task(void *pvParameters)
{
    ESP_LOGI(TAG, "Main task started");
    
    // Initialize modem
    if (init_modem() != ESP_OK) {
        ESP_LOGE(TAG, "Modem initialization failed, restarting...");
        vTaskDelay(pdMS_TO_TICKS(5000));
        esp_restart();
    }
    
    // Connect to network
    if (connect_network() != ESP_OK) {
        ESP_LOGE(TAG, "Network connection failed, restarting...");
        vTaskDelay(pdMS_TO_TICKS(5000));
        esp_restart();
    }
    
    // TODO: Implement MQTT connection to ThingsBoard
    // TODO: Subscribe to firmware update topic
    // TODO: Handle OTA update commands from ThingsBoard
    // TODO: Download and apply firmware updates
    
    ESP_LOGI(TAG, "System ready. Waiting for commands...");
    
    // Main loop
    while (1) {
        // TODO: Add MQTT message handling
        // TODO: Add periodic telemetry sending
        // TODO: Add OTA status reporting
        
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    
    vTaskDelete(NULL);
}

/**
 * @brief Application entry point
 */
void app_main(void)
{
    ESP_LOGI(TAG, "ESP32-S3 ThingsBoard OTA Application");
    ESP_LOGI(TAG, "Firmware: %s v%s", FIRMWARE_TITLE, FIRMWARE_VERSION);
    
    // Print firmware information
    print_firmware_info();
    
    // Initialize NVS
    ESP_ERROR_CHECK(init_nvs());
    
    // Create default event loop
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    
    // Create event group
    s_event_group = xEventGroupCreate();
    
    // Validate firmware if needed (for rollback support)
    validate_firmware();
    
    // Create main task
    xTaskCreate(main_task, "main_task", 8192, NULL, 5, NULL);
}
