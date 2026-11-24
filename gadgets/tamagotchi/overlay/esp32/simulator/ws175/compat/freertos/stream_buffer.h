#pragma once
/* FreeRTOS stream buffers for the simulator (sim_rtos.c): a byte ring, any
 * number of writers and readers, with the waits FreeRTOS gives. */
#include "freertos/FreeRTOS.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct sim_stream *StreamBufferHandle_t;

StreamBufferHandle_t xStreamBufferCreate(size_t size, size_t trigger);
#define xStreamBufferCreateWithCaps(size, trigger, caps) xStreamBufferCreate((size), (trigger))
void vStreamBufferDelete(StreamBufferHandle_t s);
#define vStreamBufferDeleteWithCaps(s) vStreamBufferDelete(s)
size_t xStreamBufferSend(StreamBufferHandle_t s, const void *data, size_t len, TickType_t ticks);
size_t xStreamBufferReceive(StreamBufferHandle_t s, void *data, size_t len, TickType_t ticks);
BaseType_t xStreamBufferReset(StreamBufferHandle_t s);
BaseType_t xStreamBufferIsEmpty(StreamBufferHandle_t s);
size_t xStreamBufferSpacesAvailable(StreamBufferHandle_t s);
size_t xStreamBufferBytesAvailable(StreamBufferHandle_t s);
#ifdef __cplusplus
}
#endif
