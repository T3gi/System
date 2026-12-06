/**
 * @file  FreeRTOSConfig.h
 * @brief Kernel configuration (FreeRTOS-Kernel V11.1.0, port GCC/ARM_CM4F).
 *        LR5 changes for QP/C are marked "LR5": static allocation only,
 *        10 priorities, tick hook for the QP time events, no timers.
 */
#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#if !defined(__ASSEMBLER__)
#include <stdint.h>
extern uint32_t SystemCoreClock;
/* Run-time stats counter: DWT CYCCNT extended to 64 bits (platform_trace.c). */
void     Platform_RtosStatsTimerInit(void);
uint64_t Platform_RtosStatsCounter(void);
/* Context-switch trace and service pins (platform_trace.c). */
void     Platform_TraceSwitchedIn(void *tcb);
/* Queue fill level for QSTAT (bsp.c). */
void     BSP_TraceQueueRx(void const *q, uint32_t waiting);
#endif

/* ---- scheduler ---------------------------------------------------------- */
#define configUSE_PREEMPTION                    1
#define configUSE_TIME_SLICING                  1   /* (AO priorities are unique) */
#define configUSE_PORT_OPTIMISED_TASK_SELECTION 1   /* CLZ instruction on Cortex-M4 */
#define configUSE_TICKLESS_IDLE                 0   /* steady 1 ms time base */
#define configCPU_CLOCK_HZ                      (SystemCoreClock)
/* LR5: the tick rate comes from BSP_TICKS_PER_SEC (app.h), one knob for the
 * kernel and for MS() in the AOs:  -DBSP_TICKS_PER_SEC=200 for scenario 9.2. */
#ifndef BSP_TICKS_PER_SEC
#define BSP_TICKS_PER_SEC                       1000
#endif
#define configTICK_RATE_HZ                      BSP_TICKS_PER_SEC
#define configMAX_PRIORITIES                    10  /* LR5: 0 idle, 1..9 AOs */
#define configMINIMAL_STACK_SIZE                128 /* words; idle task only */
#define configMAX_TASK_NAME_LEN                 12
#define configTICK_TYPE_WIDTH_IN_BITS           TICK_TYPE_WIDTH_32_BITS
#define configIDLE_SHOULD_YIELD                 1
#define configUSE_TASK_NOTIFICATIONS            1
#define configTASK_NOTIFICATION_ARRAY_ENTRIES   1
#define configUSE_MUTEXES                       1   /* only the mutex test build */
#define configUSE_RECURSIVE_MUTEXES             0   /* LR5: no bus / console locks */
#define configUSE_COUNTING_SEMAPHORES           0
#define configQUEUE_REGISTRY_SIZE               0
#define configUSE_QUEUE_SETS                    0
#define configUSE_NEWLIB_REENTRANT              0   /* printf runs in each AO task on its
                                                     * own buffer (bsp.c) */
#define configENABLE_BACKWARD_COMPATIBILITY     0
#define configNUM_THREAD_LOCAL_STORAGE_POINTERS 0
#define configUSE_MINI_LIST_ITEM                1
#define configSTACK_DEPTH_TYPE                  uint32_t
#define configMESSAGE_BUFFER_LENGTH_TYPE        size_t
#define configHEAP_CLEAR_MEMORY_ON_FREE         0
#define configUSE_APPLICATION_TASK_TAG          0

/* ---- memory (LR5) ------------------------------------------------------- */
#define configSUPPORT_STATIC_ALLOCATION         1   /* required by the QP port */
#define configSUPPORT_DYNAMIC_ALLOCATION        0   /* no heap: everything static */
#define configKERNEL_PROVIDED_STATIC_MEMORY     0   /* idle task memory: bsp.c */
#define configAPPLICATION_ALLOCATED_HEAP        0
#define configSTACK_ALLOCATION_FROM_SEPARATE_HEAP 0

