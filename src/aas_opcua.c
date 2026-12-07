/*
 * SPDX-FileCopyrightText: 2026 Matheus C. S. Azevedo
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

/*
 * Servidor OPC UA montado a partir do modelo AAS (mapeamento descrito em
 * notas/mapeamento_aas_opcua.md do TCC):
 *   AAS, Submodel, SMC -> Object (BaseObjectType); Property -> Variable (BaseDataVariableType)
 *   com valor lido do modelo a cada requisição (callback value source / "DataSource").
 *
 * O open62541 é compilado sem multithreading: toda chamada à API dele acontece na task do
 * servidor. As outras tasks só tocam no modelo, protegido pelo mutex dele.
 */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "open62541.h"
#include "sdkconfig.h"

#include "aas_internal.h"

static const char *TAG = "aas_opcua";

#define BUFFER_TCP          (16 * 1024)
#define TIMEOUT_INICIO_MS   15000
#define RELOGIO_VALIDO_US   (1577836800LL * 1000000) /* 2020-01-01T00:00:00Z */
#define SEP_METADADO        "#"   /* '#' não é válido em idShort: NodeIds de metadados nunca colidem */

struct aas_server {
    aas_model_t *model;
    aas_server_config_t cfg;
    char *endpoint_host;
    char *application_name;
    char *application_uri;
    TaskHandle_t task;
    SemaphoreHandle_t sinal;    /* "pronto" no início e "terminou" na parada */
    esp_err_t resultado_inicio;
    volatile bool rodando;
    UA_UInt16 ns;
    uint32_t nos_criados;
};

/* ------------------------------------------------------------------------------------------
 * Leitura dos valores (DataSource)
 * ---------------------------------------------------------------------------------------- */

static const UA_DataType *tipo_ua(aas_value_type_t t)
{
    switch (t) {
    case AAS_TYPE_BOOLEAN:  return &UA_TYPES[UA_TYPES_BOOLEAN];
    case AAS_TYPE_INT:      return &UA_TYPES[UA_TYPES_INT32];
    case AAS_TYPE_LONG:     return &UA_TYPES[UA_TYPES_INT64];
    case AAS_TYPE_FLOAT:    return &UA_TYPES[UA_TYPES_FLOAT];
    case AAS_TYPE_DOUBLE:   return &UA_TYPES[UA_TYPES_DOUBLE];
    case AAS_TYPE_DATETIME: return &UA_TYPES[UA_TYPES_DATETIME];
    case AAS_TYPE_STRING:
    case AAS_TYPE_DATE:
    default:                return &UA_TYPES[UA_TYPES_STRING];
    }
}

/* "AAAA-MM-DDThh:mm:ss[.fff]Z" -> DateTime do OPC UA. Sem fuso diferente de Z. */
static bool iso_para_datetime(const char *s, UA_DateTime *out)
{
    UA_DateTimeStruct ts = {0};
    int ano, mes, dia, h, min, seg, ms = 0, n = 0;
    if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d%n", &ano, &mes, &dia, &h, &min, &seg, &n) != 6) {
        return false;
    }
    if (s[n] == '.') {
        int digitos = 0;
        n++;
        while (s[n] >= '0' && s[n] <= '9') {
            if (digitos < 3) {
                ms = ms * 10 + (s[n] - '0');
                digitos++;
            }
            n++;
        }
        while (digitos++ < 3) {
            ms *= 10;
        }
    }
    if (s[n] != 'Z' && s[n] != '\0') {
        return false;
    }
    ts.year = (UA_Int16)ano;
    ts.month = (UA_UInt16)mes;
    ts.day = (UA_UInt16)dia;
    ts.hour = (UA_UInt16)h;
    ts.min = (UA_UInt16)min;
    ts.sec = (UA_UInt16)seg;
    ts.milliSec = (UA_UInt16)ms;
    *out = UA_DateTime_fromStruct(ts);
    return true;
}

