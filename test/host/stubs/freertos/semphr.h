/* Mutex recursivo do FreeRTOS emulado com pthreads (testes no computador). */
#pragma once
#include <pthread.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
typedef pthread_mutex_t *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void)
{
    pthread_mutex_t *m = malloc(sizeof(*m));
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(m, &a);
    pthread_mutexattr_destroy(&a);
    return m;
}
static inline BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t m, TickType_t t) { (void)t; pthread_mutex_lock(m); return pdTRUE; }
static inline BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t m) { pthread_mutex_unlock(m); return pdTRUE; }
static inline void vSemaphoreDelete(SemaphoreHandle_t m) { pthread_mutex_destroy(m); free(m); }
