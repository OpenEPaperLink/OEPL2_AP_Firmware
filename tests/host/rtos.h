// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// The few FreeRTOS calls the core uses, on POSIX threads. 1 tick = 1 ms. Priorities are ignored: the core may not
// depend on them for correctness, only for speed.
#include <pthread.h>
#include <stdint.h>

typedef int BaseType_t;
typedef uint32_t TickType_t;
typedef uint8_t StackType_t;
typedef struct RtQueue *QueueHandle_t;  // semaphores and mutexes are queues without data
typedef QueueHandle_t SemaphoreHandle_t;
typedef struct RtTask *TaskHandle_t;
#define pdTRUE 1
#define pdPASS pdTRUE
#define pdFALSE 0
#define portMAX_DELAY 0xFFFFFFFFu
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))

QueueHandle_t xQueueCreate(int n, int size);
BaseType_t rtSend(QueueHandle_t q, const void *item);  // full: pdFALSE at once
BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t wait);
#define xQueueSendFromISR(q, item, woken) rtSend(q, item)
SemaphoreHandle_t xSemaphoreCreateMutex(void);
#define xSemaphoreCreateBinary() xQueueCreate(1, 0)
#define xSemaphoreTake(s, wait) xQueueReceive(s, NULL, wait)
#define xSemaphoreGive(s) rtSend(s, NULL)
BaseType_t xTaskCreate(void (*fn)(void *), const char *name, int stack, void *arg, int prio, TaskHandle_t *out);
void vTaskDelay(TickType_t t);
void vTaskDelete(TaskHandle_t t);  // NULL only
void xTaskNotifyGive(TaskHandle_t t);
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t wait);
