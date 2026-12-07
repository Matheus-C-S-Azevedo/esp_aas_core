/*
 * SPDX-FileCopyrightText: 2026 Matheus C. S. Azevedo
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

/**
 * @file aas_core.h
 * @brief API pública do esp_aas_core: Asset Administration Shell (AAS) embarcado, exposto via OPC UA.
 *
 * Fluxo típico:
 *
 * @code
 * aas_model_t *model;
 * ESP_ERROR_CHECK(aas_model_load_json(json, len, &model));
 *
 * // Leitura de configuração no boot (por caminho)
 * double k_v;
 * aas_get_double(model, "TechnicalData/Calibration/VoltageFactor", &k_v);
 *
 * // Escrita periódica (por handle, resolvido uma vez)
 * aas_prop_t *v_rms = aas_prop_find(model, "OperationalData/Measurements/VoltageRMS");
 * aas_prop_t *i_rms = aas_prop_find(model, "OperationalData/Measurements/CurrentRMS");
 *
 * aas_model_lock(model);            // atualização atômica: clientes nunca veem V e I de janelas diferentes
 * aas_prop_set_double(v_rms, 127.1);
 * aas_prop_set_double(i_rms, 1.26);
 * aas_model_unlock(model);
 *
 * // Servidor OPC UA montado a partir do modelo
 * aas_server_config_t cfg = AAS_SERVER_CONFIG_DEFAULT();
 * cfg.endpoint_host = "192.168.0.42";
 * aas_server_t *server;
 * ESP_ERROR_CHECK(aas_server_start(model, &cfg, &server));
 * @endcode
 *
 * Subconjunto suportado do metamodelo AAS V3 (JSON):
 *  - AssetAdministrationShell (um por ambiente), Submodel, SubmodelElementCollection e Property;
 *  - valueType de Property: xs:string, xs:boolean, xs:int, xs:long, xs:float, xs:double,
 *    xs:date e xs:dateTime (as duas últimas tratadas como texto ISO 8601).
 * Elementos de outros tipos são ignorados com um aviso no log, sem abortar a carga.
 *
 * Concorrência: todas as funções que acessam o modelo são seguras entre tasks e núcleos.
 * O modelo tem um mutex recursivo interno; aas_model_lock()/aas_model_unlock() permitem
 * agrupar várias escritas numa única atualização atômica.
 *
 * Memória: com CONFIG_AAS_CORE_MODEL_IN_PSRAM, a árvore do modelo e as alocações do parser
 * JSON ficam na PSRAM. O texto JSON de entrada não é retido após a carga.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------------------------
 * Versão
 * ---------------------------------------------------------------------------------------- */

/**
 * @brief Retorna a versão da biblioteca esp_aas_core (ex.: "1.2.1").
 */
const char *aas_core_version(void);

/* ------------------------------------------------------------------------------------------
 * Tipos
 * ---------------------------------------------------------------------------------------- */

/** Modelo AAS carregado na memória (opaco). */
typedef struct aas_model aas_model_t;

/** Propriedade (Property) do modelo (opaco). Válido enquanto o modelo existir. */
typedef struct aas_prop aas_prop_t;

/** Servidor OPC UA que expõe um modelo (opaco). */
typedef struct aas_server aas_server_t;

/** Tipo de valor de uma Property, derivado do valueType (xs:*) do JSON. */
typedef enum {
    AAS_TYPE_STRING,    /**< xs:string */
    AAS_TYPE_BOOLEAN,   /**< xs:boolean */
    AAS_TYPE_INT,       /**< xs:int (32 bits com sinal) */
    AAS_TYPE_LONG,      /**< xs:long (64 bits com sinal) */
    AAS_TYPE_FLOAT,     /**< xs:float */
    AAS_TYPE_DOUBLE,    /**< xs:double */
    AAS_TYPE_DATE,      /**< xs:date, texto ISO 8601 (AAAA-MM-DD) */
    AAS_TYPE_DATETIME,  /**< xs:dateTime, texto ISO 8601 (AAAA-MM-DDThh:mm:ssZ) */
} aas_value_type_t;

/** Contagem de elementos e memória ocupada pelo modelo (para avaliação de recursos). */
typedef struct {
    uint16_t submodels;     /**< Número de Submodels */
    uint16_t collections;   /**< Número de SubmodelElementCollections */
    uint16_t properties;    /**< Número de Properties */
    uint16_t ignored;       /**< Elementos ignorados por não pertencerem ao subconjunto suportado */
    size_t   bytes;         /**< Bytes alocados pela árvore do modelo */
} aas_model_stats_t;

/* ------------------------------------------------------------------------------------------
 * Modelo: carga e liberação
 * ---------------------------------------------------------------------------------------- */

/**
 * @brief Carrega um ambiente AAS V3 em JSON e monta o modelo em memória.
 *
 * @param json    Texto JSON (não precisa terminar em '\0').
 * @param len     Tamanho do texto em bytes.
 * @param[out] out Modelo criado. Liberar com aas_model_free().
 *
 * @return
 *  - ESP_OK
 *  - ESP_ERR_INVALID_ARG: ponteiro nulo ou len == 0
 *  - ESP_ERR_INVALID_RESPONSE: JSON malformado ou fora da estrutura AAS V3 esperada
 *  - ESP_ERR_NO_MEM: memória insuficiente
 */