static UA_StatusCode ler_propriedade(UA_Server *server, const UA_NodeId *sessionId,
                                     void *sessionContext, const UA_NodeId *nodeId,
                                     void *nodeContext, UA_Boolean includeSourceTimeStamp,
                                     const UA_NumericRange *range, UA_DataValue *dv)
{
    const aas_elem_t *e = &((aas_prop_t *)nodeContext)->elem;
    if (range != NULL) {
        dv->hasStatus = true;
        dv->status = UA_STATUSCODE_BADINDEXRANGEINVALID;
        return UA_STATUSCODE_GOOD;
    }

    UA_StatusCode rc = UA_STATUSCODE_GOOD;
    aas_model_lock(e->model);
    switch (e->type) {
    case AAS_TYPE_BOOLEAN: {
        UA_Boolean v = e->value.b;
        rc = UA_Variant_setScalarCopy(&dv->value, &v, &UA_TYPES[UA_TYPES_BOOLEAN]);
        break;
    }
    case AAS_TYPE_INT: {
        UA_Int32 v = (UA_Int32)e->value.i;
        rc = UA_Variant_setScalarCopy(&dv->value, &v, &UA_TYPES[UA_TYPES_INT32]);
        break;
    }
    case AAS_TYPE_LONG: {
        UA_Int64 v = e->value.i;
        rc = UA_Variant_setScalarCopy(&dv->value, &v, &UA_TYPES[UA_TYPES_INT64]);
        break;
    }
    case AAS_TYPE_FLOAT: {
        UA_Float v = (UA_Float)e->value.d;
        rc = UA_Variant_setScalarCopy(&dv->value, &v, &UA_TYPES[UA_TYPES_FLOAT]);
        break;
    }
    case AAS_TYPE_DOUBLE: {
        UA_Double v = e->value.d;
        rc = UA_Variant_setScalarCopy(&dv->value, &v, &UA_TYPES[UA_TYPES_DOUBLE]);
        break;
    }
    case AAS_TYPE_DATETIME: {
        UA_DateTime v;
        if (!iso_para_datetime(e->value.s, &v)) {
            aas_model_unlock(e->model);
            dv->hasStatus = true;
            dv->status = UA_STATUSCODE_BADDATAUNAVAILABLE;
            return UA_STATUSCODE_GOOD;
        }
        rc = UA_Variant_setScalarCopy(&dv->value, &v, &UA_TYPES[UA_TYPES_DATETIME]);
        break;
    }
    default: { /* xs:string, xs:date */
        UA_String v = UA_STRING(e->value.s);
        rc = UA_Variant_setScalarCopy(&dv->value, &v, &UA_TYPES[UA_TYPES_STRING]);
        break;
    }
    }
    int64_t ts = e->timestamp_us;
    aas_model_unlock(e->model);

    if (rc != UA_STATUSCODE_GOOD) {
        return rc;
    }
    dv->hasValue = true;
    /* Horários anteriores a 2020 indicam relógio ainda não sincronizado (ex.: SNTP pendente):
     * nesse caso o SourceTimestamp é omitido em vez de informar uma data errada. */
    if (includeSourceTimeStamp && ts >= RELOGIO_VALIDO_US) {
        /* Momento em que a aplicação escreveu o valor no modelo */
        dv->sourceTimestamp = UA_DATETIME_UNIX_EPOCH + ts * UA_DATETIME_USEC;
        dv->hasSourceTimestamp = true;
    }
    return UA_STATUSCODE_GOOD;
}

/* ------------------------------------------------------------------------------------------
 * Escrita pelos clientes (só nas Properties marcadas com aas_prop_set_writable)
 * ---------------------------------------------------------------------------------------- */

/* Grava o valor recebido do cliente na Property. O tipo já foi conferido. */
static esp_err_t gravar_valor(aas_prop_t *p, const UA_Variant *v)
{
    switch (p->elem.type) {
    case AAS_TYPE_BOOLEAN:  return aas_prop_set_bool(p, *(UA_Boolean *)v->data);
    case AAS_TYPE_INT:      return aas_prop_set_int(p, *(UA_Int32 *)v->data);
    case AAS_TYPE_LONG:     return aas_prop_set_int(p, *(UA_Int64 *)v->data);
    case AAS_TYPE_FLOAT:    return aas_prop_set_double(p, *(UA_Float *)v->data);
    case AAS_TYPE_DOUBLE:   return aas_prop_set_double(p, *(UA_Double *)v->data);
    case AAS_TYPE_DATETIME: {
        UA_DateTimeStruct t = UA_DateTime_toStruct(*(UA_DateTime *)v->data);
        char iso[48]; /* folga para o pior caso que o compilador considera */
        snprintf(iso, sizeof(iso), "%04d-%02u-%02uT%02u:%02u:%02u.%03uZ", t.year, t.month,
                 t.day, t.hour, t.min, t.sec, t.milliSec);
        return aas_prop_set_string(p, iso);
    }
    default: { /* xs:string, xs:date */
        const UA_String *u = (const UA_String *)v->data;
        char *txt = malloc(u->length + 1);
        if (txt == NULL) {
            return ESP_ERR_NO_MEM;
        }
        if (u->length > 0) {
            memcpy(txt, u->data, u->length);
        }
        txt[u->length] = '\0';
        esp_err_t err = (strlen(txt) == u->length) ? aas_prop_set_string(p, txt)
                                                   : ESP_ERR_INVALID_ARG; /* '\0' embutido */
        free(txt);
        return err;
    }
    }
}

