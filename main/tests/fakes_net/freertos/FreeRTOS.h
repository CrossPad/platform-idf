/* FreeRTOS as main/tests/test_wifi_link.cpp needs it: one thread, the control
 * task runs only inside fake_net::pump() (fake_net.cpp). */
#pragma once
#include <cstdint>

typedef int BaseType_t;
typedef unsigned UBaseType_t;
typedef uint32_t TickType_t;   // a tick is a millisecond
typedef uint32_t EventBits_t;

#define pdFALSE 0
#define pdTRUE 1
#define pdPASS 1
#define portMAX_DELAY 0xffffffffu
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define BIT0 1u

struct FakeQueue;
struct FakeSemaphore { bool binary; int count; };
struct FakeEventGroup { EventBits_t bits; };
typedef FakeQueue* QueueHandle_t;
typedef void* TaskHandle_t;
typedef FakeSemaphore* SemaphoreHandle_t;
typedef FakeSemaphore StaticSemaphore_t;
typedef FakeEventGroup* EventGroupHandle_t;

struct portMUX_TYPE { int unused; };
#define portMUX_INITIALIZER_UNLOCKED {0}
inline void portENTER_CRITICAL(portMUX_TYPE*) {}
inline void portEXIT_CRITICAL(portMUX_TYPE*) {}

typedef void (*TaskFunction_t)(void*);
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char* name, uint32_t stack, void* arg, UBaseType_t prio,
                                   TaskHandle_t* out, BaseType_t core);
void vTaskDelete(TaskHandle_t task);
void vTaskDelay(TickType_t ticks);
TickType_t xTaskGetTickCount();
inline UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t) { return 1024; }
