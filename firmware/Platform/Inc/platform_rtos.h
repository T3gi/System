/**
 * @file  platform_rtos.h
 * @brief Hardware services around the kernel: raw console output for fatal
 *        errors, the stack-overflow hook and configASSERT.
 *
 * LR5: the LR4 bus locks (recursive mutexes for I2C, SPI and the console) are
 * gone - each of these resources now has one owner AO (Bus, Logger, Console).
 */
#ifndef PLATFORM_RTOS_H
#define PLATFORM_RTOS_H

#include <stdbool.h>
#include <stdint.h>

/** True once the scheduler runs (Platform_DelayMs then uses vTaskDelay). */
bool Platform_RtosRunning(void);

/** Write a string straight to USART2 with interrupts off (fatal errors only). */
void Platform_ConsoleWriteRaw(const char *s);

#endif /* PLATFORM_RTOS_H */
