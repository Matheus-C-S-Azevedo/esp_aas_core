/*
 * SPDX-FileCopyrightText: 2026 Matheus C. S. Azevedo
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

/*
 * Testes unitários do modelo AAS (Unity). Rodam no computador (test/host) e podem rodar na placa.
 * Numeração igual à da estratégia de testes do TCC (notas/avaliacao_e_testes.md).
 */

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "unity.h"
#include "aas_core.h"

#ifndef FIXTURE_DIR
#define FIXTURE_DIR "test/fixtures"
#endif
#define FIXTURE_MEDIDOR FIXTURE_DIR "/energy_meter_aas.json"
#ifndef EXEMPLOS_DIR
#define EXEMPLOS_DIR "examples"
#endif
/* Modelo de outro ativo (exemplo sinaleiro): a biblioteca não é específica do medidor */
#define MODELO_SINALEIRO EXEMPLOS_DIR "/sinaleiro/main/sinaleiro_aas.json"

/* Medida de vazamento: no computador, contagem exata dos blocos alocados pela biblioteca
 * (test/host/stubs/contagem_alocacao.h); na placa, memória em uso no heap. */
#if defined(AAS_TESTE_CONTAGEM)
extern long aas_teste_blocos_vivos;
static long memoria_em_uso(void)
{
    return __atomic_load_n(&aas_teste_blocos_vivos, __ATOMIC_RELAXED);
}
#define UNIDADE_MEMORIA "blocos"
#define TOLERANCIA_MEMORIA 0
#else
#include "esp_heap_caps.h"
static long memoria_em_uso(void)
{
    return (long)(heap_caps_get_total_size(MALLOC_CAP_DEFAULT) - heap_caps_get_free_size(MALLOC_CAP_DEFAULT));
}
#define UNIDADE_MEMORIA "bytes"
#define TOLERANCIA_MEMORIA 256 /* o alocador guarda blocos em cache; ver o aquecimento no teste */
#endif

static aas_model_t *carregar_medidor(void)
{
    aas_model_t *m = NULL;
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_model_load_file(FIXTURE_MEDIDOR, &m));
    TEST_ASSERT_NOT_NULL(m);
    return m;
}

static esp_err_t carregar_texto(const char *json, aas_model_t **m)
{
    return aas_model_load_json(json, strlen(json), m);
}

/* Ambiente mínimo válido; %s recebe os submodelElements do Submodel "SM". */
#define JSON_MINIMO(elementos)                                                              \
    "{\"assetAdministrationShells\":[{\"modelType\":\"AssetAdministrationShell\","        \
    "\"id\":\"urn:x:aas\",\"idShort\":\"X\","                                               \
    "\"assetInformation\":{\"assetKind\":\"Instance\",\"globalAssetId\":\"urn:x:asset\"}}],"\
    "\"submodels\":[{\"modelType\":\"Submodel\",\"id\":\"urn:x:sm\",\"idShort\":\"SM\","   \
    "\"submodelElements\":[" elementos "]}]}"

/* 1. Carregar o JSON do medidor: 3 SM, 5 SMC, 39 Prop, 0 ignorados */
void test_01_carrega_modelo_do_medidor(void)
{
    aas_model_t *m = carregar_medidor();
    aas_model_stats_t st;
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_model_get_stats(m, &st));
    TEST_ASSERT_EQUAL_UINT16(3, st.submodels);
    TEST_ASSERT_EQUAL_UINT16(5, st.collections);
    TEST_ASSERT_EQUAL_UINT16(39, st.properties);
    TEST_ASSERT_EQUAL_UINT16(0, st.ignored);
    TEST_ASSERT_GREATER_THAN(0, st.bytes);
    printf("    modelo do medidor: %u bytes\n", (unsigned)st.bytes);
    aas_model_free(m);
}

/* 2. Valores iniciais lidos do JSON */
void test_02_valores_iniciais(void)
{
    aas_model_t *m = carregar_medidor();
    double k_v = 0, k_i = 0;
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_get_double(m, "TechnicalData/Calibration/VoltageFactor", &k_v));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_get_double(m, "TechnicalData/Calibration/CurrentFactor", &k_i));
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 577.6, k_v);
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 8.98, k_i);

    char buf[64];
    aas_prop_t *p = aas_prop_find(m, "TechnicalData/CurrentSensor/Model");
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_string(p, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("ACS712ELCTR-05B", buf);

    int64_t i = -1;
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_int(aas_prop_find(m, "OperationalData/Diagnostics/Uptime"), &i));
    TEST_ASSERT_EQUAL_INT64(0, i);
    aas_model_free(m);
}

