#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "esp_wifi.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_gatts_api.h"
#include "esp_gatt_common_api.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *tag = "esp32sniffer"; // defined for logs with ESP_LOG


// ----------------- BLE management variables -----------------
static uint16_t service_handle = 0; 
static uint16_t char_handle = 0;
static esp_gatt_srvc_id_t service_id = {
    .is_primary = true,
    .id = {
        .uuid = {
            .len = ESP_UUID_LEN_16,
            .uuid = {.uuid16 = 0xffe0},
        },
        .inst_id = 0,
    },
};

static esp_gatt_char_prop_t char_prop = ESP_GATT_CHAR_PROP_BIT_READ | ESP_GATT_CHAR_PROP_BIT_NOTIFY;
static esp_attr_value_t scan_char_val = {
    .attr_max_len = 512,
    .attr_len = 0,
    .attr_value = NULL
};

static esp_gatt_if_t gatts_if_global = 0;
static uint16_t conn_id = 0;
static bool is_connected = false;

static void gap_event(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {}

static void notify_scan_data() {
    if (!is_connected) return;
    esp_ble_gatts_send_indicate(gatts_if_global, conn_id, char_handle, scan_char_val.attr_len, scan_char_val.attr_value, false);
}

static void gatts_event(esp_gatts_cb_event_t event,
                        esp_gatt_if_t gatts_if,
                        esp_ble_gatts_cb_param_t *param)
{
    switch (event)
    {
    case ESP_GATTS_REG_EVT:
        esp_ble_gatts_create_service(gatts_if, &service_id, 10);
        gatts_if_global = gatts_if;
        break;
    case ESP_GATTS_CREATE_EVT:
        service_handle = param->create.service_handle;
        esp_ble_gatts_add_char(service_handle,
                               &(esp_bt_uuid_t){.len = ESP_UUID_LEN_16, .uuid = {.uuid16 = 0xffe1}},
                               ESP_GATT_PERM_READ,
                               char_prop,
                               &scan_char_val,
                               NULL);
        esp_ble_gatts_start_service(service_handle);
        break;
    case ESP_GATTS_ADD_CHAR_EVT:
        char_handle = param->add_char.attr_handle;
        break;
    case ESP_GATTS_CONNECT_EVT:
        conn_id = param->connect.conn_id;
        is_connected = true;
        break;
    case ESP_GATTS_DISCONNECT_EVT:
        is_connected = false;
        esp_ble_gap_start_advertising(&(esp_ble_adv_params_t){
            .adv_int_min = 0x20,
            .adv_int_max = 0x40,
            .adv_type = ADV_TYPE_IND,
            .own_addr_type = BLE_ADDR_TYPE_PUBLIC,
            .channel_map = ADV_CHNL_ALL,
            .adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY,
        });
        break;
    default:
        break;
    }
}

static void run_scan(void)
{
    wifi_scan_config_t config = {
        .ssid = 0,
        .bssid = 0,
        .channel = 0,
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time = {.active = {.min = 100, .max = 300}}
    };

    esp_wifi_scan_start(&config, true);

    uint16_t ap_count = 0;
    esp_wifi_scan_get_ap_num(&ap_count);

    if (ap_count == 0) {
        scan_char_val.attr_len = 0;
        return;
    }

    wifi_ap_record_t *list = malloc(sizeof(wifi_ap_record_t) * ap_count);
    esp_wifi_scan_get_ap_records(&ap_count, list);

    uint8_t *buf = malloc(512);
    uint16_t p = 0;

    for (int i = 0; i < ap_count; i++) {
        int len = strlen((char *)list[i].ssid);
        if (p + len + 2 > 512)
            break;
        buf[p++] = len;
        memcpy(buf + p, list[i].ssid, len);
        p += len;
        ESP_LOGI(tag, "ssid: %s rssi: %d", list[i].ssid, list[i].rssi);
    }

    scan_char_val.attr_len = p;
    scan_char_val.attr_value = buf;

    free(list);

    notify_scan_data();

    free(buf);
}

void scan_task(void *arg)
{
    while (1)
    {
        run_scan();
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bt_controller_init(&bt_cfg));
    ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_BLE));

    ESP_ERROR_CHECK(esp_bluedroid_init());
    ESP_ERROR_CHECK(esp_bluedroid_enable());

    ESP_ERROR_CHECK(esp_ble_gap_register_callback(gap_event));
    ESP_ERROR_CHECK(esp_ble_gatts_register_callback(gatts_event));
    ESP_ERROR_CHECK(esp_ble_gatts_app_register(0));

    esp_ble_gap_set_device_name("esp32sniffer");
    esp_ble_gap_start_advertising(&(esp_ble_adv_params_t){
        .adv_int_min = 0x20,
        .adv_int_max = 0x40,
        .adv_type = ADV_TYPE_IND,
        .own_addr_type = BLE_ADDR_TYPE_PUBLIC,
        .channel_map = ADV_CHNL_ALL,
        .adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY,
    });

    xTaskCreate(scan_task, "scan_task", 4096, NULL, 5, NULL);
}