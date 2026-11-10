/*
 * FreeRTOS (ESP-IDF flavour) on pthreads, for the Waveshare 1.75 simulator.
 *
 * Tasks are real threads, so the firmware's own tasks (input, GPS, IMU, SD
 * watcher, map loader, weather fetch, routing...) run concurrently as on the
 * board. Stacks are charged to the simulated heap (internal RAM, or PSRAM for
 * the ...WithCaps(MALLOC_CAP_SPIRAM) variants), so a task that wouldn't fit on
 * the board fails to start here too. Priorities and core affinity are
 * accepted and ignored. The tick is 1 ms (CONFIG_FREERTOS_HZ 1000).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <pthread.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int BaseType_t;
typedef unsigned int UBaseType_t;
typedef uint32_t TickType_t;
typedef uint32_t StackType_t;

#define pdFALSE 0
#define pdTRUE 1
#define pdFAIL 0
#define pdPASS 1
#define errQUEUE_EMPTY 0
#define errQUEUE_FULL 0
#define portMAX_DELAY ((TickType_t)0xFFFFFFFFu)
#define portTICK_PERIOD_MS 1u
#define portTICK_RATE_MS portTICK_PERIOD_MS
#define configTICK_RATE_HZ 1000
#define configMAX_PRIORITIES 25
#define configMINIMAL_STACK_SIZE 768
#define configASSERT(x) do { if (!(x)) sim_rtos_assert(#x, __FILE__, __LINE__); } while (0)
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define pdTICKS_TO_MS(t) ((uint32_t)(t))
#define tskIDLE_PRIORITY 0
#define tskNO_AFFINITY 0x7FFFFFFF
#define portNUM_PROCESSORS 2
#define CONFIG_FREERTOS_NUMBER_OF_CORES_SIM 2

#ifndef BIT
#define BIT(n) (1UL << (n))
#endif
#define BIT0 BIT(0)
#define BIT1 BIT(1)
#define BIT2 BIT(2)
#define BIT3 BIT(3)
#define BIT4 BIT(4)
#define BIT5 BIT(5)
#define BIT6 BIT(6)
#define BIT7 BIT(7)
#define BIT8 BIT(8)
#define BIT9 BIT(9)
#define BIT10 BIT(10)
#define BIT11 BIT(11)
#define BIT12 BIT(12)
#define BIT13 BIT(13)
#define BIT14 BIT(14)
#define BIT15 BIT(15)
#define BIT16 BIT(16)
#define BIT17 BIT(17)
#define BIT18 BIT(18)
#define BIT19 BIT(19)
#define BIT20 BIT(20)
#define BIT21 BIT(21)
#define BIT22 BIT(22)
#define BIT23 BIT(23)
#define BIT64(n) (UINT64_C(1) << (n))

/* Critical sections: a recursive mutex per portMUX (the board's spinlocks
 * nest on one core). */
typedef pthread_mutex_t portMUX_TYPE;
typedef portMUX_TYPE spinlock_t;
#define portMUX_INITIALIZER_UNLOCKED PTHREAD_RECURSIVE_MUTEX_INITIALIZER
#define SPINLOCK_INITIALIZER PTHREAD_RECURSIVE_MUTEX_INITIALIZER
#define portENTER_CRITICAL(m) ((void)pthread_mutex_lock(m))
#define portEXIT_CRITICAL(m) ((void)pthread_mutex_unlock(m))
#define portENTER_CRITICAL_SAFE(m) portENTER_CRITICAL(m)
#define portEXIT_CRITICAL_SAFE(m) portEXIT_CRITICAL(m)
#define portENTER_CRITICAL_ISR(m) portENTER_CRITICAL(m)
#define portEXIT_CRITICAL_ISR(m) portEXIT_CRITICAL(m)
#define taskENTER_CRITICAL(m) portENTER_CRITICAL(m)
#define taskEXIT_CRITICAL(m) portEXIT_CRITICAL(m)
#define taskENTER_CRITICAL_ISR(m) portENTER_CRITICAL(m)
#define taskEXIT_CRITICAL_ISR(m) portEXIT_CRITICAL(m)
static inline void spinlock_initialize(spinlock_t *l)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(l, &a);
    pthread_mutexattr_destroy(&a);
}
#define portMUX_INITIALIZE(m) spinlock_initialize(m)
#define portYIELD_FROM_ISR(...) ((void)0)
#define portYIELD() sim_task_yield()
#define taskYIELD() sim_task_yield()
#define portEND_SWITCHING_ISR(x) ((void)(x))
#define xPortInIsrContext() 0
#define xPortGetCoreID() 1
#define portGET_CORE_ID() 1
#define vPortYield() sim_task_yield()
#define taskDISABLE_INTERRUPTS() ((void)0)
#define taskENABLE_INTERRUPTS() ((void)0)
#define vTaskSuspendAll() ((void)0)
#define xTaskResumeAll() pdFALSE