/* 3. aas_prop_find: caminho válido, inexistente e terminando numa SMC */
void test_03_busca_por_caminho(void)
{
    aas_model_t *m = carregar_medidor();
    TEST_ASSERT_NOT_NULL(aas_prop_find(m, "OperationalData/Measurements/VoltageRMS"));
    TEST_ASSERT_NULL(aas_prop_find(m, "OperationalData/Measurements/NaoExiste"));
    TEST_ASSERT_NULL(aas_prop_find(m, "OperationalData/Measurements"));     /* SMC */
    TEST_ASSERT_NULL(aas_prop_find(m, "OperationalData"));                  /* Submodel */
    TEST_ASSERT_NULL(aas_prop_find(m, "OperationalData//VoltageRMS"));      /* segmento vazio */
    TEST_ASSERT_NULL(aas_prop_find(m, "Measurements/VoltageRMS"));          /* não começa no Submodel */
    TEST_ASSERT_NULL(aas_prop_find(m, "OperationalData/Measurements/VoltageRMSX"));
    TEST_ASSERT_NULL(aas_prop_find(m, "OperationalData/Measurements/VoltageRM"));
    TEST_ASSERT_NULL(aas_prop_find(m, ""));
    TEST_ASSERT_NULL(aas_prop_find(m, NULL));
    TEST_ASSERT_EQUAL_INT(ESP_ERR_NOT_FOUND, aas_set_double(m, "X/Y", 1.0));
    aas_model_free(m);
}

/* 4. Escrita e leitura de volta para cada tipo */
void test_04_escrita_e_leitura_por_tipo(void)
{
    const char *json = JSON_MINIMO(
        "{\"modelType\":\"Property\",\"idShort\":\"S\",\"valueType\":\"xs:string\",\"value\":\"a\"},"
        "{\"modelType\":\"Property\",\"idShort\":\"B\",\"valueType\":\"xs:boolean\",\"value\":\"false\"},"
        "{\"modelType\":\"Property\",\"idShort\":\"I\",\"valueType\":\"xs:int\",\"value\":\"1\"},"
        "{\"modelType\":\"Property\",\"idShort\":\"L\",\"valueType\":\"xs:long\",\"value\":\"2\"},"
        "{\"modelType\":\"Property\",\"idShort\":\"F\",\"valueType\":\"xs:float\",\"value\":\"0.5\"},"
        "{\"modelType\":\"Property\",\"idShort\":\"D\",\"valueType\":\"xs:double\",\"value\":\"3.25\"},"
        "{\"modelType\":\"Property\",\"idShort\":\"T\",\"valueType\":\"xs:dateTime\",\"value\":\"2026-01-01T00:00:00Z\"}");
    aas_model_t *m;
    TEST_ASSERT_EQUAL_INT(ESP_OK, carregar_texto(json, &m));

    char buf[64];
    bool b;
    int64_t i;
    double d;

    aas_prop_t *s = aas_prop_find(m, "SM/S");
    TEST_ASSERT_EQUAL_INT(AAS_TYPE_STRING, aas_prop_type(s));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_string(s, "texto bem maior que o inicial"));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_string(s, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("texto bem maior que o inicial", buf);
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_string(s, "curto"));   /* reaproveita o bloco */
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_string(s, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("curto", buf);
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_SIZE, aas_prop_get_string(s, buf, 3));
    TEST_ASSERT_EQUAL_STRING("cu", buf);                              /* truncado, com '\0' */

    aas_prop_t *pb = aas_prop_find(m, "SM/B");
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_bool(pb, true));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_bool(pb, &b));
    TEST_ASSERT_TRUE(b);

    aas_prop_t *pi = aas_prop_find(m, "SM/I");
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_int(pi, -2147483648LL));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_int(pi, &i));
    TEST_ASSERT_EQUAL_INT64(-2147483648LL, i);

    aas_prop_t *pl = aas_prop_find(m, "SM/L");
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_int(pl, 9000000000LL));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_int(pl, &i));
    TEST_ASSERT_EQUAL_INT64(9000000000LL, i);

    aas_prop_t *pf = aas_prop_find(m, "SM/F");
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_double(pf, 0.1));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_double(pf, &d));
    TEST_ASSERT_DOUBLE_WITHIN(1e-7, 0.1, d);                         /* precisão de float */

    aas_prop_t *pd = aas_prop_find(m, "SM/D");
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_double(pd, 127.123456789));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_double(pd, &d));
    TEST_ASSERT_EQUAL_DOUBLE(127.123456789, d);

    aas_prop_t *pt = aas_prop_find(m, "SM/T");
    TEST_ASSERT_EQUAL_INT(AAS_TYPE_DATETIME, aas_prop_type(pt));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_string(pt, "2026-12-05T10:00:00Z"));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_string(pt, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("2026-12-05T10:00:00Z", buf);

    aas_model_free(m);
}

