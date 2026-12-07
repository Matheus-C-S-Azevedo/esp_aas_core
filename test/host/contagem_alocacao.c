/* Contadores usados por stubs/contagem_alocacao.h (ver o comentário lá). */
#include <stdlib.h>

long aas_teste_blocos_vivos;   /* blocos alocados pela biblioteca e ainda não liberados */

void *aas_teste_malloc(size_t size)
{
    void *p = malloc(size);
    if (p != NULL) {
        __atomic_add_fetch(&aas_teste_blocos_vivos, 1, __ATOMIC_RELAXED);
    }
    return p;
}

void aas_teste_free(void *p)
{
    if (p != NULL) {
        __atomic_sub_fetch(&aas_teste_blocos_vivos, 1, __ATOMIC_RELAXED);
    }
    free(p);
}
