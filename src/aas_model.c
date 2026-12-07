/*
 * SPDX-FileCopyrightText: 2026 Matheus C. S. Azevedo
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

/*
 * Modelo AAS em memória: carga do JSON (metamodelo V3, subconjunto Submodel / SMC / Property),
 * busca por caminho de idShorts e leitura/escrita tipada das Properties.
 */

#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "aas_internal.h"

static const char *TAG = "aas_model";

#ifndef CONFIG_AAS_CORE_MAX_PATH_LEN
#define CONFIG_AAS_CORE_MAX_PATH_LEN 128
#endif

/* ------------------------------------------------------------------------------------------
 * Alocação (PSRAM opcional) com contagem de bytes do modelo
 * ---------------------------------------------------------------------------------------- */

static void *mem_alloc(size_t size)
{
#if CONFIG_AAS_CORE_MODEL_IN_PSRAM
    void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p != NULL) {
        return p;
    }
#endif
    return malloc(size);
}

static void mem_free(void *p)
{
    free(p); /* free() aceita blocos de qualquer região do heap_caps */
}

static void *model_alloc(aas_model_t *m, size_t size)
{
    void *p = mem_alloc(size);
    if (p != NULL) {
        memset(p, 0, size);
        m->stats.bytes += size;
    }
    return p;
}

static void model_free(aas_model_t *m, void *p, size_t size)
{
    if (p != NULL) {
        m->stats.bytes -= size;
        mem_free(p);
    }
}

static char *model_strdup(aas_model_t *m, const char *s)
{
    if (s == NULL) {
        return NULL;
    }
    size_t n = strlen(s) + 1;
    char *d = model_alloc(m, n);
    if (d != NULL) {
        memcpy(d, s, n);
    }
    return d;
}

static void model_free_str(aas_model_t *m, char *s)
{
    if (s != NULL) {
        model_free(m, s, strlen(s) + 1);
    }
}

static int64_t now_us(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000000 + tv.tv_usec;
}

/* ------------------------------------------------------------------------------------------
 * Liberação
 * ---------------------------------------------------------------------------------------- */

static void free_elem(aas_model_t *m, aas_elem_t *e)
{
    while (e != NULL) {
        aas_elem_t *next = e->next;
        free_elem(m, e->first_child);
        model_free_str(m, e->id_short);
        model_free_str(m, e->description);
        model_free_str(m, e->id);
        if (e->kind == AAS_ELEM_PROPERTY && e->value.s != NULL &&
            (e->type == AAS_TYPE_STRING || e->type == AAS_TYPE_DATE || e->type == AAS_TYPE_DATETIME)) {
            model_free(m, e->value.s, e->str_cap);
        }
        model_free(m, e, sizeof(struct aas_prop));
        e = next;
    }
}

void aas_model_free(aas_model_t *m)
{
    if (m == NULL) {
        return;
    }
    free_elem(m, m->first_submodel);
    model_free_str(m, m->aas_id_short);
    model_free_str(m, m->aas_id);
    model_free_str(m, m->global_asset_id);
    model_free_str(m, m->asset_kind);
    if (m->mutex != NULL) {
        vSemaphoreDelete(m->mutex);
    }
    mem_free(m);
}

/* ------------------------------------------------------------------------------------------
 * Parse
 * ---------------------------------------------------------------------------------------- */

static const char *json_str(const cJSON *obj, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

/* description: [{"language": "en", "text": "..."}]; prefere "en", senão a primeira. */
static const char *json_description(const cJSON *obj)
{
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(obj, "description");
    const char *first = NULL;
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        const char *lang = json_str(it, "language");
        const char *text = json_str(it, "text");
        if (text == NULL) {
            continue;
        }
        if (first == NULL) {
            first = text;
        }
        if (lang != NULL && strncmp(lang, "en", 2) == 0) {
            return text;
        }
    }
    return first;
}

static bool parse_value_type(const char *vt, aas_value_type_t *out)
{
    static const struct {
        const char *name;
        aas_value_type_t type;
    } map[] = {
        {"xs:string", AAS_TYPE_STRING},   {"xs:boolean", AAS_TYPE_BOOLEAN},
        {"xs:int", AAS_TYPE_INT},         {"xs:long", AAS_TYPE_LONG},
        {"xs:float", AAS_TYPE_FLOAT},     {"xs:double", AAS_TYPE_DOUBLE},
        {"xs:date", AAS_TYPE_DATE},       {"xs:dateTime", AAS_TYPE_DATETIME},
    };
    if (vt == NULL) {
        return false;
    }
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcmp(vt, map[i].name) == 0) {
            *out = map[i].type;
            return true;
        }
    }
    return false;
}

