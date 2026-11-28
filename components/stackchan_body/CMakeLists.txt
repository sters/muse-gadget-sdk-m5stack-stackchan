idf_component_register(
    SRCS "stackchan_body.c" "stackchan_proto.c" "stackchan_camera.c"
    INCLUDE_DIRS "include" "integration"
    PRIV_REQUIRES esp_driver_uart esp_driver_i2c esp_timer vfs
    REQUIRES mbedtls
)