static UA_StatusCode escrever_propriedade(UA_Server *server, const UA_NodeId *sessionId,
                                          void *sessionContext, const UA_NodeId *nodeId,
                                          void *nodeContext, const UA_NumericRange *range,
                                          const UA_DataValue *dv)
{
    aas_prop_t *p = (aas_prop_t *)nodeContext;
    aas_elem_t *e = &p->elem;
    if (!e->writable) {
        return UA_STATUSCODE_BADNOTWRITABLE;
    }
    if (range != NULL) {
        return UA_STATUSCODE_BADINDEXRANGEINVALID;
    }
    if (!dv->hasValue || !UA_Variant_isScalar(&dv->value) || dv->value.data == NULL ||
        dv->value.type != tipo_ua(e->type)) {
        return UA_STATUSCODE_BADTYPEMISMATCH;
    }

    /* Tudo sob o lock (recursivo): leitores nunca veem um valor que on_write vai rejeitar. */
    UA_StatusCode rc = UA_STATUSCODE_GOOD;
    aas_model_lock(e->model);
    __typeof__(e->value) anterior = e->value;
    int64_t ts_anterior = e->timestamp_us;
    char *texto_anterior = NULL;
    bool texto = (e->type == AAS_TYPE_STRING || e->type == AAS_TYPE_DATE ||
                  e->type == AAS_TYPE_DATETIME);
    if (texto && e->on_write != NULL) {
        texto_anterior = strdup(e->value.s);
        if (texto_anterior == NULL) {
            aas_model_unlock(e->model);
            return UA_STATUSCODE_BADOUTOFMEMORY;
        }
    }

    esp_err_t err = gravar_valor(p, &dv->value);
    if (err == ESP_ERR_NO_MEM) {
        rc = UA_STATUSCODE_BADOUTOFMEMORY;
    } else if (err != ESP_OK) {
        rc = UA_STATUSCODE_BADOUTOFRANGE;
    } else if (e->on_write != NULL && e->on_write(p, e->on_write_ctx) != ESP_OK) {
        if (texto) {
            aas_prop_set_string(p, texto_anterior); /* cabe no bloco atual: não falha */
        } else {
            e->value = anterior;
        }
        e->timestamp_us = ts_anterior;
        rc = UA_STATUSCODE_BADOUTOFRANGE;
    }
    aas_model_unlock(e->model);
    free(texto_anterior);

    if (rc != UA_STATUSCODE_GOOD) {
        char caminho[CONFIG_AAS_CORE_MAX_PATH_LEN];
        aas_elem_path(e, caminho, sizeof(caminho));
        ESP_LOGW(TAG, "Escrita em '%s' rejeitada: %s", caminho, UA_StatusCode_name(rc));
    }
    return rc;
}

/* ------------------------------------------------------------------------------------------
 * Criação dos nós
 * ---------------------------------------------------------------------------------------- */

static UA_StatusCode criar_objeto(aas_server_t *s, UA_Server *ua, const char *node_id,
                                  const UA_NodeId *pai, UA_NodeId ref, const char *id_short,
                                  const char *descricao, UA_NodeId *saida)
{
    UA_ObjectAttributes attr = UA_ObjectAttributes_default;
    attr.displayName = UA_LOCALIZEDTEXT("en", (char *)id_short);
    if (descricao != NULL) {
        attr.description = UA_LOCALIZEDTEXT("en", (char *)descricao);
    }
    UA_NodeId id = UA_NODEID_STRING(s->ns, (char *)node_id);
    UA_StatusCode rc = UA_Server_addObjectNode(ua, id, *pai, ref,
                                               UA_QUALIFIEDNAME(s->ns, (char *)id_short),
                                               UA_NODEID_NUMERIC(0, UA_NS0ID_BASEOBJECTTYPE),
                                               attr, NULL, saida);
    if (rc == UA_STATUSCODE_GOOD) {
        s->nos_criados++;
    } else {
        ESP_LOGE(TAG, "Objeto '%s': %s", node_id, UA_StatusCode_name(rc));
    }
    return rc;
}

