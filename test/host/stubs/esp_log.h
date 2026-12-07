/* Stub de esp_log.h: imprime só se a variável de ambiente AAS_HOST_LOG estiver definida. */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#define AAS_HOST_LOG_(lvl, tag, fmt, ...) \
    do { if (getenv("AAS_HOST_LOG")) fprintf(stderr, lvl " (%s) " fmt "\n", tag, ##__VA_ARGS__); } while (0)
#define ESP_LOGE(tag, fmt, ...) AAS_HOST_LOG_("E", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) AAS_HOST_LOG_("W", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) AAS_HOST_LOG_("I", tag, fmt, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) AAS_HOST_LOG_("D", tag, fmt, ##__VA_ARGS__)
