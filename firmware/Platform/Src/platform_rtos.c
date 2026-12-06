/**
 * @file  platform_rtos.c
 * @brief Kernel glue on the hardware side: fatal-error output and hooks.
 *        See platform_rtos.h.  Measurement services (trace, run-time counter,
 *        service pins) are in platform_trace.c; the QP callbacks in bsp.c.
 */
#include "platform_rtos.h"
#include "main.h"
#include "FreeRTOS.h"
#include "task.h"
#include <string.h>

bool Platform_RtosRunning(void)
{
    return xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
}

/* Byte by byte on the registers: works with interrupts off and whatever the
 * interrupt-driven transmitter of Console was doing. */
void Platform_ConsoleWriteRaw(const char *s)
{
    size_t n = strlen(s);
    for (size_t i = 0; i < n; i++) {
        uint32_t guard = 100000u;
        while ((USART2->SR & USART_SR_TXE) == 0u && --guard != 0u) { }
        USART2->DR = (uint8_t)s[i];
    }
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *name)
{
    (void)task;
    taskDISABLE_INTERRUPTS();
    Platform_ConsoleWriteRaw("\r\nFATAL stack overflow in ");
    Platform_ConsoleWriteRaw(name);
    Platform_ConsoleWriteRaw("\r\n");
    for (;;) { }
}

void Platform_RtosAssertFailed(const char *file, int line)
{
    char num[12];
    int i = (int)sizeof(num) - 1;
    num[i] = '\0';
    unsigned v = (unsigned)line;
    do { num[--i] = (char)('0' + v % 10); v /= 10; } while (v != 0 && i > 0);

    taskDISABLE_INTERRUPTS();
    Platform_ConsoleWriteRaw("\r\nFATAL configASSERT ");
    Platform_ConsoleWriteRaw(file);
    Platform_ConsoleWriteRaw(":");
    Platform_ConsoleWriteRaw(&num[i]);
    Platform_ConsoleWriteRaw("\r\n");
    for (;;) { }
}
