#ifndef __GATEWAY_CLIENT_H__
#define __GATEWAY_CLIENT_H__

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// Task FreeRTOS: cho Wi-Fi ket noi/ket noi lai -> gui du lieu can & mon an
// qua trung gian Laptop IoT Gateway (POST /api/scale/event) de Gateway day len CoreIOT.
void gateway_client_task(void *pvParameters);

// Cap nhat IP & Port cua Laptop Gateway (tu dong luu NVS va day goi tin ngay lap tuc)
void gateway_client_set_target(const char *ip, uint16_t port);
void gateway_client_get_target(char *ip_buf, size_t ip_len, uint16_t *port_out);

// Yeu cau gui du lieu sang Gateway ngay lap tuc (vd sau khi tare hoac reconnect Wi-Fi)
void gateway_client_trigger_push(void);

bool     gateway_client_is_online(void);
uint32_t gateway_client_get_push_count(void);

#endif // __GATEWAY_CLIENT_H__