/* Metadado fixo (id, globalAssetId, assetKind) como PropertyType via HasProperty. */
static UA_StatusCode criar_metadado(aas_server_t *s, UA_Server *ua, const char *dono,
                                    const UA_NodeId *pai, const char *nome, const char *valor)
{
    if (valor == NULL) {
        return UA_STATUSCODE_GOOD;
    }
    char node_id[CONFIG_AAS_CORE_MAX_PATH_LEN + 32];
    snprintf(node_id, sizeof(node_id), "%s" SEP_METADADO "%s", dono, nome);

    UA_VariableAttributes attr = UA_VariableAttributes_default;
    UA_String v = UA_STRING((char *)valor);
    UA_Variant_setScalar(&attr.value, &v, &UA_TYPES[UA_TYPES_STRING]);
    attr.dataType = UA_TYPES[UA_TYPES_STRING].typeId;
    attr.valueRank = UA_VALUERANK_SCALAR;
    attr.accessLevel = UA_ACCESSLEVELMASK_READ;
    attr.displayName = UA_LOCALIZEDTEXT("en", (char *)nome);
    UA_StatusCode rc = UA_Server_addVariableNode(ua, UA_NODEID_STRING(s->ns, node_id), *pai,
                                                 UA_NODEID_NUMERIC(0, UA_NS0ID_HASPROPERTY),
                                                 UA_QUALIFIEDNAME(s->ns, (char *)nome),
                                                 UA_NODEID_NUMERIC(0, UA_NS0ID_PROPERTYTYPE),
                                                 attr, NULL, NULL);
    if (rc == UA_STATUSCODE_GOOD) {
        s->nos_criados++;
    } else {
        ESP_LOGE(TAG, "Metadado '%s': %s", node_id, UA_StatusCode_name(rc));
    }
    return rc;
}

static UA_StatusCode criar_variavel(aas_server_t *s, UA_Server *ua, const char *node_id,
                                    const UA_NodeId *pai, aas_elem_t *e)
{
    UA_VariableAttributes attr = UA_VariableAttributes_default;
    attr.dataType = tipo_ua(e->type)->typeId;
    attr.valueRank = UA_VALUERANK_SCALAR;
    attr.accessLevel = UA_ACCESSLEVELMASK_READ;
    if (e->writable) {
        attr.accessLevel |= UA_ACCESSLEVELMASK_WRITE;
    }
    attr.userAccessLevel = attr.accessLevel;
    attr.displayName = UA_LOCALIZEDTEXT("en", e->id_short);
    if (e->description != NULL) {
        attr.description = UA_LOCALIZEDTEXT("en", e->description);
    }
    UA_CallbackValueSource fonte = {.read = ler_propriedade,
                                    .write = e->writable ? escrever_propriedade : NULL};
    UA_StatusCode rc = UA_Server_addCallbackValueSourceVariableNode(
        ua, UA_NODEID_STRING(s->ns, (char *)node_id), *pai,
        UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT), UA_QUALIFIEDNAME(s->ns, e->id_short),
        UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), attr, fonte, aas_elem_as_prop(e), NULL);
    if (rc == UA_STATUSCODE_GOOD) {
        s->nos_criados++;
    } else {
        ESP_LOGE(TAG, "Variável '%s': %s", node_id, UA_StatusCode_name(rc));
    }
    return rc;
}

static UA_StatusCode criar_filhos(aas_server_t *s, UA_Server *ua, aas_elem_t *pai_elem,
                                  const UA_NodeId *pai_no)
{
    char caminho[CONFIG_AAS_CORE_MAX_PATH_LEN];
    for (aas_elem_t *e = pai_elem->first_child; e != NULL; e = e->next) {
        if (aas_elem_path(e, caminho, sizeof(caminho)) != ESP_OK) {
            ESP_LOGE(TAG, "Caminho maior que CONFIG_AAS_CORE_MAX_PATH_LEN em '%s'", e->id_short);
            return UA_STATUSCODE_BADOUTOFRANGE;
        }
        UA_StatusCode rc;
        if (e->kind == AAS_ELEM_PROPERTY) {
            rc = criar_variavel(s, ua, caminho, pai_no, e);
        } else {
            UA_NodeId no;
            rc = criar_objeto(s, ua, caminho, pai_no, UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
                              e->id_short, e->description, &no);
            if (rc == UA_STATUSCODE_GOOD) {
                rc = criar_filhos(s, ua, e, &no);
                UA_NodeId_clear(&no);
            }
        }
        if (rc != UA_STATUSCODE_GOOD) {
            return rc;
        }
    }
    return UA_STATUSCODE_GOOD;
}

