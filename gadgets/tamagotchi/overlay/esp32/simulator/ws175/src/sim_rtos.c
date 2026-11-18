/*
 * FreeRTOS on pthreads (see compat/freertos/FreeRTOS.h).
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "sim.h"

#define TCB_BYTES 360   /* what a TCB costs on the board, charged with the stack */

struct sim_task {
    pthread_t thread;
    char name[16];
    TaskFunction_t fn;
    void *arg;
    UBaseType_t prio;
    uint32_t stack;
    uint32_t caps;
    void *charge;          /* the stack's charge against the simulated heap */
    pthread_mutex_t lock;
    pthread_cond_t cond;
    uint32_t notify;
    bool notified;
    bool is_static;
    struct sim_task *next;
};

static pthread_key_t s_self_key;
static pthread_once_t s_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t s_tasks_lock = PTHREAD_MUTEX_INITIALIZER;
static struct sim_task *s_tasks;
static struct sim_task s_main_task = { .name = "main", .lock = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER };
static int s_count;

static void once(void)
{
    pthread_key_create(&s_self_key, NULL);
}

void sim_rtos_assert(const char *what, const char *file, int line)
{
    fprintf(stderr, "configASSERT(%s) failed at %s:%d\n", what, file, line);
    abort();
}

void sim_task_yield(void)
{
    sched_yield();
}

/* ---- time ---- */

static void deadline(struct timespec *ts, TickType_t ticks)
{
    clock_gettime(CLOCK_REALTIME, ts);
    int64_t ns = ts->tv_nsec + (int64_t)ticks * 1000000;
    ts->tv_sec += ns / 1000000000;
    ts->tv_nsec = ns % 1000000000;
}

/* Waits on c for up to ticks; false on timeout. */
static bool wait_ticks(pthread_cond_t *c, pthread_mutex_t *m, TickType_t ticks)
{
    if (ticks == portMAX_DELAY) {
        pthread_cond_wait(c, m);
        return true;
    }
    struct timespec ts;
    deadline(&ts, ticks);
    return pthread_cond_timedwait(c, m, &ts) != ETIMEDOUT;
}

TickType_t xTaskGetTickCount(void)
{
    return (TickType_t)(sim_uptime_us() / 1000);
}

void vTaskDelay(TickType_t ticks)
{
    if (!ticks) {
        sched_yield();
        return;
    }
    sim_sleep_us((int64_t)ticks * 1000);
}

BaseType_t xTaskDelayUntil(TickType_t *prev, TickType_t inc)
{
    TickType_t target = *prev + inc;
    TickType_t now = xTaskGetTickCount();
    *prev = target;
    if ((int32_t)(target - now) > 0) {
        sim_sleep_us((int64_t)(target - now) * 1000);
        return pdTRUE;
    }
    return pdFALSE;
}

/* ---- tasks ---- */

static struct sim_task *self(void)
{
    pthread_once(&s_once, once);
    struct sim_task *t = pthread_getspecific(s_self_key);
    return t ? t : &s_main_task;
}

static void *trampoline(void *p)
{
    struct sim_task *t = p;
    pthread_setspecific(s_self_key, t);
    pthread_setname_np(t->name);
    t->fn(t->arg);
    /* A FreeRTOS task must not return; ESP-IDF aborts. Here it just ends. */
    ESP_LOGW("sim_rtos", "task %s returned without vTaskDelete", t->name);
    vTaskDelete(NULL);
    return NULL;
}