/* Opaque objects */
typedef struct sim_task *TaskHandle_t;
typedef struct sim_queue *QueueHandle_t;
typedef QueueHandle_t SemaphoreHandle_t;
typedef struct sim_event_group *EventGroupHandle_t;
typedef struct sim_timer *TimerHandle_t;
typedef uint32_t EventBits_t;
typedef void (*TaskFunction_t)(void *);
typedef void (*TimerCallbackFunction_t)(TimerHandle_t);

/* Storage for the ...Static variants: big enough for the shim's objects. */
typedef struct { _Alignas(16) uint8_t storage[256]; } StaticQueue_t;
typedef StaticQueue_t StaticSemaphore_t;
typedef StaticQueue_t StaticEventGroup_t;
typedef StaticQueue_t StaticTask_t;
typedef StaticQueue_t StaticTimer_t;

typedef enum { eNoAction = 0, eSetBits, eIncrement, eSetValueWithOverwrite, eSetValueWithoutOverwrite } eNotifyAction;
typedef enum { eRunning = 0, eReady, eBlocked, eSuspended, eDeleted, eInvalid } eTaskState;

void sim_rtos_assert(const char *what, const char *file, int line);
void sim_task_yield(void);

/* ---- tasks ---- */
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                   UBaseType_t prio, TaskHandle_t *out, BaseType_t core);
BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                           UBaseType_t prio, TaskHandle_t *out, BaseType_t core, uint32_t caps);
#define xTaskCreate(fn, name, stack, arg, prio, out) \
    xTaskCreatePinnedToCore((fn), (name), (stack), (arg), (prio), (out), tskNO_AFFINITY)
#define xTaskCreateWithCaps(fn, name, stack, arg, prio, out, caps) \
    xTaskCreatePinnedToCoreWithCaps((fn), (name), (stack), (arg), (prio), (out), tskNO_AFFINITY, (caps))
TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                           UBaseType_t prio, StackType_t *stack_buf, StaticTask_t *tcb,
                                           BaseType_t core);
#define xTaskCreateStatic(fn, name, stack, arg, prio, sb, tcb) \
    xTaskCreateStaticPinnedToCore((fn), (name), (stack), (arg), (prio), (sb), (tcb), tskNO_AFFINITY)
void vTaskDelete(TaskHandle_t t);
void vTaskDeleteWithCaps(TaskHandle_t t);
void vTaskDelay(TickType_t ticks);
BaseType_t xTaskDelayUntil(TickType_t *prev, TickType_t inc);
#define vTaskDelayUntil(prev, inc) ((void)xTaskDelayUntil((prev), (inc)))
TickType_t xTaskGetTickCount(void);
#define xTaskGetTickCountFromISR() xTaskGetTickCount()
TaskHandle_t xTaskGetCurrentTaskHandle(void);
const char *pcTaskGetName(TaskHandle_t t);
#define pcTaskGetTaskName pcTaskGetName
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t);
UBaseType_t uxTaskPriorityGet(TaskHandle_t t);
void vTaskPrioritySet(TaskHandle_t t, UBaseType_t prio);
BaseType_t xTaskGetCoreID(TaskHandle_t t);
#define xTaskGetAffinity(t) xTaskGetCoreID(t)
void vTaskSuspend(TaskHandle_t t);
void vTaskResume(TaskHandle_t t);
UBaseType_t uxTaskGetNumberOfTasks(void);
eTaskState eTaskGetState(TaskHandle_t t);
TaskHandle_t xTaskGetHandle(const char *name);
void *pvTaskGetThreadLocalStoragePointer(TaskHandle_t t, BaseType_t i);
void vTaskSetThreadLocalStoragePointer(TaskHandle_t t, BaseType_t i, void *v);

/* ---- notifications (index 0) ---- */
BaseType_t xTaskGenericNotify(TaskHandle_t t, uint32_t value, eNotifyAction action, uint32_t *prev);
#define xTaskNotifyGive(t) xTaskGenericNotify((t), 0, eIncrement, NULL)
#define vTaskNotifyGiveFromISR(t, woken) ((void)(woken), (void)xTaskNotifyGive(t))
#define xTaskNotify(t, v, a) xTaskGenericNotify((t), (v), (a), NULL)
#define xTaskNotifyFromISR(t, v, a, woken) ((void)(woken), xTaskGenericNotify((t), (v), (a), NULL))
#define xTaskNotifyAndQuery(t, v, a, prev) xTaskGenericNotify((t), (v), (a), (prev))
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks);
BaseType_t xTaskNotifyWait(uint32_t clear_on_entry, uint32_t clear_on_exit, uint32_t *value, TickType_t ticks);
BaseType_t xTaskNotifyStateClear(TaskHandle_t t);
uint32_t ulTaskNotifyValueClear(TaskHandle_t t, uint32_t bits);

