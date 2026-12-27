#pragma once

// Minimal in-memory host stub for the FreeRTOS queue API used by app_event.cpp.
// Non-blocking only (tests always pass timeout 0 or expect immediate timeout).

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

#include "freertos/FreeRTOS.h"

struct HostQueue {
    uint8_t *storage = nullptr;
    size_t item_size = 0;
    UBaseType_t length = 0;
    UBaseType_t head = 0;
    UBaseType_t count = 0;
};

typedef HostQueue *QueueHandle_t;

inline QueueHandle_t xQueueCreate(UBaseType_t length, size_t item_size)
{
    HostQueue *q = new (std::nothrow) HostQueue;
    if (q == nullptr) {
        return nullptr;
    }
    q->storage = new (std::nothrow) uint8_t[length * item_size];
    if (q->storage == nullptr) {
        delete q;
        return nullptr;
    }
    q->item_size = item_size;
    q->length = length;
    return q;
}

inline BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t timeout)
{
    (void)timeout;
    if (q == nullptr || q->count >= q->length) {
        return pdFALSE;
    }
    const UBaseType_t tail = (q->head + q->count) % q->length;
    std::memcpy(q->storage + static_cast<size_t>(tail) * q->item_size, item, q->item_size);
    ++q->count;
    return pdTRUE;
}

inline BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t timeout)
{
    (void)timeout;
    if (q == nullptr || q->count == 0) {
        return pdFALSE;
    }
    std::memcpy(item, q->storage + static_cast<size_t>(q->head) * q->item_size, q->item_size);
    q->head = (q->head + 1) % q->length;
    --q->count;
    return pdTRUE;
}

inline BaseType_t xQueueReset(QueueHandle_t q)
{
    if (q == nullptr) {
        return pdFALSE;
    }
    q->head = 0;
    q->count = 0;
    return pdTRUE;
}