static UA_StatusCode criar_nos(aas_server_t *s, UA_Server *ua)
{
    aas_model_t *m = s->model;
    s->ns = UA_Server_addNamespace(ua, m->aas_id);

    const UA_NodeId objects = UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER);
    UA_NodeId no_aas;
    UA_StatusCode rc = criar_objeto(s, ua, m->aas_id_short, &objects,
                                    UA_NODEID_NUMERIC(0, UA_NS0ID_ORGANIZES),
                                    m->aas_id_short, NULL, &no_aas);
    if (rc != UA_STATUSCODE_GOOD) {
        return rc;
    }
    rc = criar_metadado(s, ua, m->aas_id_short, &no_aas, "Id", m->aas_id);
    if (rc == UA_STATUSCODE_GOOD) {
        rc = criar_metadado(s, ua, m->aas_id_short, &no_aas, "GlobalAssetId", m->global_asset_id);
    }
    if (rc == UA_STATUSCODE_GOOD) {
        rc = criar_metadado(s, ua, m->aas_id_short, &no_aas, "AssetKind", m->asset_kind);
    }

    for (aas_elem_t *sm = m->first_submodel; sm != NULL && rc == UA_STATUSCODE_GOOD; sm = sm->next) {
        UA_NodeId no_sm;
        rc = criar_objeto(s, ua, sm->id_short, &no_aas, UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
                          sm->id_short, sm->description, &no_sm);
        if (rc == UA_STATUSCODE_GOOD) {
            rc = criar_metadado(s, ua, sm->id_short, &no_sm, "Id", sm->id);
        }
        if (rc == UA_STATUSCODE_GOOD) {
            rc = criar_filhos(s, ua, sm, &no_sm);
        }
        UA_NodeId_clear(&no_sm);
    }
    UA_NodeId_clear(&no_aas);
    return rc;
}

/* ------------------------------------------------------------------------------------------
 * Configuração e task
 * ---------------------------------------------------------------------------------------- */

/* Relógio do sistema (sincronizado pela aplicação, ex.: SNTP). O padrão do porte FreeRTOS do
 * open62541 conta o tempo desde o boot, o que deixaria os timestamps em 1970. */
static UA_DateTime agora_sistema(UA_EventLoop *el)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (UA_DateTime)tv.tv_sec * UA_DATETIME_SEC + (UA_DateTime)tv.tv_usec * UA_DATETIME_USEC +
           UA_DATETIME_UNIX_EPOCH;
}

static void configurar(aas_server_t *s, UA_ServerConfig *config)
{
    UA_ServerConfig_setMinimalCustomBuffer(config, s->cfg.port, NULL, BUFFER_TCP, BUFFER_TCP);
    if (config->eventLoop != NULL) {
        /* Só o relógio absoluto; o monotônico (durações, timeouts) continua o do porte,
         * imune aos saltos de horário quando o SNTP sincroniza. */
        config->eventLoop->dateTime_now = agora_sistema;
    }
    config->maxSecureChannels = s->cfg.max_sessions;
    config->maxSessions = s->cfg.max_sessions;

    UA_BuildInfo_clear(&config->buildInfo);
    config->buildInfo.productName = UA_STRING_ALLOC(s->application_name);
    config->buildInfo.productUri = UA_STRING_ALLOC(s->application_uri);
    config->buildInfo.manufacturerName = UA_STRING_ALLOC("esp_aas_core");
    config->buildInfo.softwareVersion = UA_STRING_ALLOC(aas_core_version());

    UA_LocalizedText_clear(&config->applicationDescription.applicationName);
    config->applicationDescription.applicationName = UA_LOCALIZEDTEXT_ALLOC("en", s->application_name);
    UA_String_clear(&config->applicationDescription.applicationUri);
    config->applicationDescription.applicationUri = UA_STRING_ALLOC(s->application_uri);

    /* Anuncia o endpoint pelo endereço dado: o hostname da placa não é resolvido pelos clientes */
    char url[96];
    snprintf(url, sizeof(url), "opc.tcp://%s:%u", s->endpoint_host, s->cfg.port);
    UA_Array_delete(config->serverUrls, config->serverUrlsSize, &UA_TYPES[UA_TYPES_STRING]);
    config->serverUrls = UA_String_new();
    *config->serverUrls = UA_STRING_ALLOC(url);
    config->serverUrlsSize = 1;
}