/* ---- queues and semaphores ---- */
QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size);
QueueHandle_t xQueueCreateStatic(UBaseType_t length, UBaseType_t item_size, uint8_t *buf, StaticQueue_t *st);
QueueHandle_t xQueueCreateWithCaps(UBaseType_t length, UBaseType_t item_size, uint32_t caps);
void vQueueDelete(QueueHandle_t q);
#define vQueueDeleteWithCaps(q) vQueueDelete(q)
BaseType_t xQueueGenericSend(QueueHandle_t q, const void *item, TickType_t ticks, int front);
#define xQueueSend(q, i, t) xQueueGenericSend((q), (i), (t), 0)
#define xQueueSendToBack(q, i, t) xQueueGenericSend((q), (i), (t), 0)
#define xQueueSendToFront(q, i, t) xQueueGenericSend((q), (i), (t), 1)
#define xQueueOverwrite(q, i) xQueueGenericSend((q), (i), 0, 2)
#define xQueueSendFromISR(q, i, w) ((void)(w), xQueueGenericSend((q), (i), 0, 0))
#define xQueueSendToBackFromISR(q, i, w) ((void)(w), xQueueGenericSend((q), (i), 0, 0))
#define xQueueSendToFrontFromISR(q, i, w) ((void)(w), xQueueGenericSend((q), (i), 0, 1))
#define xQueueOverwriteFromISR(q, i, w) ((void)(w), xQueueGenericSend((q), (i), 0, 2))
BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t ticks);
#define xQueueReceiveFromISR(q, i, w) ((void)(w), xQueueReceive((q), (i), 0))
BaseType_t xQueuePeek(QueueHandle_t q, void *item, TickType_t ticks);
UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q);
#define uxQueueMessagesWaitingFromISR(q) uxQueueMessagesWaiting(q)
UBaseType_t uxQueueSpacesAvailable(QueueHandle_t q);
BaseType_t xQueueReset(QueueHandle_t q);

SemaphoreHandle_t xSemaphoreCreateBinary(void);
SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *st);
SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max, UBaseType_t initial);
SemaphoreHandle_t xSemaphoreCreateCountingStatic(UBaseType_t max, UBaseType_t initial, StaticSemaphore_t *st);
SemaphoreHandle_t xSemaphoreCreateMutex(void);
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *st);
SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void);
SemaphoreHandle_t xSemaphoreCreateRecursiveMutexStatic(StaticSemaphore_t *st);
#define xSemaphoreCreateBinaryWithCaps(caps) xSemaphoreCreateBinary()
#define xSemaphoreCreateMutexWithCaps(caps) xSemaphoreCreateMutex()
#define xSemaphoreCreateCountingWithCaps(m, i, caps) xSemaphoreCreateCounting((m), (i))
#define vSemaphoreDeleteWithCaps(s) vSemaphoreDelete(s)
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks);
BaseType_t xSemaphoreGive(SemaphoreHandle_t s);
BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t s, TickType_t ticks);
BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t s);
#define xSemaphoreTakeFromISR(s, w) ((void)(w), xSemaphoreTake((s), 0))
#define xSemaphoreGiveFromISR(s, w) ((void)(w), xSemaphoreGive(s))
UBaseType_t uxSemaphoreGetCount(SemaphoreHandle_t s);
TaskHandle_t xSemaphoreGetMutexHolder(SemaphoreHandle_t s);
void vSemaphoreDelete(SemaphoreHandle_t s);

/* ---- event groups ---- */
EventGroupHandle_t xEventGroupCreate(void);
EventGroupHandle_t xEventGroupCreateStatic(StaticEventGroup_t *st);
#define xEventGroupCreateWithCaps(caps) xEventGroupCreate()
void vEventGroupDelete(EventGroupHandle_t g);
#define vEventGroupDeleteWithCaps(g) vEventGroupDelete(g)
EventBits_t xEventGroupSetBits(EventGroupHandle_t g, EventBits_t bits);
#define xEventGroupSetBitsFromISR(g, b, w) ((void)(w), xEventGroupSetBits((g), (b)), pdPASS)
EventBits_t xEventGroupClearBits(EventGroupHandle_t g, EventBits_t bits);
EventBits_t xEventGroupGetBits(EventGroupHandle_t g);
#define xEventGroupGetBitsFromISR(g) xEventGroupGetBits(g)
EventBits_t xEventGroupWaitBits(EventGroupHandle_t g, EventBits_t bits, BaseType_t clear, BaseType_t all,
                                TickType_t ticks);

/* ---- software timers (run on one timer-service thread) ---- */
TimerHandle_t xTimerCreate(const char *name, TickType_t period, UBaseType_t reload, void *id,
                           TimerCallbackFunction_t cb);
BaseType_t xTimerStart(TimerHandle_t t, TickType_t wait);
BaseType_t xTimerStop(TimerHandle_t t, TickType_t wait);
BaseType_t xTimerReset(TimerHandle_t t, TickType_t wait);
BaseType_t xTimerChangePeriod(TimerHandle_t t, TickType_t period, TickType_t wait);
BaseType_t xTimerDelete(TimerHandle_t t, TickType_t wait);
BaseType_t xTimerIsTimerActive(TimerHandle_t t);
void *pvTimerGetTimerID(TimerHandle_t t);
#define xTimerStartFromISR(t, w) xTimerStart((t), 0)
#define xTimerResetFromISR(t, w) xTimerReset((t), 0)
#define xTimerStopFromISR(t, w) xTimerStop((t), 0)

#ifdef __cplusplus
}
#endif
