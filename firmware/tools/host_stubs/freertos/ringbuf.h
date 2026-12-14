#pragma once
#include "FreeRTOS.h"
#include <stddef.h>

typedef struct host_ringbuf *RingbufHandle_t;
typedef enum { RINGBUF_TYPE_NOSPLIT } RingbufferType_t;
RingbufHandle_t xRingbufferCreate(size_t size, RingbufferType_t type);
void *xRingbufferReceive(RingbufHandle_t ring, size_t *length, TickType_t wait);
void vRingbufferReturnItem(RingbufHandle_t ring, void *item);
BaseType_t xRingbufferSend(RingbufHandle_t ring, const void *item, size_t length, TickType_t wait);
