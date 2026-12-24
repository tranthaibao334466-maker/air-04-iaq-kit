# PlatformIO registers src/ as a normal component (not "main"), so the
# driver components and layered include directories are listed explicitly.
set(app_sources
    "app/main.c"
    "app/sensor_mgr.c"
    "app/lab_mgr.c"
    "app/cmd_handler.c"
    "drivers/button.c"
    "drivers/i2c_bus.c"
    "drivers/pms7003.c"
    "drivers/scd41.c"
    "drivers/ssd1306.c"
    "services/ui.c"
    "services/webserial.c"
)

idf_component_register(SRCS ${app_sources}
                       INCLUDE_DIRS "." "config" "drivers" "services" "app"
                       PRIV_REQUIRES esp_driver_i2c esp_driver_gpio esp_driver_uart esp_timer)