static void tarefa_servidor(void *arg)
{
    aas_server_t *s = arg;
    UA_ServerConfig config;
    memset(&config, 0, sizeof(config));
    configurar(s, &config);

    UA_Server *ua = UA_Server_newWithConfig(&config);
    if (ua == NULL) {
        ESP_LOGE(TAG, "Falha ao criar o servidor");
        s->resultado_inicio = ESP_ERR_NO_MEM;
        goto fim_sem_servidor;
    }

    int64_t t0 = esp_log_timestamp();
    UA_StatusCode rc = criar_nos(s, ua);
    if (rc != UA_STATUSCODE_GOOD) {
        s->resultado_inicio = ESP_FAIL;
        goto fim;
    }
    ESP_LOGI(TAG, "%" PRIu32 " nós criados em %" PRIu32 " ms", s->nos_criados,
             (uint32_t)(esp_log_timestamp() - t0));

    rc = UA_Server_run_startup(ua);
    if (rc != UA_STATUSCODE_GOOD) {
        ESP_LOGE(TAG, "Falha ao iniciar: %s", UA_StatusCode_name(rc));
        s->resultado_inicio = ESP_FAIL;
        goto fim;
    }
    ESP_LOGI(TAG, "Servidor em opc.tcp://%s:%u", s->endpoint_host, s->cfg.port);

    s->resultado_inicio = ESP_OK;
    s->rodando = true;
    xSemaphoreGive(s->sinal); /* aas_server_start() pode retornar */

    /* Bloqueia em select() até o próximo evento de rede ou callback agendado */
    while (s->rodando) {
        UA_Server_run_iterate(ua, true);
    }
    UA_Server_run_shutdown(ua);

fim:
    UA_Server_delete(ua);
fim_sem_servidor:
    xSemaphoreGive(s->sinal); /* sinaliza falha no início ou fim da parada */
    vTaskDelete(NULL);
}

static char *dup(const char *txt)
{
    return txt ? strdup(txt) : NULL;
}

static void liberar(aas_server_t *s)
{
    if (s->sinal) {
        vSemaphoreDelete(s->sinal);
    }
    free(s->endpoint_host);
    free(s->application_name);
    free(s->application_uri);
    free(s);
}

esp_err_t aas_server_start(aas_model_t *model, const aas_server_config_t *config, aas_server_t **out)
{
    if (model == NULL || config == NULL || out == NULL || config->endpoint_host == NULL ||
        config->max_sessions == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    aas_server_t *s = calloc(1, sizeof(*s));
    if (s == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s->model = model;
    s->cfg = *config;
    s->endpoint_host = dup(config->endpoint_host);
    s->application_name = dup(config->application_name ? config->application_name : "esp_aas_core");
    s->application_uri = dup(config->application_uri ? config->application_uri : "urn:esp_aas_core");
    s->sinal = xSemaphoreCreateBinary();
    if (!s->endpoint_host || !s->application_name || !s->application_uri || !s->sinal) {
        liberar(s);
        return ESP_ERR_NO_MEM;
    }

    BaseType_t nucleo = config->task_core < 0 ? tskNO_AFFINITY : config->task_core;
    if (xTaskCreatePinnedToCore(tarefa_servidor, "aas_opcua", config->task_stack_size, s,
                                config->task_priority, &s->task, nucleo) != pdPASS) {
        liberar(s);
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(s->sinal, pdMS_TO_TICKS(TIMEOUT_INICIO_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "Servidor não iniciou em %d ms", TIMEOUT_INICIO_MS);
        return ESP_ERR_TIMEOUT; /* a task segue viva; não é seguro liberar */
    }
    if (s->resultado_inicio != ESP_OK) {
        esp_err_t err = s->resultado_inicio;
        liberar(s); /* a task já terminou */
        return err;
    }
    *out = s;
    return ESP_OK;
}

esp_err_t aas_server_stop(aas_server_t *s)
{
    if (s == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    s->rodando = false; /* o laço sai na próxima volta (o select tem timeout curto) */
    xSemaphoreTake(s->sinal, portMAX_DELAY);
    liberar(s);
    return ESP_OK;
}

size_t aas_server_stack_min_free(const aas_server_t *s)
{
    /* No ESP-IDF a pilha é contada em bytes (StackType_t = uint8_t) */
    return (s && s->task) ? uxTaskGetStackHighWaterMark(s->task) : 0;
}
