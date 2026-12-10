idf_component_register(
    SRCS
        "main.c"
        "cam_camera.c"
        "cam_tinyml.c"
        "cam_coreiot.c"
        "cam_wifi.c"
        "cam_espnow.c"
        "cam_http.c"
    INCLUDE_DIRS "." "../include"
)