static bool is_string_type(aas_value_type_t t)
{
    return t == AAS_TYPE_STRING || t == AAS_TYPE_DATE || t == AAS_TYPE_DATETIME;
}

/* Converte o texto "value" do JSON para o tipo da Property. */
static esp_err_t parse_prop_value(aas_model_t *m, aas_elem_t *e, const char *text)
{
    if (is_string_type(e->type)) {
        const char *s = text != NULL ? text : "";
        e->str_cap = strlen(s) + 1;
        e->value.s = model_strdup(m, s);
        return e->value.s != NULL ? ESP_OK : ESP_ERR_NO_MEM;
    }
    if (text == NULL || text[0] == '\0') {
        memset(&e->value, 0, sizeof(e->value)); /* sem valor: zero / false */
        return ESP_OK;
    }

    char *end = NULL;
    errno = 0;
    switch (e->type) {
    case AAS_TYPE_BOOLEAN:
        if (strcmp(text, "true") == 0 || strcmp(text, "1") == 0) {
            e->value.b = true;
        } else if (strcmp(text, "false") == 0 || strcmp(text, "0") == 0) {
            e->value.b = false;
        } else {
            return ESP_ERR_INVALID_RESPONSE;
        }
        return ESP_OK;
    case AAS_TYPE_INT:
    case AAS_TYPE_LONG: {
        long long v = strtoll(text, &end, 10);
        if (errno != 0 || end == text || *end != '\0') {
            return ESP_ERR_INVALID_RESPONSE;
        }
        if (e->type == AAS_TYPE_INT && (v < INT32_MIN || v > INT32_MAX)) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        e->value.i = v;
        return ESP_OK;
    }
    case AAS_TYPE_FLOAT:
    case AAS_TYPE_DOUBLE: {
        double v = strtod(text, &end);
        if (errno != 0 || end == text || *end != '\0') {
            return ESP_ERR_INVALID_RESPONSE;
        }
        e->value.d = v;
        return ESP_OK;
    }
    default:
        return ESP_ERR_INVALID_RESPONSE;
    }
}

static void append_child(aas_elem_t *parent, aas_elem_t *child)
{
    child->parent = parent;
    if (parent->last_child != NULL) {
        parent->last_child->next = child;
    } else {
        parent->first_child = child;
    }
    parent->last_child = child;
}

static bool has_child(const aas_elem_t *parent, const char *id_short)
{
    for (const aas_elem_t *c = parent->first_child; c != NULL; c = c->next) {
        if (strcmp(c->id_short, id_short) == 0) {
            return true;
        }
    }
    return false;
}

static esp_err_t parse_elements(aas_model_t *m, aas_elem_t *parent, const cJSON *arr, int depth);

