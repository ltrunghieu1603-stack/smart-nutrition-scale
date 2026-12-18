#ifndef __WIFI_MANAGER_H__
#define __WIFI_MANAGER_H__

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Khoi tao NVS + Netif + Event Loop + Wi-Fi STA (dung chung cho ESP-NOW, Web Server, MQTT)
// Tu dong bat bit NET_WIFI_CONNECTED_BIT trong g_net_events khi co IP.
esp_err_t wifi_manager_init(void);

bool wifi_manager_is_connecting(void);

#ifdef __cplusplus
}
#endif

#endif // __WIFI_MANAGER_H__
