/*
 * SPDX-FileCopyrightText: 2026 Matheus C. S. Azevedo
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

/* Executor dos testes unitários no computador. */

#include "unity.h"

void test_01_carrega_modelo_do_medidor(void);
void test_02_valores_iniciais(void);
void test_03_busca_por_caminho(void);
void test_04_escrita_e_leitura_por_tipo(void);
void test_05_tipo_incompativel(void);
void test_06_int_fora_da_faixa(void);
void test_07_json_invalido(void);
void test_08_elemento_nao_suportado(void);
void test_09_sem_vazamento(void);
void test_10_concorrencia(void);
void test_11_modelo_de_outro_ativo(void);
void test_12_permissao_de_escrita(void);

void setUp(void) {}
void tearDown(void) {}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_01_carrega_modelo_do_medidor);
    RUN_TEST(test_02_valores_iniciais);
    RUN_TEST(test_03_busca_por_caminho);
    RUN_TEST(test_04_escrita_e_leitura_por_tipo);
    RUN_TEST(test_05_tipo_incompativel);
    RUN_TEST(test_06_int_fora_da_faixa);
    RUN_TEST(test_07_json_invalido);
    RUN_TEST(test_08_elemento_nao_suportado);
    RUN_TEST(test_09_sem_vazamento);
    RUN_TEST(test_10_concorrencia);
    RUN_TEST(test_11_modelo_de_outro_ativo);
    RUN_TEST(test_12_permissao_de_escrita);
    return UNITY_END();
}