static esp_err_t parse_element(aas_model_t *m, aas_elem_t *parent, const cJSON *obj, int depth)
{
    const char *model_type = json_str(obj, "modelType");
    const char *id_short = json_str(obj, "idShort");
    aas_elem_kind_t kind;

    if (model_type != NULL && strcmp(model_type, "Property") == 0) {
        kind = AAS_ELEM_PROPERTY;
    } else if (model_type != NULL && strcmp(model_type, "SubmodelElementCollection") == 0) {
        kind = AAS_ELEM_COLLECTION;
    } else {
        ESP_LOGW(TAG, "Elemento '%s' do tipo %s ignorado (fora do subconjunto suportado)",
                 id_short ? id_short : "?", model_type ? model_type : "desconhecido");
        m->stats.ignored++;
        return ESP_OK;
    }

    if (id_short == NULL || id_short[0] == '\0') {
        ESP_LOGW(TAG, "%s sem idShort em '%s' ignorado", model_type, parent->id_short);
        m->stats.ignored++;
        return ESP_OK;
    }
    if (has_child(parent, id_short)) {
        ESP_LOGE(TAG, "idShort '%s' repetido em '%s'", id_short, parent->id_short);
        return ESP_ERR_INVALID_RESPONSE;
    }

    aas_value_type_t type = AAS_TYPE_STRING;
    if (kind == AAS_ELEM_PROPERTY && !parse_value_type(json_str(obj, "valueType"), &type)) {
        ESP_LOGW(TAG, "Property '%s' com valueType %s não suportado: ignorada",
                 id_short, json_str(obj, "valueType") ? json_str(obj, "valueType") : "ausente");
        m->stats.ignored++;
        return ESP_OK;
    }

    aas_elem_t *e = model_alloc(m, sizeof(struct aas_prop));
    if (e == NULL) {
        return ESP_ERR_NO_MEM;
    }
    e->kind = kind;
    e->model = m;
    append_child(parent, e); /* já na árvore: liberado junto em caso de erro */

    e->id_short = model_strdup(m, id_short);
    const char *desc = json_description(obj);
    e->description = desc ? model_strdup(m, desc) : NULL;
    if (e->id_short == NULL || (desc != NULL && e->description == NULL)) {
        return ESP_ERR_NO_MEM;
    }

    if (kind == AAS_ELEM_PROPERTY) {
        e->type = type;
        esp_err_t err = parse_prop_value(m, e, json_str(obj, "value"));
        if (err == ESP_ERR_INVALID_RESPONSE) {
            ESP_LOGE(TAG, "Valor inválido em '%s': \"%s\"", id_short, json_str(obj, "value"));
        }
        if (err == ESP_OK) {
            m->stats.properties++;
        }
        return err;
    }

    m->stats.collections++;
    return parse_elements(m, e, cJSON_GetObjectItemCaseSensitive(obj, "value"), depth + 1);
}