/* ---- hooks -------------------------------------------------------------- */
#define configUSE_IDLE_HOOK                     0
#define configUSE_TICK_HOOK                     1   /* LR5: QP time events (+ PC11) */
#ifndef configCHECK_FOR_STACK_OVERFLOW
#define configCHECK_FOR_STACK_OVERFLOW          2   /* pattern check at every switch */
#endif
#define configUSE_MALLOC_FAILED_HOOK            0   /* LR5: no heap */
#define configUSE_DAEMON_TASK_STARTUP_HOOK      0

/* ---- statistics (measurement, as in LR4) -------------------------------- */
#define configUSE_TRACE_FACILITY                1
#define configGENERATE_RUN_TIME_STATS           1
#define configRUN_TIME_COUNTER_TYPE             uint64_t /* 32-bit CYCCNT wraps every 51 s */
/* LR5: vTaskGetRunTimeStats / vTaskList allocate from the heap, and there is
 * no heap; TASKS formats uxTaskGetSystemState() itself (metrics.c). */
#define configUSE_STATS_FORMATTING_FUNCTIONS    0
#define portCONFIGURE_TIMER_FOR_RUN_TIME_STATS() Platform_RtosStatsTimerInit()
#define portGET_RUN_TIME_COUNTER_VALUE()        Platform_RtosStatsCounter()

/* ---- co-routines, timers ------------------------------------------------- */
#define configUSE_CO_ROUTINES                   0
#define configUSE_TIMERS                        0   /* LR5: QTimeEvt instead */

/* ---- interrupt priorities (4 priority bits on STM32F4) ------------------ */
#define configPRIO_BITS                         4
#define configLIBRARY_LOWEST_INTERRUPT_PRIORITY 15
/* ISRs that call the FromISR API (USART2 5, EXTI15_10 6, EXTI1 6) must have
 * priority >= 5.  TIM5 (HAL time base) runs at 0 and never calls the kernel. */
#define configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY 5
#define configKERNEL_INTERRUPT_PRIORITY \
    (configLIBRARY_LOWEST_INTERRUPT_PRIORITY << (8 - configPRIO_BITS))
#define configMAX_SYSCALL_INTERRUPT_PRIORITY \
    (configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY << (8 - configPRIO_BITS))
#define configMAX_API_CALL_INTERRUPT_PRIORITY   configMAX_SYSCALL_INTERRUPT_PRIORITY

/* ---- optional API ------------------------------------------------------- */
#define INCLUDE_vTaskPrioritySet                1
#define INCLUDE_uxTaskPriorityGet               1
#define INCLUDE_vTaskDelete                     0
#define INCLUDE_vTaskSuspend                    1
#define INCLUDE_xTaskDelayUntil                 0
#define INCLUDE_vTaskDelay                      1   /* Platform_DelayMs in diagnostics */
#define INCLUDE_xTaskGetSchedulerState          1
#define INCLUDE_xTaskGetCurrentTaskHandle       1
#define INCLUDE_uxTaskGetStackHighWaterMark     1
#define INCLUDE_xTaskGetIdleTaskHandle          1
#define INCLUDE_eTaskGetState                   1
#define INCLUDE_xTimerPendFunctionCall          0

/* ---- assert ------------------------------------------------------------- */
#if !defined(__ASSEMBLER__)
void Platform_RtosAssertFailed(const char *file, int line);
#endif
#define configASSERT(x) do { if (!(x)) Platform_RtosAssertFailed(__FILE__, __LINE__); } while (0)

/* ---- trace ---------------------------------------------------------------- */
#define traceTASK_SWITCHED_IN() Platform_TraceSwitchedIn((void *)pxCurrentTCB)
/* LR5: queue fill level for QSTAT (inside xQueueReceive). */
#define traceQUEUE_RECEIVE(pxQueue) \
    BSP_TraceQueueRx((void const *)(pxQueue), (uint32_t)(pxQueue)->uxMessagesWaiting)

/* ---- map the port handlers onto the CMSIS vector names ------------------ */
#define vPortSVCHandler     SVC_Handler
#define xPortPendSVHandler  PendSV_Handler
#define xPortSysTickHandler SysTick_Handler

#endif /* FREERTOS_CONFIG_H */
