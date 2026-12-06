/**
 * @file  platform_board.h
 * @brief Nucleo-F411RE board services: B1 button, LD2 LED.
 *
 * LR5: the USART2 console (receive ring buffer, printf under a mutex) moved to
 * bsp.c: the UART now belongs to AO Console, received lines are CMD events and
 * printf() output is TEXT events.
 */
#ifndef PLATFORM_BOARD_H
#define PLATFORM_BOARD_H

#include <stdbool.h>
#include <stdint.h>

/** true while the user button B1 is held down. */
bool Platform_ButtonPressed(void);
void Platform_LedToggle(void);
void Platform_LedSet(bool on);

#endif /* PLATFORM_BOARD_H */