static BaseType_t create(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio,
                         TaskHandle_t *out, uint32_t caps, bool is_static)
{
    pthread_once(&s_once, once);
    struct sim_task *t = calloc(1, sizeof(*t));
    if (!t) return pdFAIL;
    if (!is_static) {
        /* The stack and TCB come out of the board's heap. */
        t->charge = sim_heap_charge(stack + TCB_BYTES, caps ? caps : MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, name);
        if (!t->charge) {
            ESP_LOGW("sim_rtos", "task %s: no room for a %u byte stack in %s", name ? name : "?", (unsigned)stack,
                     caps & MALLOC_CAP_SPIRAM ? "PSRAM" : "internal RAM");
            free(t);
            return pdFAIL;   /* errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY */
        }
    }
    snprintf(t->name, sizeof(t->name), "%s", name ? name : "task");
    t->fn = fn;
    t->arg = arg;
    t->prio = prio;
    t->stack = stack;
    t->caps = caps;
    t->is_static = is_static;
    pthread_mutex_init(&t->lock, NULL);
    pthread_cond_init(&t->cond, NULL);
    pthread_attr_t a;
    pthread_attr_init(&a);
    /* The Mac's code paths (libc, curl) want more than the board's stacks. */
    size_t host_stack = (size_t)stack * 16;
    if (host_stack < 512 * 1024) host_stack = 512 * 1024;
    pthread_attr_setstacksize(&a, host_stack);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_mutex_lock(&s_tasks_lock);
    t->next = s_tasks;
    s_tasks = t;
    s_count++;
    pthread_mutex_unlock(&s_tasks_lock);
    if (out) *out = t;
    if (pthread_create(&t->thread, &a, trampoline, t) != 0) {
        pthread_attr_destroy(&a);
        return pdFAIL;
    }
    pthread_attr_destroy(&a);
    return pdPASS;
}

BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio,
                                   TaskHandle_t *out, BaseType_t core)
{
    (void)core;
    return create(fn, name, stack, arg, prio, out, 0, false);
}

BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                           UBaseType_t prio, TaskHandle_t *out, BaseType_t core, uint32_t caps)
{
    (void)core;
    return create(fn, name, stack, arg, prio, out, caps, false);
}

TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                           UBaseType_t prio, StackType_t *stack_buf, StaticTask_t *tcb,
                                           BaseType_t core)
{
    (void)stack_buf;
    (void)tcb;
    (void)core;
    TaskHandle_t t = NULL;
    create(fn, name, stack, arg, prio, &t, 0, true);
    return t;
}

static void unlink_task(struct sim_task *t)
{
    pthread_mutex_lock(&s_tasks_lock);
    for (struct sim_task **pp = &s_tasks; *pp; pp = &(*pp)->next) {
        if (*pp == t) {
            *pp = t->next;
            s_count--;
            break;
        }
    }
    pthread_mutex_unlock(&s_tasks_lock);
}

void vTaskDelete(TaskHandle_t h)
{
    struct sim_task *t = h ? h : self();
    if (t == &s_main_task) {
        /* app_main returning: the main thread carries on as the UI's host. */
        return;
    }
    unlink_task(t);
    sim_heap_uncharge(t->charge);
    t->charge = NULL;
    if (t == self()) {
        pthread_exit(NULL);
    }
    /* Deleting another task: the board stops it wherever it is. A thread
     * can't be stopped safely from outside, so it's cancelled at its next
     * blocking call (the firmware only does this to idle tasks). */
    pthread_cancel(t->thread);
}

void vTaskDeleteWithCaps(TaskHandle_t h)
{
    vTaskDelete(h);
}

TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return self();
}

const char *pcTaskGetName(TaskHandle_t t)
{
    return (t ? t : self())->name;
}

UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t)
{
    return (t ? t : self())->stack / 2;   /* unknown on the host: report half free */
}

UBaseType_t uxTaskPriorityGet(TaskHandle_t t)
{
    return (t ? t : self())->prio;
}

void vTaskPrioritySet(TaskHandle_t t, UBaseType_t prio)
{
    (t ? t : self())->prio = prio;
}

BaseType_t xTaskGetCoreID(TaskHandle_t t)
{
    (void)t;
    return 1;   /* MUSE_UI_CORE: the board's tasks that check are pinned there */
}

void vTaskSuspend(TaskHandle_t t)
{
    if (!t || t == self()) {
        struct sim_task *me = self();
        pthread_mutex_lock(&me->lock);
        while (!me->notified) pthread_cond_wait(&me->cond, &me->lock);
        me->notified = false;
        pthread_mutex_unlock(&me->lock);
    }
}

