cmake_minimum_required(VERSION 3.22)

# Credenciais de Wi-Fi locais (fora do git): CONFIG_SINALEIRO_WIFI_SSID / _PASSWORD
set(SDKCONFIG_DEFAULTS "sdkconfig.defaults")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.local")
    list(APPEND SDKCONFIG_DEFAULTS "sdkconfig.local")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(sinaleiro)
