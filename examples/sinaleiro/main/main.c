/*
 * SPDX-FileCopyrightText: 2026 Matheus C. S. Azevedo
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

/*
 * Exemplo do esp_aas_core: o AAS de um semáforo (sinaleiro), exposto via OPC UA.
 *
 * Mostra o uso completo da biblioteca com um ativo diferente do medidor de energia do TCC:
 *   1. carrega o modelo AAS (JSON V3 embutido no firmware);
 *   2. lê a configuração do próprio AAS (tempos de cada luz em Configuration/Timing) e
 *      permite que um cliente OPC UA altere esses tempos com o semáforo em funcionamento;
 *   3. sobe o servidor OPC UA montado a partir do modelo;
 *   4. atualiza o submodelo Status a cada mudança de luz, de forma atômica (lock/unlock),
 *      e mostra a luz no LED RGB da placa e/ou em LEDs comuns (GPIOs no menuconfig).
 *
 * Nenhuma linha da biblioteca é específica deste ativo: trocar o JSON troca o AAS.
 * Cliente: UaExpert ou qualquer cliente OPC UA em opc.tcp://<ip da placa>:4840.
 */

#include <string.h>
#include "aas_core.h"
#include "driver/gpio.h"
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "led_strip.h"
#include "nvs_flash.h"

static const char *TAG = "sinaleiro";

/* Modelo AAS embutido pelo EMBED_TXTFILES (main/CMakeLists.txt) */
extern const char modelo_json_inicio[] asm("_binary_sinaleiro_aas_json_start");
extern const char modelo_json_fim[] asm("_binary_sinaleiro_aas_json_end");

/* ------------------------------------------------------------------------------------------
 * Wi-Fi (o mínimo para ter um IP; credenciais no menuconfig → Exemplo sinaleiro)
 * ---------------------------------------------------------------------------------------- */

#define WIFI_CONECTADO BIT0
static EventGroupHandle_t s_eventos_wifi;
static char s_ip[16];

static void ao_evento_wifi(void *arg, esp_event_base_t base, int32_t id, void *dados)
{
    if (base == WIFI_EVENT && (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED)) {
        esp_wifi_connect(); /* tenta de novo indefinidamente */
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = dados;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        xEventGroupSetBits(s_eventos_wifi, WIFI_CONECTADO);
    }
}

static void conectar_wifi(void)
{
    s_eventos_wifi = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, ao_evento_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, ao_evento_wifi, NULL));
    wifi_config_t cfg = {0};
    strlcpy((char *)cfg.sta.ssid, CONFIG_SINALEIRO_WIFI_SSID, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, CONFIG_SINALEIRO_WIFI_PASSWORD, sizeof(cfg.sta.password));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "Conectando ao Wi-Fi...");
    xEventGroupWaitBits(s_eventos_wifi, WIFI_CONECTADO, pdFALSE, pdTRUE, portMAX_DELAY);
    ESP_LOGI(TAG, "IP: %s", s_ip);
}

/* ------------------------------------------------------------------------------------------
 * Semáforo
 * ---------------------------------------------------------------------------------------- */

typedef enum { LUZ_VERMELHO, LUZ_VERDE, LUZ_AMARELO, NUM_LUZES } luz_t;

static const char *const NOME_LUZ[NUM_LUZES] = {"Red", "Green", "Yellow"};
static const int GPIO_LUZ[NUM_LUZES] = {CONFIG_SINALEIRO_GPIO_VERMELHO, CONFIG_SINALEIRO_GPIO_VERDE,
                                        CONFIG_SINALEIRO_GPIO_AMARELO};

/* Handles resolvidos uma vez no boot: no laço não há busca de texto no modelo */
static struct {
    aas_prop_t *luz_atual, *lampada[NUM_LUZES], *ciclos, *tempo_no_estado, *uptime;
    aas_prop_t *duracao[NUM_LUZES];
} p;

