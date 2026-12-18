#ifndef __WEB_SERVER_H__
#define __WEB_SERVER_H__

#include <stdbool.h>

// Task FreeRTOS: cho Wi-Fi ket noi (event group) -> khoi dong HTTP server
//   GET /          : Trang dashboard (polling /sensors)
//   GET /sensors   : JSON can + mon an + dinh duong + trang thai
//   GET /tare      : Yeu cau tru bi
//   GET /lcd       : Bat/tat LCD (?on=1 | ?on=0, khong tham so = dao trang thai)
void web_server_task(void *pvParameters);

bool web_server_is_running(void);

#endif // __WEB_SERVER_H__