void vTaskResume(TaskHandle_t t)
{
    if (!t) return;
    pthread_mutex_lock(&t->lock);
    t->notified = true;
    pthread_cond_broadcast(&t->cond);
    pthread_mutex_unlock(&t->lock);
}

UBaseType_t uxTaskGetNumberOfTasks(void)
{
    return (UBaseType_t)s_count + 1;
}

eTaskState eTaskGetState(TaskHandle_t t)
{
    return t == self() ? eRunning : eBlocked;
}

TaskHandle_t xTaskGetHandle(const char *name)
{
    pthread_mutex_lock(&s_tasks_lock);
    struct sim_task *t = s_tasks;
    while (t && strcmp(t->name, name)) t = t->next;
    pthread_mutex_unlock(&s_tasks_lock);
    return t;
}

static void *s_tls[4];
void *pvTaskGetThreadLocalStoragePointer(TaskHandle_t t, BaseType_t i)
{
    (void)t;
    return i >= 0 && i < 4 ? s_tls[i] : NULL;
}

void vTaskSetThreadLocalStoragePointer(TaskHandle_t t, BaseType_t i, void *v)
{
    (void)t;
    if (i >= 0 && i < 4) s_tls[i] = v;
}

int sim_task_list(char *out, size_t cap)
{
    size_t n = 0;
    pthread_mutex_lock(&s_tasks_lock);
    for (struct sim_task *t = s_tasks; t && n + 48 < cap; t = t->next) {
        n += (size_t)snprintf(out + n, cap - n, "%s:%u%s ", t->name, (unsigned)t->stack,
                              t->caps & MALLOC_CAP_SPIRAM ? "P" : "");
    }
    pthread_mutex_unlock(&s_tasks_lock);
    if (n) out[n - 1] = '\0';
    else if (cap) out[0] = '\0';
    return (int)n;
}

/* ---- notifications ---- */

BaseType_t xTaskGenericNotify(TaskHandle_t h, uint32_t value, eNotifyAction action, uint32_t *prev)
{
    struct sim_task *t = h ? h : self();
    BaseType_t ok = pdPASS;
    pthread_mutex_lock(&t->lock);
    if (prev) *prev = t->notify;
    switch (action) {
    case eSetBits: t->notify |= value; break;
    case eIncrement: t->notify++; break;
    case eSetValueWithOverwrite: t->notify = value; break;
    case eSetValueWithoutOverwrite:
        if (t->notified) ok = pdFAIL;
        else t->notify = value;
        break;
    default: break;
    }
    t->notified = true;
    pthread_cond_broadcast(&t->cond);
    pthread_mutex_unlock(&t->lock);
    return ok;
}

uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks)
{
    struct sim_task *t = self();
    pthread_mutex_lock(&t->lock);
    bool timed_out = false;
    if (ticks == portMAX_DELAY) {
        while (!t->notify) pthread_cond_wait(&t->cond, &t->lock);
    } else if (!t->notify && ticks) {
        struct timespec ts;
        deadline(&ts, ticks);
        while (!t->notify && !timed_out) {
            timed_out = pthread_cond_timedwait(&t->cond, &t->lock, &ts) == ETIMEDOUT;
        }
    }
    uint32_t v = t->notify;
    if (v) t->notify = clear ? 0 : v - 1;
    t->notified = false;
    pthread_mutex_unlock(&t->lock);
    return v;
}

