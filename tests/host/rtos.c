// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#include "rtos.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

struct RtQueue {
    pthread_mutex_t m;
    pthread_cond_t c;
    int cap, size, n, head;
    uint8_t *d;
};
struct RtTask {
    void (*fn)(void *);
    void *arg;
    QueueHandle_t note;
};
static __thread struct RtTask *self;

QueueHandle_t xQueueCreate(int n, int size) {
    QueueHandle_t q = calloc(1, sizeof(*q));
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_mutex_init(&q->m, NULL);
    pthread_cond_init(&q->c, &a);
    q->cap = n;
    q->size = size;
    q->d = calloc(n, size ? size : 1);
    return q;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void) {
    QueueHandle_t q = xQueueCreate(1, 0);
    q->n = 1;
    return q;
}

BaseType_t rtSend(QueueHandle_t q, const void *item) {
    pthread_mutex_lock(&q->m);
    BaseType_t ok = q->n < q->cap;
    if (ok) {
        if (q->size) memcpy(q->d + (q->head + q->n) % q->cap * q->size, item, q->size);
        q->n++;
        pthread_cond_signal(&q->c);
    }
    pthread_mutex_unlock(&q->m);
    return ok;
}

BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t wait) {
    struct timespec t;
    int e = 0;
    clock_gettime(CLOCK_MONOTONIC, &t);
    t.tv_sec += wait / 1000;
    t.tv_nsec += wait % 1000 * 1000000L;
    if (t.tv_nsec >= 1000000000L) {
        t.tv_sec++;
        t.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&q->m);
    while (!q->n && !e) e = wait == portMAX_DELAY ? pthread_cond_wait(&q->c, &q->m) : pthread_cond_timedwait(&q->c, &q->m, &t);
    BaseType_t ok = q->n > 0;
    if (ok) {
        if (q->size) memcpy(item, q->d + q->head * q->size, q->size);
        q->head = (q->head + 1) % q->cap;
        q->n--;
    }
    pthread_mutex_unlock(&q->m);
    return ok;
}

static void *run(void *p) {
    self = p;
    self->fn(self->arg);
    return NULL;
}

BaseType_t xTaskCreate(void (*fn)(void *), const char *name, int stack, void *arg, int prio, TaskHandle_t *out) {
    pthread_t th;
    struct RtTask *t = calloc(1, sizeof(*t));
    (void)name, (void)stack, (void)prio;
    t->fn = fn;
    t->arg = arg;
    t->note = xQueueCreate(1 << 20, 0);
    if (out) *out = t;
    pthread_create(&th, NULL, run, t);
    pthread_detach(th);
    return pdTRUE;
}

void vTaskDelay(TickType_t t) {
    struct timespec ts = {t / 1000, t % 1000 * 1000000L};
    nanosleep(&ts, NULL);
}
void vTaskDelete(TaskHandle_t t) {
    (void)t;
    pthread_exit(NULL);
}
void xTaskNotifyGive(TaskHandle_t t) { rtSend(t->note, NULL); }
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t wait) {
    uint32_t n = xQueueReceive(self->note, NULL, wait);
    while (clear && n && xQueueReceive(self->note, NULL, 0)) n++;
    return n;
}
