// Stress-harness watchdog: records the longest time between feeds, so any
// stretch of loop() that would trip the board's task watchdog shows up.
#pragma once
#include <cstdint>
struct esp_task_wdt_config_t { uint32_t timeout_ms; uint32_t idle_core_mask; bool trigger_panic; };
extern uint32_t simWdtTimeoutMs;
void simWdtFeed();
inline int esp_task_wdt_reconfigure(const esp_task_wdt_config_t *c) { simWdtTimeoutMs = c->timeout_ms; return 0; }
inline int esp_task_wdt_add(void *) { simWdtFeed(); return 0; }
inline int esp_task_wdt_reset() { simWdtFeed(); return 0; }
// Same order (so the same numbers) as ESP-IDF 5.x esp_system.h
typedef enum { ESP_RST_UNKNOWN, ESP_RST_POWERON, ESP_RST_EXT, ESP_RST_SW, ESP_RST_PANIC, ESP_RST_INT_WDT, ESP_RST_TASK_WDT,
               ESP_RST_WDT, ESP_RST_DEEPSLEEP, ESP_RST_BROWNOUT, ESP_RST_SDIO, ESP_RST_USB, ESP_RST_JTAG, ESP_RST_EFUSE,
               ESP_RST_PWR_GLITCH, ESP_RST_CPU_LOCKUP } esp_reset_reason_t;
extern esp_reset_reason_t simResetReason;
inline esp_reset_reason_t esp_reset_reason() { return simResetReason; }
