# This file was automatically generated for projects
# without default 'CMakeLists.txt' file.

if(ESSOS_SETUP_BUILD)
    set(app_sources
        "${CMAKE_SOURCE_DIR}/src/setup/setup_main.c"
        "${CMAKE_SOURCE_DIR}/src/setup/setup_state.c"
        "${CMAKE_SOURCE_DIR}/src/os_display.c"
        "${CMAKE_SOURCE_DIR}/src/os_ota.c"
    )
    set(app_requires driver esp_driver_i2c esp_timer littlefs esp_hw_support
        app_update esp_http_client esp_wifi esp_event esp_netif nvs_flash mbedtls)
else()
    FILE(GLOB_RECURSE app_sources ${CMAKE_SOURCE_DIR}/src/*.c)
    list(FILTER app_sources EXCLUDE REGEX "/setup/")
    set(app_requires esp_wifi nvs_flash esp_event esp_netif esp_http_client
        esp_http_server esp_timer mbedtls driver littlefs)
endif()

idf_component_register(SRCS ${app_sources} INCLUDE_DIRS "." "jpeg" REQUIRES ${app_requires})

