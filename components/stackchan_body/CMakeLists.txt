idf_component_register(
    SRCS "stackchan_body.c" "stackchan_proto.c" "stackchan_camera.c" "stackchan_sd.c" "stackchan_help.c"
         "stackchan_audio.c" "stackchan_image.c"
    INCLUDE_DIRS "include" "integration"
    PRIV_REQUIRES esp_driver_uart esp_driver_i2c esp_driver_gpio esp_timer vfs fatfs minimp3
    REQUIRES mbedtls
    EMBED_FILES "sounds/camera_shutter.ogg"
    LDFRAGMENTS "linker.lf"
)

# The USB console's ">sc" commands (stackchan_control.inc, tools/stackchan.py).
# The SDK takes one console hook and sets it itself, so its setter is wrapped
# at link time; should the SDK rename it, the link fails on
# __real_muse_input_set_console_hook: build with -DSTACKCHAN_CONSOLE=OFF.
option(STACKCHAN_CONSOLE "Run StackChan commands from the USB console" ON)
if(STACKCHAN_CONSOLE)
    target_compile_definitions(${COMPONENT_LIB} INTERFACE STACKCHAN_CONSOLE=1)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=muse_input_set_console_hook")
endif()