BaseType_t xTaskNotifyWait(uint32_t clear_on_entry, uint32_t clear_on_exit, uint32_t *value, TickType_t ticks)
{
    struct sim_task *t = self();
    pthread_mutex_lock(&t->lock);
    if (!t->notified) t->notify &= ~clear_on_entry;
    bool got = t->notified;
    if (!got && ticks) {
        if (ticks == portMAX_DELAY) {
            while (!t->notified) pthread_cond_wait(&t->cond, &t->lock);
            got = true;
        } else {
            struct timespec ts;
            deadline(&ts, ticks);
            while (!t->notified && pthread_cond_timedwait(&t->cond, &t->lock, &ts) != ETIMEDOUT) {
            }
            got = t->notified;
        }
    }
    if (value) *value = t->notify;
    if (got) {
        t->notify &= ~clear_on_exit;
        t->notified = false;
    }
    pthread_mutex_unlock(&t->lock);
    return got ? pdTRUE : pdFALSE;
}

BaseType_t xTaskNotifyStateClear(TaskHandle_t h)
{
    struct sim_task *t = h ? h : self();
    pthread_mutex_lock(&t->lock);
    BaseType_t was = t->notified;
    t->notified = false;
    pthread_mutex_unlock(&t->lock);
    return was;
}

uint32_t ulTaskNotifyValueClear(TaskHandle_t h, uint32_t bits)
{
    struct sim_task *t = h ? h : self();
    pthread_mutex_lock(&t->lock);
    uint32_t v = t->notify;
    t->notify &= ~bits;
    pthread_mutex_unlock(&t->lock);
    return v;
}

/* ---- queues and semaphores ---- */

typedef enum { Q_QUEUE, Q_SEM, Q_MUTEX, Q_RMUTEX } qkind_t;

struct sim_queue {
    qkind_t kind;
    pthread_mutex_t lock;
    pthread_cond_t can_read, can_write;
    UBaseType_t length, item_size, count, head;
    uint8_t *items;
    struct sim_task *holder;   /* mutexes */
    UBaseType_t depth;         /* recursive mutexes */
    bool is_static;
    void *charge;
};

static struct sim_queue *q_init(struct sim_queue *q, qkind_t kind, UBaseType_t length, UBaseType_t item_size,
                                UBaseType_t initial, bool is_static)
{
    memset(q, 0, sizeof(*q));
    q->kind = kind;
    q->length = length;
    q->item_size = item_size;
    q->count = initial;
    q->is_static = is_static;
    pthread_mutex_init(&q->lock, NULL);
    pthread_cond_init(&q->can_read, NULL);
    pthread_cond_init(&q->can_write, NULL);
    if (item_size && length) {
        q->items = calloc(length, item_size);
    }
    return q;
}

static struct sim_queue *q_new(qkind_t kind, UBaseType_t length, UBaseType_t item_size, UBaseType_t initial,
                               uint32_t caps)
{
    /* The queue's storage and its control block come out of the board's heap. */
    void *charge = sim_heap_charge(80 + (size_t)length * item_size, caps ? caps : MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT,
                                   "queue");
    if (!charge) return NULL;
    struct sim_queue *q = malloc(sizeof(*q));
    if (!q) return NULL;
    q_init(q, kind, length, item_size, initial, false);
    q->charge = charge;
    return q;
}

QueueHandle_t xQueueCreate(UBaseType_t length, UBaseType_t item_size)
{
    return q_new(Q_QUEUE, length, item_size, 0, 0);
}

QueueHandle_t xQueueCreateWithCaps(UBaseType_t length, UBaseType_t item_size, uint32_t caps)
{
    return q_new(Q_QUEUE, length, item_size, 0, caps);
}

QueueHandle_t xQueueCreateStatic(UBaseType_t length, UBaseType_t item_size, uint8_t *buf, StaticQueue_t *st)
{
    (void)buf;
    _Static_assert(sizeof(struct sim_queue) <= sizeof(StaticQueue_t), "StaticQueue_t too small");
    return q_init((struct sim_queue *)st, Q_QUEUE, length, item_size, 0, true);
}

void vQueueDelete(QueueHandle_t q)
{
    if (!q) return;
    free(q->items);
    sim_heap_uncharge(q->charge);
    if (!q->is_static) free(q);
}

static bool q_full(struct sim_queue *q)
{
    return q->kind == Q_QUEUE ? q->count >= q->length : q->count >= (q->length ? q->length : 1);
}