static const char *const CAMINHO_DURACAO[NUM_LUZES] = {
    "Configuration/Timing/RedDuration",
    "Configuration/Timing/GreenDuration",
    "Configuration/Timing/YellowDuration",
};
#define DURACAO_MIN_S 1
#define DURACAO_MAX_S 3600

/* Cor de cada luz no LED RGB (brilho reduzido: o WS2812 no máximo ofusca) */
static const uint8_t COR_RGB[NUM_LUZES][3] = {{40, 0, 0}, {0, 40, 0}, {40, 18, 0}};
static led_strip_handle_t s_led_rgb;

static void configurar_leds(void)
{
    if (CONFIG_SINALEIRO_GPIO_RGB >= 0) {
        led_strip_config_t fita = {.strip_gpio_num = CONFIG_SINALEIRO_GPIO_RGB, .max_leds = 1};
        led_strip_rmt_config_t rmt = {.resolution_hz = 10 * 1000 * 1000};
        if (led_strip_new_rmt_device(&fita, &rmt, &s_led_rgb) == ESP_OK) {
            led_strip_clear(s_led_rgb);
        } else {
            ESP_LOGW(TAG, "LED RGB no GPIO %d indisponível", CONFIG_SINALEIRO_GPIO_RGB);
            s_led_rgb = NULL;
        }
    }
    for (int k = 0; k < NUM_LUZES; k++) {
        if (GPIO_LUZ[k] >= 0) {
            gpio_reset_pin(GPIO_LUZ[k]);
            gpio_set_direction(GPIO_LUZ[k], GPIO_MODE_OUTPUT);
            gpio_set_level(GPIO_LUZ[k], 0);
        }
    }
}

static esp_err_t resolver_handles(aas_model_t *model)
{
    p.luz_atual = aas_prop_find(model, "Status/CurrentLight");
    p.lampada[LUZ_VERMELHO] = aas_prop_find(model, "Status/Lamps/Red");
    p.lampada[LUZ_VERDE] = aas_prop_find(model, "Status/Lamps/Green");
    p.lampada[LUZ_AMARELO] = aas_prop_find(model, "Status/Lamps/Yellow");
    p.ciclos = aas_prop_find(model, "Status/CycleCount");
    p.tempo_no_estado = aas_prop_find(model, "Status/TimeInState");
    p.uptime = aas_prop_find(model, "Status/Uptime");
    for (int k = 0; k < NUM_LUZES; k++) {
        p.duracao[k] = aas_prop_find(model, CAMINHO_DURACAO[k]);
    }
    for (size_t k = 0; k < sizeof(p) / sizeof(aas_prop_t *); k++) {
        if (((aas_prop_t **)&p)[k] == NULL) {
            ESP_LOGE(TAG, "Modelo sem uma das propriedades de Status/Configuration");
            return ESP_ERR_NOT_FOUND;
        }
    }
    return ESP_OK;
}

/* Tempo de cada luz, lido do AAS (Configuration/Timing) a cada mudança de luz: um novo
 * valor, vindo do JSON ou escrito por um cliente OPC UA, vale a partir da próxima vez. */
static int ler_duracao_s(luz_t luz)
{
    int64_t s = 0;
    if (aas_prop_get_int(p.duracao[luz], &s) != ESP_OK || s < DURACAO_MIN_S || s > DURACAO_MAX_S) {
        ESP_LOGW(TAG, "%s fora da faixa: usando 3 s", CAMINHO_DURACAO[luz]);
        return 3;
    }
    return (int)s;
}

/* Validação das escritas remotas: o cliente recebe BadOutOfRange fora de 1 a 3600 s */
static esp_err_t ao_escrever_duracao(aas_prop_t *prop, void *ctx)
{
    int64_t s = 0;
    aas_prop_get_int(prop, &s);
    if (s < DURACAO_MIN_S || s > DURACAO_MAX_S) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGI(TAG, "%s = %lld s (escrito via OPC UA)", (const char *)ctx, (long long)s);
    return ESP_OK;
}

