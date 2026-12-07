/*
 * Contagem exata de blocos alocados pela biblioteca, só nos testes no computador.
 *
 * Incluído à força (-include) apenas na compilação de src/aas_model.c: malloc/free da biblioteca
 * (inclusive os do cJSON, que usa os hooks da biblioteca) passam por contadores. Um vazamento
 * aparece como blocos que sobram depois de aas_model_free(), sem depender do alocador do sistema.
 */
#pragma once
#include <stdlib.h>
#include <string.h>

void *aas_teste_malloc(size_t size);
void aas_teste_free(void *p);

#define malloc(size) aas_teste_malloc(size)
#define free(p)      aas_teste_free(p)