BaseType_t xQueueGenericSend(QueueHandle_t q, const void *item, TickType_t ticks, int pos)
{
    pthread_mutex_lock(&q->lock);
    if (pos == 2 && q->kind == Q_QUEUE && q->length == 1) {
        memcpy(q->items, item, q->item_size);   /* overwrite */
        q->count = 1;
        q->head = 0;
    } else {
        while (q_full(q)) {
            if (!ticks || !wait_ticks(&q->can_write, &q->lock, ticks)) {
                if (q_full(q)) {
                    pthread_mutex_unlock(&q->lock);
                    return errQUEUE_FULL;
                }
            }
        }
        if (q->item_size) {
            UBaseType_t slot;
            if (pos == 1) {
                q->head = (q->head + q->length - 1) % q->length;
                slot = q->head;
            } else {
                slot = (q->head + q->count) % q->length;
            }
            memcpy(q->items + (size_t)slot * q->item_size, item, q->item_size);
        }
        q->count++;
    }
    pthread_cond_broadcast(&q->can_read);
    pthread_mutex_unlock(&q->lock);
    return pdPASS;
}

static BaseType_t q_read(QueueHandle_t q, void *item, TickType_t ticks, bool pop)
{
    pthread_mutex_lock(&q->lock);
    while (!q->count) {
        if (!ticks || !wait_ticks(&q->can_read, &q->lock, ticks)) {
            if (!q->count) {
                pthread_mutex_unlock(&q->lock);
                return pdFALSE;
            }
        }
    }
    if (q->item_size && item) {
        memcpy(item, q->items + (size_t)q->head * q->item_size, q->item_size);
    }
    if (pop) {
        if (q->item_size) q->head = (q->head + 1) % q->length;
        q->count--;
        pthread_cond_broadcast(&q->can_write);
    }
    pthread_mutex_unlock(&q->lock);
    return pdTRUE;
}

BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t ticks)
{
    return q_read(q, item, ticks, true);
}

BaseType_t xQueuePeek(QueueHandle_t q, void *item, TickType_t ticks)
{
    return q_read(q, item, ticks, false);
}

UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q)
{
    pthread_mutex_lock(&q->lock);
    UBaseType_t n = q->count;
    pthread_mutex_unlock(&q->lock);
    return n;
}

UBaseType_t uxQueueSpacesAvailable(QueueHandle_t q)
{
    return q->length - uxQueueMessagesWaiting(q);
}

BaseType_t xQueueReset(QueueHandle_t q)
{
    pthread_mutex_lock(&q->lock);
    q->count = 0;
    q->head = 0;
    pthread_cond_broadcast(&q->can_write);
    pthread_mutex_unlock(&q->lock);
    return pdPASS;
}

SemaphoreHandle_t xSemaphoreCreateBinary(void) { return q_new(Q_SEM, 1, 0, 0, 0); }
SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *st)
{
    return q_init((struct sim_queue *)st, Q_SEM, 1, 0, 0, true);
}
SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t max, UBaseType_t initial)
{
    return q_new(Q_SEM, max, 0, initial, 0);
}
SemaphoreHandle_t xSemaphoreCreateCountingStatic(UBaseType_t max, UBaseType_t initial, StaticSemaphore_t *st)
{
    return q_init((struct sim_queue *)st, Q_SEM, max, 0, initial, true);
}
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return q_new(Q_MUTEX, 1, 0, 1, 0); }
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *st)
{
    return q_init((struct sim_queue *)st, Q_MUTEX, 1, 0, 1, true);
}
SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void) { return q_new(Q_RMUTEX, 1, 0, 1, 0); }
SemaphoreHandle_t xSemaphoreCreateRecursiveMutexStatic(StaticSemaphore_t *st)
{
    return q_init((struct sim_queue *)st, Q_RMUTEX, 1, 0, 1, true);
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks)
{
    if (!s) return pdFALSE;
    pthread_mutex_lock(&s->lock);
    while (!s->count) {
        if (!ticks || !wait_ticks(&s->can_read, &s->lock, ticks)) {
            if (!s->count) {
                pthread_mutex_unlock(&s->lock);
                return pdFALSE;
            }
        }
    }
    s->count--;
    s->holder = self();
    pthread_mutex_unlock(&s->lock);
    return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    if (!s) return pdFALSE;
    pthread_mutex_lock(&s->lock);
    UBaseType_t max = s->length ? s->length : 1;
    if (s->count >= max) {
        pthread_mutex_unlock(&s->lock);
        return pdFALSE;
    }
    s->count++;
    s->holder = NULL;
    pthread_cond_broadcast(&s->can_read);
    pthread_mutex_unlock(&s->lock);
    return pdTRUE;
}

BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t s, TickType_t ticks)
{
    pthread_mutex_lock(&s->lock);
    if (s->holder == self() && s->depth) {
        s->depth++;
        pthread_mutex_unlock(&s->lock);
        return pdTRUE;
    }
    pthread_mutex_unlock(&s->lock);
    if (xSemaphoreTake(s, ticks) != pdTRUE) return pdFALSE;
    pthread_mutex_lock(&s->lock);
    s->depth = 1;
    pthread_mutex_unlock(&s->lock);
    return pdTRUE;
}

BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t s)
{
    pthread_mutex_lock(&s->lock);
    if (s->holder != self() || !s->depth) {
        pthread_mutex_unlock(&s->lock);
        return pdFALSE;
    }
    if (--s->depth) {
        pthread_mutex_unlock(&s->lock);
        return pdTRUE;
    }
    pthread_mutex_unlock(&s->lock);
    return xSemaphoreGive(s);
}

UBaseType_t uxSemaphoreGetCount(SemaphoreHandle_t s)
{
    return uxQueueMessagesWaiting(s);
}

TaskHandle_t xSemaphoreGetMutexHolder(SemaphoreHandle_t s)
{
    pthread_mutex_lock(&s->lock);
    TaskHandle_t h = s->count ? NULL : s->holder;
    pthread_mutex_unlock(&s->lock);
    return h;
}

void vSemaphoreDelete(SemaphoreHandle_t s)
{
    vQueueDelete(s);
}

/* ---- event groups ---- */

struct sim_event_group {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    EventBits_t bits;
    bool is_static;
};

EventGroupHandle_t xEventGroupCreate(void)
{
    struct sim_event_group *g = calloc(1, sizeof(*g));
    pthread_mutex_init(&g->lock, NULL);
    pthread_cond_init(&g->changed, NULL);
    return g;
}

EventGroupHandle_t xEventGroupCreateStatic(StaticEventGroup_t *st)
{
    _Static_assert(sizeof(struct sim_event_group) <= sizeof(StaticEventGroup_t), "StaticEventGroup_t too small");
    struct sim_event_group *g = (struct sim_event_group *)st;
    memset(g, 0, sizeof(*g));
    pthread_mutex_init(&g->lock, NULL);
    pthread_cond_init(&g->changed, NULL);
    g->is_static = true;
    return g;
}

void vEventGroupDelete(EventGroupHandle_t g)
{
    if (g && !g->is_static) free(g);
}

EventBits_t xEventGroupSetBits(EventGroupHandle_t g, EventBits_t bits)
{
    pthread_mutex_lock(&g->lock);
    g->bits |= bits;
    EventBits_t v = g->bits;
    pthread_cond_broadcast(&g->changed);
    pthread_mutex_unlock(&g->lock);
    return v;
}

EventBits_t xEventGroupClearBits(EventGroupHandle_t g, EventBits_t bits)
{
    pthread_mutex_lock(&g->lock);
    EventBits_t v = g->bits;
    g->bits &= ~bits;
    pthread_mutex_unlock(&g->lock);
    return v;
}

EventBits_t xEventGroupGetBits(EventGroupHandle_t g)
{
    pthread_mutex_lock(&g->lock);
    EventBits_t v = g->bits;
    pthread_mutex_unlock(&g->lock);
    return v;
}

