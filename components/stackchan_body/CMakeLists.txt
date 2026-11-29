idf_component_register(
    SRCS "stackchan_body.c" "stackchan_proto.c" "stackchan_camera.c" "stackchan_sd.c" "stackchan_help.c"
         "stackchan_audio.c"
    INCLUDE_DIRS "include" "integration"
    PRIV_REQUIRES esp_driver_uart esp_driver_i2c esp_driver_gpio esp_timer vfs fatfs minimp3
    REQUIRES mbedtls
    EMBED_FILES "sounds/camera_shutter.ogg"
)
