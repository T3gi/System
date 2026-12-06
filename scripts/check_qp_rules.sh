#!/bin/bash
# LR5: check from the lab manual (4.4).  Run from the repository root.
# Expected: empty, except the lines inside #if LAB5_LOGGER_BLOCKING in
# logger.c (a test build that is wrong on purpose).
cd "$(dirname "$0")/.." || exit 1

grep -rnE 'xSemaphore|xQueue|vTaskDelay|TaskNotify|EventGroup|xTimer' \
    firmware/App --include='*.c' --exclude=bsp.c --exclude=main.c
grep -rn 'HAL_Delay' firmware/App
exit 0