EventBits_t xEventGroupWaitBits(EventGroupHandle_t g, EventBits_t bits, BaseType_t clear, BaseType_t all,
                                TickType_t ticks)
{
    pthread_mutex_lock(&g->lock);
    struct timespec ts;
    if (ticks != portMAX_DELAY) deadline(&ts, ticks);
    for (;;) {
        bool met = all ? (g->bits & bits) == bits : (g->bits & bits) != 0;
        if (met) {
            EventBits_t v = g->bits;
            if (clear) g->bits &= ~bits;
            pthread_mutex_unlock(&g->lock);
            return v;
        }
        if (!ticks) break;
        if (ticks == portMAX_DELAY) {
            pthread_cond_wait(&g->changed, &g->lock);
        } else if (pthread_cond_timedwait(&g->changed, &g->lock, &ts) == ETIMEDOUT) {
            break;
        }
    }
    EventBits_t v = g->bits;
    pthread_mutex_unlock(&g->lock);
    return v;
}

/* ---- software timers ---- */

struct sim_timer {
    char name[16];
    TickType_t period;
    bool reload, active;
    void *id;
    TimerCallbackFunction_t cb;
    int64_t due_us;
    struct sim_timer *next;
};

static pthread_mutex_t s_tmr_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_tmr_cond = PTHREAD_COND_INITIALIZER;
static struct sim_timer *s_timers;
static bool s_tmr_thread;

static void *timer_service(void *arg)
{
    (void)arg;
    pthread_setname_np("Tmr Svc");
    pthread_mutex_lock(&s_tmr_lock);
    for (;;) {
        int64_t now = sim_uptime_us(), next = now + 100000;
        for (struct sim_timer *t = s_timers; t; t = t->next) {
            if (!t->active) continue;
            if (t->due_us <= now) {
                if (t->reload) t->due_us += (int64_t)t->period * 1000;
                else t->active = false;
                pthread_mutex_unlock(&s_tmr_lock);
                t->cb(t);
                pthread_mutex_lock(&s_tmr_lock);
                now = sim_uptime_us();
                t = s_timers;   /* the list may have changed */
                if (!t) break;
                continue;
            }
            if (t->due_us < next) next = t->due_us;
        }
        struct timespec ts;
        deadline(&ts, (TickType_t)((next - now) / 1000 + 1));
        pthread_cond_timedwait(&s_tmr_cond, &s_tmr_lock, &ts);
    }
    return NULL;
}

TimerHandle_t xTimerCreate(const char *name, TickType_t period, UBaseType_t reload, void *id,
                           TimerCallbackFunction_t cb)
{
    struct sim_timer *t = calloc(1, sizeof(*t));
    snprintf(t->name, sizeof(t->name), "%s", name ? name : "timer");
    t->period = period ? period : 1;
    t->reload = reload;
    t->id = id;
    t->cb = cb;
    pthread_mutex_lock(&s_tmr_lock);
    t->next = s_timers;
    s_timers = t;
    if (!s_tmr_thread) {
        pthread_t th;
        pthread_create(&th, NULL, timer_service, NULL);
        pthread_detach(th);
        s_tmr_thread = true;
    }
    pthread_mutex_unlock(&s_tmr_lock);
    return t;
}

static BaseType_t tmr_set(TimerHandle_t t, bool active, TickType_t period)
{
    pthread_mutex_lock(&s_tmr_lock);
    if (period) t->period = period;
    t->active = active;
    t->due_us = sim_uptime_us() + (int64_t)t->period * 1000;
    pthread_cond_broadcast(&s_tmr_cond);
    pthread_mutex_unlock(&s_tmr_lock);
    return pdPASS;
}