/* 5. Tipo incompatível */
void test_05_tipo_incompativel(void)
{
    aas_model_t *m = carregar_medidor();
    aas_prop_t *texto = aas_prop_find(m, "Identification/SerialNumber");
    aas_prop_t *real = aas_prop_find(m, "OperationalData/Measurements/VoltageRMS");
    int64_t i;
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_STATE, aas_prop_set_double(texto, 1.0));
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_STATE, aas_prop_set_int(real, 1));
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_STATE, aas_prop_set_string(real, "1"));
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_STATE, aas_prop_set_bool(real, true));
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_STATE, aas_prop_get_int(real, &i));
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_ARG, aas_prop_set_double(NULL, 1.0));
    aas_model_free(m);
}

/* 6. set_int fora da faixa de xs:int */
void test_06_int_fora_da_faixa(void)
{
    aas_model_t *m = carregar_medidor();
    aas_prop_t *heap = aas_prop_find(m, "OperationalData/Diagnostics/FreeInternalHeap"); /* xs:int */
    aas_prop_t *up = aas_prop_find(m, "OperationalData/Diagnostics/Uptime");             /* xs:long */
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_ARG, aas_prop_set_int(heap, 2147483648LL));
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_ARG, aas_prop_set_int(heap, -2147483649LL));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_int(heap, 2147483647LL));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_int(up, 2147483648LL));
    aas_model_free(m);
}

/* 7. JSON malformado, sem submodels, valor inválido e idShort repetido */
void test_07_json_invalido(void)
{
    aas_model_t *m = (aas_model_t *)0x1;
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_RESPONSE, carregar_texto("{\"submodels\": [", &m));
    TEST_ASSERT_NULL(m);
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_RESPONSE, carregar_texto("[]", &m));
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_RESPONSE, carregar_texto(
        "{\"assetAdministrationShells\":[{\"id\":\"urn:x\",\"idShort\":\"X\"}],\"submodels\":[]}", &m));
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_RESPONSE, carregar_texto(
        "{\"submodels\":[{\"id\":\"urn:x:sm\",\"idShort\":\"SM\"}]}", &m));   /* sem AAS */
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_RESPONSE, carregar_texto(JSON_MINIMO(
        "{\"modelType\":\"Property\",\"idShort\":\"D\",\"valueType\":\"xs:double\",\"value\":\"abc\"}"), &m));
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_RESPONSE, carregar_texto(JSON_MINIMO(
        "{\"modelType\":\"Property\",\"idShort\":\"I\",\"valueType\":\"xs:int\",\"value\":\"3000000000\"}"), &m));
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_RESPONSE, carregar_texto(JSON_MINIMO(
        "{\"modelType\":\"Property\",\"idShort\":\"A\",\"valueType\":\"xs:int\",\"value\":\"1\"},"
        "{\"modelType\":\"Property\",\"idShort\":\"A\",\"valueType\":\"xs:int\",\"value\":\"2\"}"), &m));
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_ARG, aas_model_load_json(NULL, 10, &m));
    TEST_ASSERT_EQUAL_INT(ESP_ERR_NOT_FOUND, aas_model_load_file("/nao/existe.json", &m));
}