esp_err_t aas_model_load_json(const char *json, size_t len, aas_model_t **out);

/**
 * @brief Lê um arquivo (ex.: "/sdcard/aas.json") e carrega o modelo com aas_model_load_json().
 *
 * @return Os mesmos códigos de aas_model_load_json(), mais ESP_ERR_NOT_FOUND se o arquivo
 *         não existir ou não puder ser lido.
 */
esp_err_t aas_model_load_file(const char *path, aas_model_t **out);

/**
 * @brief Libera o modelo. O servidor que o expõe deve ter sido parado antes.
 */
void aas_model_free(aas_model_t *model);

/**
 * @brief Preenche estatísticas do modelo (contagem de elementos e memória ocupada).
 */
esp_err_t aas_model_get_stats(const aas_model_t *model, aas_model_stats_t *stats);

/**
 * @brief Trava o modelo para agrupar várias escritas numa atualização atômica.
 *
 * O mutex é recursivo: as funções aas_prop_set_*() podem ser chamadas dentro do bloco.
 * Manter o bloco curto: enquanto travado, o servidor OPC UA espera para responder leituras.
 */
void aas_model_lock(aas_model_t *model);

/** @brief Destrava o modelo (par de aas_model_lock()). */
void aas_model_unlock(aas_model_t *model);

/* ------------------------------------------------------------------------------------------
 * Propriedades: acesso por handle
 *
 * O caminho é a sequência de idShorts separados por '/', a partir do Submodel:
 *   "OperationalData/Measurements/VoltageRMS"
 * ---------------------------------------------------------------------------------------- */

/**
 * @brief Procura uma Property pelo caminho de idShorts.
 *
 * Resolva o handle uma vez (no boot) e reutilize-o nas escritas periódicas.
 *
 * @return O handle, ou NULL se o caminho não existir ou não terminar numa Property.
 */
aas_prop_t *aas_prop_find(aas_model_t *model, const char *path);

/** @brief Tipo de valor da Property. */
aas_value_type_t aas_prop_type(const aas_prop_t *prop);

/**
 * @brief Escreve um valor numérico de ponto flutuante.
 *
 * Aceito para AAS_TYPE_DOUBLE e AAS_TYPE_FLOAT.
 *
 * @return ESP_OK, ESP_ERR_INVALID_ARG (handle nulo) ou ESP_ERR_INVALID_STATE (tipo incompatível).
 */
esp_err_t aas_prop_set_double(aas_prop_t *prop, double value);

/**
 * @brief Escreve um valor inteiro.
 *
 * Aceito para AAS_TYPE_LONG e AAS_TYPE_INT (neste caso, o valor deve caber em 32 bits).
 *
 * @return ESP_OK, ESP_ERR_INVALID_ARG (handle nulo ou valor fora da faixa de xs:int)
 *         ou ESP_ERR_INVALID_STATE (tipo incompatível).
 */
esp_err_t aas_prop_set_int(aas_prop_t *prop, int64_t value);

/**
 * @brief Escreve um valor booleano. Aceito para AAS_TYPE_BOOLEAN.
 */
esp_err_t aas_prop_set_bool(aas_prop_t *prop, bool value);

/**
 * @brief Escreve um texto (o conteúdo é copiado).
 *
 * Aceito para AAS_TYPE_STRING, AAS_TYPE_DATE e AAS_TYPE_DATETIME. O formato ISO 8601 das
 * datas não é verificado.
 *
 * @return ESP_OK, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_STATE (tipo incompatível) ou ESP_ERR_NO_MEM.
 */
esp_err_t aas_prop_set_string(aas_prop_t *prop, const char *value);

/**
 * @brief Notificação de escrita feita por um cliente OPC UA.
 *
 * Chamada na task do servidor, com o modelo bloqueado e o novo valor já gravado (leia-o com
 * aas_prop_get_*()). Retornar algo diferente de ESP_OK rejeita a escrita: o valor anterior é
 * restaurado e o cliente recebe BadOutOfRange. Deve ser curta e não bloquear.
 */
typedef esp_err_t (*aas_write_cb_t)(aas_prop_t *prop, void *ctx);

/**
 * @brief Permite (ou proíbe) que clientes OPC UA escrevam nesta Property.
 *
 * Por padrão todas as Properties são somente leitura. Chame antes de aas_server_start():
 * o nível de acesso dos nós é definido quando o servidor os cria. O servidor só aceita
 * valores escalares do tipo OPC UA exato da Property (ver tabela de mapeamento no README);
 * qualquer outro recebe BadTypeMismatch.
 *
 * @param prop      Property.
 * @param writable  true para permitir escrita remota.
 * @param on_write  Notificação/validação após cada escrita remota (pode ser NULL).
 * @param ctx       Repassado a on_write.
 *
 * @return ESP_OK ou ESP_ERR_INVALID_ARG (handle nulo).
 */