BaseType_t xTimerStart(TimerHandle_t t, TickType_t w) { (void)w; return tmr_set(t, true, 0); }
BaseType_t xTimerReset(TimerHandle_t t, TickType_t w) { (void)w; return tmr_set(t, true, 0); }
BaseType_t xTimerStop(TimerHandle_t t, TickType_t w) { (void)w; return tmr_set(t, false, 0); }
BaseType_t xTimerChangePeriod(TimerHandle_t t, TickType_t p, TickType_t w) { (void)w; return tmr_set(t, true, p); }
BaseType_t xTimerIsTimerActive(TimerHandle_t t) { return t->active; }
void *pvTimerGetTimerID(TimerHandle_t t) { return t->id; }

BaseType_t xTimerDelete(TimerHandle_t t, TickType_t w)
{
    (void)w;
    pthread_mutex_lock(&s_tmr_lock);
    for (struct sim_timer **pp = &s_timers; *pp; pp = &(*pp)->next) {
        if (*pp == t) {
            *pp = t->next;
            break;
        }
    }
    pthread_mutex_unlock(&s_tmr_lock);
    free(t);
    return pdPASS;
}

/* ---- stream buffers (freertos/stream_buffer.h) ---- */

#include "freertos/stream_buffer.h"

struct sim_stream {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    uint8_t *buf;
    size_t size, head, len;
};

StreamBufferHandle_t xStreamBufferCreate(size_t size, size_t trigger)
{
    (void)trigger;
    struct sim_stream *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->buf = malloc(size ? size : 1);
    s->size = size;
    pthread_mutex_init(&s->lock, NULL);
    pthread_cond_init(&s->changed, NULL);
    return s;
}

void vStreamBufferDelete(StreamBufferHandle_t s)
{
    if (!s) return;
    pthread_mutex_destroy(&s->lock);
    pthread_cond_destroy(&s->changed);
    free(s->buf);
    free(s);
}

size_t xStreamBufferSend(StreamBufferHandle_t s, const void *data, size_t len, TickType_t ticks)
{
    pthread_mutex_lock(&s->lock);
    while (s->len == s->size && ticks) {
        if (!wait_ticks(&s->changed, &s->lock, ticks)) break;
    }
    size_t n = s->size - s->len < len ? s->size - s->len : len;
    for (size_t i = 0; i < n; i++) s->buf[(s->head + s->len + i) % s->size] = ((const uint8_t *)data)[i];
    s->len += n;
    if (n) pthread_cond_broadcast(&s->changed);
    pthread_mutex_unlock(&s->lock);
    return n;
}

size_t xStreamBufferReceive(StreamBufferHandle_t s, void *data, size_t len, TickType_t ticks)
{
    pthread_mutex_lock(&s->lock);
    while (!s->len && ticks) {
        if (!wait_ticks(&s->changed, &s->lock, ticks)) break;
    }
    size_t n = s->len < len ? s->len : len;
    for (size_t i = 0; i < n; i++) ((uint8_t *)data)[i] = s->buf[(s->head + i) % s->size];
    s->head = (s->head + n) % s->size;
    s->len -= n;
    if (n) pthread_cond_broadcast(&s->changed);
    pthread_mutex_unlock(&s->lock);
    return n;
}

BaseType_t xStreamBufferReset(StreamBufferHandle_t s)
{
    pthread_mutex_lock(&s->lock);
    s->head = s->len = 0;
    pthread_cond_broadcast(&s->changed);
    pthread_mutex_unlock(&s->lock);
    return pdPASS;
}

BaseType_t xStreamBufferIsEmpty(StreamBufferHandle_t s)
{
    pthread_mutex_lock(&s->lock);
    bool e = !s->len;
    pthread_mutex_unlock(&s->lock);
    return e ? pdTRUE : pdFALSE;
}

size_t xStreamBufferSpacesAvailable(StreamBufferHandle_t s)
{
    pthread_mutex_lock(&s->lock);
    size_t n = s->size - s->len;
    pthread_mutex_unlock(&s->lock);
    return n;
}

size_t xStreamBufferBytesAvailable(StreamBufferHandle_t s)
{
    pthread_mutex_lock(&s->lock);
    size_t n = s->len;
    pthread_mutex_unlock(&s->lock);
    return n;
}
