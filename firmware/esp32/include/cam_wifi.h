#ifndef CAM_WIFI_H
#define CAM_WIFI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void        cam_wifi_init_nvs(void);
void        cam_wifi_load_prefs(void);
void        cam_wifi_save_wifi_prefs(const char *ssid, const char *pass);
void        cam_wifi_save_coreiot_token(const char *token);

void        cam_wifi_init_stack(void);
void        cam_wifi_start_ap(void);
void        cam_wifi_start_sta(void);
void        cam_wifi_schedule_sta_switch(void);
void        cam_wifi_poll_loop_step(void);

const char *cam_wifi_get_ssid(void);
const char *cam_wifi_get_coreiot_token(void);
const char *cam_wifi_get_mac_str(void);
void        cam_wifi_get_ip_bytes(uint8_t out_ip[4]);
void        cam_wifi_get_ip_str(char *buf, size_t buf_len);
bool        cam_wifi_is_ap_mode(void);
bool        cam_wifi_is_sta_connected(void);
int         cam_wifi_get_rssi(void);

#endif // CAM_WIFI_H
