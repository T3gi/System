#include "platform_board.h"
#include "main.h"

/* LR5: the console part of this file (receive ring buffer, __wrap_printf under
 * the console mutex, _write) moved to bsp.c - see platform_board.h. */

bool Platform_ButtonPressed(void)
{
    return HAL_GPIO_ReadPin(B1_GPIO_Port, B1_Pin) == GPIO_PIN_RESET;
}

void Platform_LedToggle(void)
{
    HAL_GPIO_TogglePin(LD2_GPIO_Port, LD2_Pin);
}

void Platform_LedSet(bool on)
{
    if (on) {
        HAL_GPIO_WritePin(LD2_GPIO_Port, LD2_Pin, GPIO_PIN_SET);
    } else {
        HAL_GPIO_WritePin(LD2_GPIO_Port, LD2_Pin, GPIO_PIN_RESET);
    }
}
