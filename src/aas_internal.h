/*
 * SPDX-FileCopyrightText: 2026 Matheus C. S. Azevedo
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

/*
 * Estruturas internas do esp_aas_core, compartilhadas entre aas_model.c e aas_opcua.c.
 * Não fazem parte da API pública.
 */

#pragma once

#include "aas_core.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

typedef enum {
    AAS_ELEM_SUBMODEL,
    AAS_ELEM_COLLECTION,
    AAS_ELEM_PROPERTY,
} aas_elem_kind_t;

/* Nó da árvore: Submodel, SubmodelElementCollection ou Property. */
typedef struct aas_elem {
    aas_elem_kind_t kind;
    char *id_short;
    char *description;          /* texto da description (preferência "en"), ou NULL */
    char *id;                   /* só em Submodel */
    struct aas_elem *parent;
    struct aas_elem *first_child;
    struct aas_elem *last_child;
    struct aas_elem *next;      /* próximo irmão */
    struct aas_model *model;

    /* Só em Property */
    aas_value_type_t type;
    union {
        char *s;
        double d;
        int64_t i;
        bool b;
    } value;
    size_t str_cap;             /* capacidade alocada de value.s (reaproveitada nas escritas) */
    bool writable;              /* clientes OPC UA podem escrever (ocupa o alinhamento livre) */
    int64_t timestamp_us;       /* última escrita, em µs desde 1970 (0 = valor do JSON) */
    aas_write_cb_t on_write;    /* chamada após uma escrita remota aceita, ou NULL */
    void *on_write_ctx;
} aas_elem_t;

/* O handle público aas_prop_t aponta para um aas_elem_t do tipo AAS_ELEM_PROPERTY. */
struct aas_prop {
    aas_elem_t elem;
};

struct aas_model {
    char *aas_id_short;
    char *aas_id;
    char *global_asset_id;
    char *asset_kind;
    aas_elem_t *first_submodel;
    aas_elem_t *last_submodel;
    SemaphoreHandle_t mutex;    /* recursivo */
    aas_model_stats_t stats;
};

static inline aas_prop_t *aas_elem_as_prop(aas_elem_t *e)
{
    return (e != NULL && e->kind == AAS_ELEM_PROPERTY) ? (aas_prop_t *)e : NULL;
}

/* Horário da última escrita da Property (µs desde 1970; 0 = valor inicial do JSON). */
int64_t aas_prop_timestamp_us(const aas_prop_t *prop);

/* Monta o caminho de idShorts de um elemento ("OperationalData/Measurements/VoltageRMS"). */
esp_err_t aas_elem_path(const aas_elem_t *elem, char *buf, size_t size);