static esp_err_t parse_elements(aas_model_t *m, aas_elem_t *parent, const cJSON *arr, int depth)
{
    if (arr == NULL) {
        return ESP_OK; /* coleção vazia */
    }
    if (!cJSON_IsArray(arr)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (depth > 16) {
        ESP_LOGE(TAG, "Aninhamento de coleções acima de 16 níveis");
        return ESP_ERR_INVALID_RESPONSE;
    }
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        esp_err_t err = parse_element(m, parent, it, depth);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static esp_err_t parse_submodel(aas_model_t *m, const cJSON *obj)
{
    const char *id_short = json_str(obj, "idShort");
    const char *id = json_str(obj, "id");
    if (id_short == NULL || id == NULL) {
        ESP_LOGE(TAG, "Submodel sem idShort ou id");
        return ESP_ERR_INVALID_RESPONSE;
    }
    for (aas_elem_t *s = m->first_submodel; s != NULL; s = s->next) {
        if (strcmp(s->id_short, id_short) == 0) {
            ESP_LOGE(TAG, "Submodel '%s' repetido", id_short);
            return ESP_ERR_INVALID_RESPONSE;
        }
    }

    aas_elem_t *sm = model_alloc(m, sizeof(struct aas_prop));
    if (sm == NULL) {
        return ESP_ERR_NO_MEM;
    }
    sm->kind = AAS_ELEM_SUBMODEL;
    sm->model = m;
    if (m->last_submodel != NULL) {
        m->last_submodel->next = sm;
    } else {
        m->first_submodel = sm;
    }
    m->last_submodel = sm;

    sm->id_short = model_strdup(m, id_short);
    sm->id = model_strdup(m, id);
    const char *desc = json_description(obj);
    sm->description = desc ? model_strdup(m, desc) : NULL;
    if (sm->id_short == NULL || sm->id == NULL || (desc != NULL && sm->description == NULL)) {
        return ESP_ERR_NO_MEM;
    }
    m->stats.submodels++;
    return parse_elements(m, sm, cJSON_GetObjectItemCaseSensitive(obj, "submodelElements"), 0);
}

static esp_err_t parse_environment(aas_model_t *m, const cJSON *root)
{
    if (!cJSON_IsObject(root)) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    const cJSON *shells = cJSON_GetObjectItemCaseSensitive(root, "assetAdministrationShells");
    const cJSON *shell = cJSON_IsArray(shells) ? cJSON_GetArrayItem(shells, 0) : NULL;
    if (!cJSON_IsObject(shell) || json_str(shell, "idShort") == NULL || json_str(shell, "id") == NULL) {
        ESP_LOGE(TAG, "JSON sem assetAdministrationShells[0] com idShort e id");
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (cJSON_GetArraySize(shells) > 1) {
        ESP_LOGW(TAG, "%d AAS no ambiente: apenas a primeira é usada", cJSON_GetArraySize(shells));
    }

    const cJSON *info = cJSON_GetObjectItemCaseSensitive(shell, "assetInformation");
    m->aas_id_short = model_strdup(m, json_str(shell, "idShort"));
    m->aas_id = model_strdup(m, json_str(shell, "id"));
    m->global_asset_id = model_strdup(m, json_str(info, "globalAssetId"));
    m->asset_kind = model_strdup(m, json_str(info, "assetKind"));
    if (m->aas_id_short == NULL || m->aas_id == NULL) {
        return ESP_ERR_NO_MEM;
    }

    const cJSON *submodels = cJSON_GetObjectItemCaseSensitive(root, "submodels");
    if (!cJSON_IsArray(submodels) || cJSON_GetArraySize(submodels) == 0) {
        ESP_LOGE(TAG, "JSON sem submodels");
        return ESP_ERR_INVALID_RESPONSE;
    }
    const cJSON *it;
    cJSON_ArrayForEach(it, submodels) {
        esp_err_t err = parse_submodel(m, it);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

#if CONFIG_AAS_CORE_MODEL_IN_PSRAM
static void *cjson_psram_malloc(size_t size)
{
    return mem_alloc(size);
}
#endif

esp_err_t aas_model_load_json(const char *json, size_t len, aas_model_t **out)
{
    if (json == NULL || len == 0 || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;

    aas_model_t *m = mem_alloc(sizeof(*m));
    if (m == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memset(m, 0, sizeof(*m));
    m->stats.bytes = sizeof(*m);
    m->mutex = xSemaphoreCreateRecursiveMutex();
    if (m->mutex == NULL) {
        mem_free(m);
        return ESP_ERR_NO_MEM;
    }

#if CONFIG_AAS_CORE_MODEL_IN_PSRAM
    /* Árvore temporária do cJSON também na PSRAM (só durante a carga, no boot). */
    cJSON_Hooks hooks = {.malloc_fn = cjson_psram_malloc, .free_fn = mem_free};
    cJSON_InitHooks(&hooks);
#endif
    cJSON *root = cJSON_ParseWithLength(json, len);
    esp_err_t err;
    if (root == NULL) {
        ESP_LOGE(TAG, "JSON malformado perto de: %.32s", cJSON_GetErrorPtr() ? cJSON_GetErrorPtr() : "?");
        err = ESP_ERR_INVALID_RESPONSE;
    } else {
        err = parse_environment(m, root);
        cJSON_Delete(root);
    }
#if CONFIG_AAS_CORE_MODEL_IN_PSRAM
    cJSON_InitHooks(NULL);
#endif

    if (err != ESP_OK) {
        aas_model_free(m);
        return err;
    }

    ESP_LOGI(TAG, "AAS '%s': %u submodelos, %u coleções, %u propriedades, %u ignorados, %u bytes",
             m->aas_id_short, m->stats.submodels, m->stats.collections, m->stats.properties,
             m->stats.ignored, (unsigned)m->stats.bytes);
    *out = m;
    return ESP_OK;
}

esp_err_t aas_model_load_file(const char *path, aas_model_t **out)
{
    if (path == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t err = ESP_ERR_NOT_FOUND;
    char *buf = NULL;
    long size = -1;
    if (fseek(f, 0, SEEK_END) == 0) {
        size = ftell(f);
    }
    if (size > 0 && fseek(f, 0, SEEK_SET) == 0) {
        buf = mem_alloc((size_t)size);
        if (buf == NULL) {
            err = ESP_ERR_NO_MEM;
        } else if (fread(buf, 1, (size_t)size, f) == (size_t)size) {
            err = aas_model_load_json(buf, (size_t)size, out);
        }
    }
    fclose(f);
    mem_free(buf);
    return err;
}

esp_err_t aas_model_get_stats(const aas_model_t *m, aas_model_stats_t *stats)
{
    if (m == NULL || stats == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    aas_model_lock((aas_model_t *)m);
    *stats = m->stats;
    aas_model_unlock((aas_model_t *)m);
    return ESP_OK;
}

void aas_model_lock(aas_model_t *m)
{
    if (m != NULL) {
        xSemaphoreTakeRecursive(m->mutex, portMAX_DELAY);
    }
}

void aas_model_unlock(aas_model_t *m)
{
    if (m != NULL) {
        xSemaphoreGiveRecursive(m->mutex);
    }
}

/* ------------------------------------------------------------------------------------------
 * Busca por caminho
 * ---------------------------------------------------------------------------------------- */

static aas_elem_t *find_in(aas_elem_t *first, const char *name, size_t len)
{
    for (aas_elem_t *e = first; e != NULL; e = e->next) {
        if (strlen(e->id_short) == len && strncmp(e->id_short, name, len) == 0) {
            return e;
        }
    }
    return NULL;
}

aas_prop_t *aas_prop_find(aas_model_t *m, const char *path)
{
    if (m == NULL || path == NULL || strlen(path) >= CONFIG_AAS_CORE_MAX_PATH_LEN) {
        return NULL;
    }
    /* A estrutura da árvore não muda depois da carga: a busca dispensa o mutex. */
    aas_elem_t *level = m->first_submodel;
    aas_elem_t *found = NULL;
    const char *p = path;
    while (true) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if (len == 0) {
            return NULL;
        }
        found = find_in(level, p, len);
        if (found == NULL) {
            return NULL;
        }
        if (slash == NULL) {
            break;
        }
        level = found->first_child;
        p = slash + 1;
    }
    return aas_elem_as_prop(found);
}

esp_err_t aas_elem_path(const aas_elem_t *e, char *buf, size_t size)
{
    if (e == NULL || buf == NULL || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Calcula o tamanho total e escreve de trás para frente. */
    size_t total = 0;
    for (const aas_elem_t *x = e; x != NULL; x = x->parent) {
        total += strlen(x->id_short) + (x->parent ? 1 : 0);
    }
    if (total + 1 > size) {
        buf[0] = '\0';
        return ESP_ERR_INVALID_SIZE;
    }
    buf[total] = '\0';
    size_t pos = total;
    for (const aas_elem_t *x = e; x != NULL; x = x->parent) {
        size_t n = strlen(x->id_short);
        pos -= n;
        memcpy(buf + pos, x->id_short, n);
        if (x->parent) {
            buf[--pos] = '/';
        }
    }
    return ESP_OK;
}

/* ------------------------------------------------------------------------------------------
 * Leitura e escrita
 * ---------------------------------------------------------------------------------------- */

aas_value_type_t aas_prop_type(const aas_prop_t *prop)
{
    return prop->elem.type;
}

int64_t aas_prop_timestamp_us(const aas_prop_t *prop)
{
    aas_model_lock(prop->elem.model);
    int64_t t = prop->elem.timestamp_us;
    aas_model_unlock(prop->elem.model);
    return t;
}

esp_err_t aas_prop_set_double(aas_prop_t *prop, double value)
{
    if (prop == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    aas_elem_t *e = &prop->elem;
    if (e->type != AAS_TYPE_DOUBLE && e->type != AAS_TYPE_FLOAT) {
        return ESP_ERR_INVALID_STATE;
    }
    int64_t t = now_us();
    aas_model_lock(e->model);
    e->value.d = (e->type == AAS_TYPE_FLOAT) ? (double)(float)value : value;
    e->timestamp_us = t;
    aas_model_unlock(e->model);
    return ESP_OK;
}

esp_err_t aas_prop_set_int(aas_prop_t *prop, int64_t value)
{
    if (prop == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    aas_elem_t *e = &prop->elem;
    if (e->type != AAS_TYPE_LONG && e->type != AAS_TYPE_INT) {
        return ESP_ERR_INVALID_STATE;
    }
    if (e->type == AAS_TYPE_INT && (value < INT32_MIN || value > INT32_MAX)) {
        return ESP_ERR_INVALID_ARG;
    }
    int64_t t = now_us();
    aas_model_lock(e->model);
    e->value.i = value;
    e->timestamp_us = t;
    aas_model_unlock(e->model);
    return ESP_OK;
}

esp_err_t aas_prop_set_bool(aas_prop_t *prop, bool value)
{
    if (prop == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    aas_elem_t *e = &prop->elem;
    if (e->type != AAS_TYPE_BOOLEAN) {
        return ESP_ERR_INVALID_STATE;
    }
    int64_t t = now_us();
    aas_model_lock(e->model);
    e->value.b = value;
    e->timestamp_us = t;
    aas_model_unlock(e->model);
    return ESP_OK;
}

esp_err_t aas_prop_set_string(aas_prop_t *prop, const char *value)
{
    if (prop == NULL || value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    aas_elem_t *e = &prop->elem;
    if (!is_string_type(e->type)) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t n = strlen(value) + 1;
    int64_t t = now_us();
    esp_err_t err = ESP_OK;

    aas_model_lock(e->model);
    if (n <= e->str_cap) {
        /* Reaproveita o bloco: escritas periódicas (ex.: LastUpdate) não fragmentam o heap. */
        memcpy(e->value.s, value, n);
    } else {
        char *s = model_alloc(e->model, n);
        if (s == NULL) {
            err = ESP_ERR_NO_MEM;
        } else {
            memcpy(s, value, n);
            model_free(e->model, e->value.s, e->str_cap);
            e->value.s = s;
            e->str_cap = n;
        }
    }
    if (err == ESP_OK) {
        e->timestamp_us = t;
    }
    aas_model_unlock(e->model);
    return err;
}

esp_err_t aas_prop_set_writable(aas_prop_t *prop, bool writable, aas_write_cb_t on_write, void *ctx)
{
    if (prop == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    aas_elem_t *e = &prop->elem;
    aas_model_lock(e->model);
    e->writable = writable;
    e->on_write = writable ? on_write : NULL;
    e->on_write_ctx = writable ? ctx : NULL;
    aas_model_unlock(e->model);
    return ESP_OK;
}

bool aas_prop_is_writable(const aas_prop_t *prop)
{
    return prop != NULL && prop->elem.writable;
}

esp_err_t aas_prop_get_double(const aas_prop_t *prop, double *out)
{
    if (prop == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const aas_elem_t *e = &prop->elem;
    if (e->type != AAS_TYPE_DOUBLE && e->type != AAS_TYPE_FLOAT) {
        return ESP_ERR_INVALID_STATE;
    }
    aas_model_lock(e->model);
    *out = e->value.d;
    aas_model_unlock(e->model);
    return ESP_OK;
}

esp_err_t aas_prop_get_int(const aas_prop_t *prop, int64_t *out)
{
    if (prop == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const aas_elem_t *e = &prop->elem;
    if (e->type != AAS_TYPE_LONG && e->type != AAS_TYPE_INT) {
        return ESP_ERR_INVALID_STATE;
    }
    aas_model_lock(e->model);
    *out = e->value.i;
    aas_model_unlock(e->model);
    return ESP_OK;
}

esp_err_t aas_prop_get_bool(const aas_prop_t *prop, bool *out)
{
    if (prop == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const aas_elem_t *e = &prop->elem;
    if (e->type != AAS_TYPE_BOOLEAN) {
        return ESP_ERR_INVALID_STATE;
    }
    aas_model_lock(e->model);
    *out = e->value.b;
    aas_model_unlock(e->model);
    return ESP_OK;
}

esp_err_t aas_prop_get_string(const aas_prop_t *prop, char *buf, size_t size)
{
    if (prop == NULL || buf == NULL || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const aas_elem_t *e = &prop->elem;
    if (!is_string_type(e->type)) {
        return ESP_ERR_INVALID_STATE;
    }
    aas_model_lock(e->model);
    size_t n = strlen(e->value.s);
    esp_err_t err = (n + 1 > size) ? ESP_ERR_INVALID_SIZE : ESP_OK;
    size_t copy = (n + 1 > size) ? size - 1 : n;
    memcpy(buf, e->value.s, copy);
    buf[copy] = '\0';
    aas_model_unlock(e->model);
    return err;
}

/* ------------------------------------------------------------------------------------------
 * Atalhos por caminho
 * ---------------------------------------------------------------------------------------- */

esp_err_t aas_get_double(aas_model_t *m, const char *path, double *out)
{
    aas_prop_t *p = aas_prop_find(m, path);
    return p ? aas_prop_get_double(p, out) : ESP_ERR_NOT_FOUND;
}

esp_err_t aas_set_double(aas_model_t *m, const char *path, double value)
{
    aas_prop_t *p = aas_prop_find(m, path);
    return p ? aas_prop_set_double(p, value) : ESP_ERR_NOT_FOUND;
}

esp_err_t aas_set_int(aas_model_t *m, const char *path, int64_t value)
{
    aas_prop_t *p = aas_prop_find(m, path);
    return p ? aas_prop_set_int(p, value) : ESP_ERR_NOT_FOUND;
}

esp_err_t aas_set_string(aas_model_t *m, const char *path, const char *value)
{
    aas_prop_t *p = aas_prop_find(m, path);
    return p ? aas_prop_set_string(p, value) : ESP_ERR_NOT_FOUND;
}