esp_err_t aas_prop_set_writable(aas_prop_t *prop, bool writable, aas_write_cb_t on_write, void *ctx);

/** @brief Indica se a Property aceita escrita remota (false para handle nulo). */
bool aas_prop_is_writable(const aas_prop_t *prop);

/** @brief Lê um valor de ponto flutuante (AAS_TYPE_DOUBLE ou AAS_TYPE_FLOAT). */
esp_err_t aas_prop_get_double(const aas_prop_t *prop, double *out);

/** @brief Lê um valor inteiro (AAS_TYPE_LONG ou AAS_TYPE_INT). */
esp_err_t aas_prop_get_int(const aas_prop_t *prop, int64_t *out);

/** @brief Lê um valor booleano (AAS_TYPE_BOOLEAN). */
esp_err_t aas_prop_get_bool(const aas_prop_t *prop, bool *out);

/**
 * @brief Copia o texto da Property para o buffer (sempre terminado em '\0').
 *
 * Aceito para AAS_TYPE_STRING, AAS_TYPE_DATE e AAS_TYPE_DATETIME.
 *
 * @return ESP_OK, ESP_ERR_INVALID_STATE (tipo incompatível) ou ESP_ERR_INVALID_SIZE
 *         (buffer pequeno: o texto é truncado).
 */
esp_err_t aas_prop_get_string(const aas_prop_t *prop, char *buf, size_t size);

/* ------------------------------------------------------------------------------------------
 * Propriedades: atalhos por caminho (para uso ocasional, como ler configuração no boot)
 * ---------------------------------------------------------------------------------------- */

/**
 * @brief Equivale a aas_prop_get_double(aas_prop_find(model, path), out).
 *
 * @return ESP_ERR_NOT_FOUND se o caminho não existir; demais códigos como em aas_prop_get_double().
 */
esp_err_t aas_get_double(aas_model_t *model, const char *path, double *out);

/** @brief Atalho por caminho para aas_prop_set_double(). */
esp_err_t aas_set_double(aas_model_t *model, const char *path, double value);

/** @brief Atalho por caminho para aas_prop_set_int(). */
esp_err_t aas_set_int(aas_model_t *model, const char *path, int64_t value);

/** @brief Atalho por caminho para aas_prop_set_string(). */
esp_err_t aas_set_string(aas_model_t *model, const char *path, const char *value);

/* ------------------------------------------------------------------------------------------
 * Servidor OPC UA
 * ---------------------------------------------------------------------------------------- */

/** Configuração do servidor OPC UA. */
typedef struct {
    uint16_t    port;               /**< Porta TCP (padrão 4840) */
    const char *endpoint_host;      /**< IP ou nome anunciado no endpoint (ex.: "192.168.0.42"); obrigatório */
    const char *application_name;   /**< Nome da aplicação exibido pelos clientes */
    const char *application_uri;    /**< URI da aplicação (ex.: "urn:tcc:poc") */
    uint16_t    max_sessions;       /**< Sessões simultâneas */
    uint32_t    task_stack_size;    /**< Pilha da task do servidor, em bytes */
    uint8_t     task_priority;      /**< Prioridade FreeRTOS da task do servidor */
    int8_t      task_core;          /**< Núcleo da task (0 ou 1; -1 = sem afinidade) */
} aas_server_config_t;

/** Valores padrão do servidor: os mesmos validados na prova de viabilidade. */
#define AAS_SERVER_CONFIG_DEFAULT() {           \
    .port = 4840,                               \
    .endpoint_host = NULL,                      \
    .application_name = "esp_aas_core",         \
    .application_uri = "urn:esp_aas_core",      \
    .max_sessions = 4,                          \
    .task_stack_size = 24 * 1024,               \
    .task_priority = 5,                         \
    .task_core = 0,                             \
}

/**
 * @brief Monta o espaço de endereços OPC UA a partir do modelo e inicia o servidor numa task.
 *
 * Properties ficam como variáveis somente leitura cujo valor é lido do modelo a cada
 * requisição do cliente: escritas feitas com aas_prop_set_*() aparecem na próxima leitura,
 * sem cópia periódica.
 *
 * @param model     Modelo a expor. Deve permanecer válido enquanto o servidor existir.
 * @param config    Configuração (use AAS_SERVER_CONFIG_DEFAULT() como base).
 * @param[out] out  Servidor criado.
 *
 * @return ESP_OK, ESP_ERR_INVALID_ARG (endpoint_host nulo), ESP_ERR_NO_MEM ou ESP_FAIL
 *         (falha ao iniciar o open62541, ex.: porta ocupada).
 */
esp_err_t aas_server_start(aas_model_t *model, const aas_server_config_t *config, aas_server_t **out);

/**
 * @brief Para o servidor, encerra a task e libera os recursos.
 */
esp_err_t aas_server_stop(aas_server_t *server);

/**
 * @brief Menor folga já registrada na pilha da task do servidor, em bytes (para avaliação).
 */
size_t aas_server_stack_min_free(const aas_server_t *server);

#ifdef __cplusplus
}
#endif