/* 8. Elemento fora do subconjunto é ignorado e contado */
void test_08_elemento_nao_suportado(void)
{
    const char *json = JSON_MINIMO(
        "{\"modelType\":\"MultiLanguageProperty\",\"idShort\":\"Nome\","
        "\"value\":[{\"language\":\"en\",\"text\":\"Meter\"}]},"
        "{\"modelType\":\"Property\",\"idShort\":\"Curto\",\"valueType\":\"xs:short\",\"value\":\"1\"},"
        "{\"modelType\":\"Property\",\"idShort\":\"Ok\",\"valueType\":\"xs:int\",\"value\":\"7\"}");
    aas_model_t *m;
    TEST_ASSERT_EQUAL_INT(ESP_OK, carregar_texto(json, &m));
    aas_model_stats_t st;
    aas_model_get_stats(m, &st);
    TEST_ASSERT_EQUAL_UINT16(2, st.ignored);
    TEST_ASSERT_EQUAL_UINT16(1, st.properties);
    TEST_ASSERT_NULL(aas_prop_find(m, "SM/Nome"));
    TEST_ASSERT_NOT_NULL(aas_prop_find(m, "SM/Ok"));
    aas_model_free(m);
}

/* 9. Vazamento: carregar e liberar 100 vezes */
static void ciclos_carga(int n)
{
    for (int k = 0; k < n; k++) {
        aas_model_t *m = carregar_medidor();
        aas_set_string(m, "OperationalData/Diagnostics/OperatingState", "Running com texto maior");
        aas_model_free(m);
    }
}

void test_09_sem_vazamento(void)
{
    /* Aquecimento: na placa, o alocador guarda blocos livres em cache nas primeiras rodadas. Só
     * depois disso o crescimento passa a indicar vazamento. No computador a contagem é exata. */
    ciclos_carga(100);
    long antes = memoria_em_uso();
    ciclos_carga(100);
    long depois = memoria_em_uso();
    printf("    memória em uso: %ld -> %ld %s (%+ld em 100 cargas)\n", antes, depois, UNIDADE_MEMORIA,
           depois - antes);
    TEST_ASSERT_TRUE_MESSAGE(depois - antes <= TOLERANCIA_MEMORIA, "memória cresceu em 100 cargas: vazamento");
}

/* 10. Concorrência: escritor e leitor em threads diferentes, com lock */
typedef struct {
    aas_model_t *m;
    aas_prop_t *v, *i;
    volatile bool fim;
    int inconsistencias;
    int leituras;
} concorrencia_t;

static void *escritor(void *arg)
{
    concorrencia_t *c = arg;
    for (int k = 1; k <= 10000; k++) {
        aas_model_lock(c->m);
        aas_prop_set_double(c->v, k);
        aas_prop_set_double(c->i, k);
        aas_model_unlock(c->m);
    }
    c->fim = true;
    return NULL;
}

static void *leitor(void *arg)
{
    concorrencia_t *c = arg;
    while (!c->fim) {
        double v, i;
        aas_model_lock(c->m);
        aas_prop_get_double(c->v, &v);
        aas_prop_get_double(c->i, &i);
        aas_model_unlock(c->m);
        if (v != i) {
            c->inconsistencias++;
        }
        c->leituras++;
    }
    return NULL;
}

void test_10_concorrencia(void)
{
    concorrencia_t c = {.m = carregar_medidor()};
    c.v = aas_prop_find(c.m, "OperationalData/Measurements/VoltageRMS");
    c.i = aas_prop_find(c.m, "OperationalData/Measurements/CurrentRMS");
    pthread_t te, tl;
    pthread_create(&tl, NULL, leitor, &c);
    pthread_create(&te, NULL, escritor, &c);
    pthread_join(te, NULL);
    pthread_join(tl, NULL);
    printf("    %d leituras concorrentes, %d inconsistências\n", c.leituras, c.inconsistencias);
    TEST_ASSERT_EQUAL_INT(0, c.inconsistencias);
    double v;
    aas_prop_get_double(c.v, &v);
    TEST_ASSERT_EQUAL_DOUBLE(10000.0, v);
    aas_model_free(c.m);
}

/* 11. Outro ativo: o modelo do exemplo sinaleiro (semáforo) carrega e funciona sem nenhuma mudança
 * na biblioteca, e convive com o modelo do medidor (instâncias independentes). */