/* Publica a nova luz: todas as propriedades mudam juntas para o cliente OPC UA */
static void mudar_luz(aas_model_t *model, luz_t luz, int64_t ciclos)
{
    aas_model_lock(model);
    aas_prop_set_string(p.luz_atual, NOME_LUZ[luz]);
    for (int k = 0; k < NUM_LUZES; k++) {
        aas_prop_set_bool(p.lampada[k], k == luz);
    }
    aas_prop_set_int(p.ciclos, ciclos);
    aas_prop_set_double(p.tempo_no_estado, 0);
    aas_model_unlock(model);

    for (int k = 0; k < NUM_LUZES; k++) {
        if (GPIO_LUZ[k] >= 0) {
            gpio_set_level(GPIO_LUZ[k], k == luz);
        }
    }
    if (s_led_rgb) {
        led_strip_set_pixel(s_led_rgb, 0, COR_RGB[luz][0], COR_RGB[luz][1], COR_RGB[luz][2]);
        led_strip_refresh(s_led_rgb);
    }
    ESP_LOGI(TAG, "%s (ciclos completos: %lld)", NOME_LUZ[luz], (long long)ciclos);
}

void app_main(void)
{
    ESP_LOGI(TAG, "esp_aas_core v%s", aas_core_version());
    esp_err_t err = nvs_flash_init(); /* o Wi-Fi usa a NVS */
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    configurar_leds();

    /* 1. Modelo AAS a partir do JSON */
    aas_model_t *model;
    ESP_ERROR_CHECK(aas_model_load_json(modelo_json_inicio, modelo_json_fim - modelo_json_inicio, &model));
    aas_model_stats_t st;
    aas_model_get_stats(model, &st);
    ESP_LOGI(TAG, "Modelo: %u submodelos, %u coleções, %u propriedades, %u bytes", st.submodels,
             st.collections, st.properties, (unsigned)st.bytes);
    ESP_ERROR_CHECK(resolver_handles(model));
    aas_set_string(model, "Nameplate/FirmwareVersion", esp_app_get_description()->version);

    /* 2. Configuração lida do próprio AAS; só os tempos aceitam escrita remota */
    for (int k = 0; k < NUM_LUZES; k++) {
        aas_prop_set_writable(p.duracao[k], true, ao_escrever_duracao, (void *)CAMINHO_DURACAO[k]);
    }
    ESP_LOGI(TAG, "Tempos (s): vermelho %d, verde %d, amarelo %d", ler_duracao_s(LUZ_VERMELHO),
             ler_duracao_s(LUZ_VERDE), ler_duracao_s(LUZ_AMARELO));

    /* 3. Servidor OPC UA montado a partir do modelo */
    conectar_wifi();
    aas_server_config_t cfg = AAS_SERVER_CONFIG_DEFAULT();
    cfg.endpoint_host = s_ip;
    cfg.application_name = "esp_aas_core - sinaleiro";
    cfg.application_uri = "urn:example:sinaleiro";
    aas_server_t *server;
    ESP_ERROR_CHECK(aas_server_start(model, &cfg, &server));
    ESP_LOGI(TAG, "Servidor OPC UA em opc.tcp://%s:%u", s_ip, cfg.port);

    /* 4. Ciclo vermelho → verde → amarelo, com Status atualizado a cada segundo */
    luz_t luz = LUZ_VERMELHO;
    int64_t ciclos = 0;
    while (true) {
        mudar_luz(model, luz, ciclos);
        int duracao_s = ler_duracao_s(luz);
        for (int s = 1; s <= duracao_s; s++) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            aas_model_lock(model);
            aas_prop_set_double(p.tempo_no_estado, s);
            aas_prop_set_int(p.uptime, esp_timer_get_time() / 1000000);
            aas_model_unlock(model);
        }
        luz = (luz + 1) % NUM_LUZES;
        if (luz == LUZ_VERMELHO) {
            ciclos++;
        }
    }
}