void test_11_modelo_de_outro_ativo(void)
{
    aas_model_t *sin = NULL;
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_model_load_file(MODELO_SINALEIRO, &sin));
    aas_model_stats_t st;
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_model_get_stats(sin, &st));
    TEST_ASSERT_EQUAL_UINT16(3, st.submodels);
    TEST_ASSERT_EQUAL_UINT16(2, st.collections);
    TEST_ASSERT_EQUAL_UINT16(14, st.properties);
    TEST_ASSERT_EQUAL_UINT16(0, st.ignored);
    printf("    modelo do sinaleiro: %u bytes\n", (unsigned)st.bytes);

    /* Configuração lida do AAS (xs:int; valores definidos no AASX Package Explorer) */
    int64_t vermelho = 0, verde = 0, amarelo = 0;
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_int(aas_prop_find(sin, "Configuration/Timing/RedDuration"), &vermelho));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_int(aas_prop_find(sin, "Configuration/Timing/GreenDuration"), &verde));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_int(aas_prop_find(sin, "Configuration/Timing/YellowDuration"), &amarelo));
    TEST_ASSERT_EQUAL_INT64(2, vermelho);
    TEST_ASSERT_EQUAL_INT64(2, verde);
    TEST_ASSERT_EQUAL_INT64(3, amarelo);

    /* Atualização do Status como no exemplo: texto, booleanos e xs:long */
    aas_prop_t *luz = aas_prop_find(sin, "Status/CurrentLight");
    aas_prop_t *vermelha = aas_prop_find(sin, "Status/Lamps/Red");
    aas_prop_t *ciclos = aas_prop_find(sin, "Status/CycleCount");
    TEST_ASSERT_NOT_NULL(luz);
    TEST_ASSERT_NOT_NULL(vermelha);
    TEST_ASSERT_NOT_NULL(ciclos);
    aas_model_lock(sin);
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_string(luz, "Red"));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_bool(vermelha, true));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_int(ciclos, 3000000000LL)); /* cabe em xs:long */
    aas_model_unlock(sin);
    char texto[16];
    bool b = false;
    int64_t n = 0;
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_string(luz, texto, sizeof(texto)));
    TEST_ASSERT_EQUAL_STRING("Red", texto);
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_bool(vermelha, &b));
    TEST_ASSERT_TRUE(b);
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_int(ciclos, &n));
    TEST_ASSERT_EQUAL_INT64(3000000000LL, n);
    /* Tipagem estrita também vale aqui: texto numa Property xs:boolean é recusado */
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_STATE, aas_prop_set_string(vermelha, "true"));

    /* Dois modelos ao mesmo tempo: cada um só conhece os próprios caminhos */
    aas_model_t *med = carregar_medidor();
    TEST_ASSERT_NULL(aas_prop_find(sin, "OperationalData/Measurements/VoltageRMS"));
    TEST_ASSERT_NULL(aas_prop_find(med, "Status/CurrentLight"));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_set_double(med, "OperationalData/Measurements/VoltageRMS", 127.0));
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_string(luz, texto, sizeof(texto)));
    TEST_ASSERT_EQUAL_STRING("Red", texto);
    aas_model_free(med);
    aas_model_free(sin);
}

/* 12. Escrita remota: desligada por padrão e habilitada Property a Property */
static esp_err_t ao_escrever(aas_prop_t *prop, void *ctx)
{
    (void)prop;
    (void)ctx;
    return ESP_OK;
}

void test_12_permissao_de_escrita(void)
{
    aas_model_t *m = carregar_medidor();
    aas_prop_t *k_v = aas_prop_find(m, "TechnicalData/Calibration/VoltageFactor");
    aas_prop_t *v_rms = aas_prop_find(m, "OperationalData/Measurements/VoltageRMS");
    TEST_ASSERT_NOT_NULL(k_v);
    TEST_ASSERT_NOT_NULL(v_rms);

    /* Padrão: somente leitura */
    TEST_ASSERT_FALSE(aas_prop_is_writable(k_v));
    TEST_ASSERT_FALSE(aas_prop_is_writable(v_rms));

    /* Habilitar uma Property não afeta as outras */
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_writable(k_v, true, ao_escrever, NULL));
    TEST_ASSERT_TRUE(aas_prop_is_writable(k_v));
    TEST_ASSERT_FALSE(aas_prop_is_writable(v_rms));

    /* Desabilitar volta ao padrão */
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_set_writable(k_v, false, NULL, NULL));
    TEST_ASSERT_FALSE(aas_prop_is_writable(k_v));

    /* Handle nulo */
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_ARG, aas_prop_set_writable(NULL, true, NULL, NULL));
    TEST_ASSERT_FALSE(aas_prop_is_writable(NULL));

    /* A permissão não muda o valor */
    double v = 0;
    TEST_ASSERT_EQUAL_INT(ESP_OK, aas_prop_get_double(k_v, &v));
    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 577.6, v);
    aas_model_free(m);
}
