/**
 * @file  bsp.c
 * @brief LR5 board support: interrupts (they only post events), USART2 for
 *        Console, printf as TEXT events, QP callbacks, FreeRTOS hooks.
 *        NVIC: USART2 5, EXTI15_10 (B1) 6, EXTI1 (VSYNC) 6.
 */
#include "bsp.h"
#include "app.h"
#include "metrics.h"
#include "main.h"
#include "platform_trace.h"
#include "platform_rtos.h"

#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

Q_DEFINE_THIS_MODULE("bsp")

extern UART_HandleTypeDef huart2;

/* test build: RX interrupt posts without a margin (flood -> Q_onError) */
#ifndef LAB5_ISR_NO_MARGIN
#define LAB5_ISR_NO_MARGIN 0
#endif

/* test build: I2C under a mutex (old way), see the end of the file */
#ifndef LAB5_BUS_MUTEX
#define LAB5_BUS_MUTEX 0
#endif
#if LAB5_BUS_MUTEX
static void BSP_BusMutexInit(void);
#endif

#define VSYNC_EXTI_LINE  (1UL << 1)      /* PA1 = VSYNC */
#define TEXT_POOL_MARGIN 4U              /* keep blocks for received command lines */
#define CONSOLE_MARGIN   3U              /* keep room for TX_DONE, STRIP_NEXT, recall */

/* ======================================================================= */
/* AO registry: printf routing and queue statistics                        */
/* ======================================================================= */

static QActive    *l_ao[QF_MAX_ACTIVE + 1U];
static const char *l_name[QF_MAX_ACTIVE + 1U];
static uint16_t    l_qlen[QF_MAX_ACTIVE + 1U];
static uint16_t    l_qmax[QF_MAX_ACTIVE + 1U];   /* measurement counters */

void BSP_RegisterAo(QActive *ao, uint16_t queue_len, const char *name)
{
    Q_REQUIRE_ID(100, ao->prio <= QF_MAX_ACTIVE);
    l_ao[ao->prio] = ao;
    l_qlen[ao->prio] = queue_len;
    l_name[ao->prio] = name;
}

uint16_t BSP_QueueMaxUsed(uint8_t prio) { return (prio <= QF_MAX_ACTIVE) ? l_qmax[prio] : 0U; }
uint16_t BSP_QueueLen(uint8_t prio)     { return (prio <= QF_MAX_ACTIVE) ? l_qlen[prio] : 0U; }
const char *BSP_AoName(uint8_t prio)    { return (prio <= QF_MAX_ACTIVE) ? l_name[prio] : NULL; }

/* traceQUEUE_RECEIVE: events waiting when an AO takes one (for QSTAT) */
void BSP_TraceQueueRx(void const *q, uint32_t waiting)
{
    for (uint_fast8_t p = 1U; p <= QF_MAX_ACTIVE; p++) {
        if (l_ao[p] != NULL && (void const *)l_ao[p]->eQueue == q) {
            if (waiting > l_qmax[p]) {
                l_qmax[p] = (uint16_t)waiting;
            }
            break;
        }
    }
}

/* ======================================================================= */
/* printf: a TEXT event to Console                                          */
/* ======================================================================= */
/* -Wl,--wrap=printf.  Boot: straight to the UART.  After the start each AO
 * has its own line buffer and every full line goes to Console as TEXT. */

#define FMT_LEN 160U                      /* longest single printf: ~115 chars */
typedef struct {
    char     fmt[FMT_LEN];
    char     line[TEXT_MAX];
    uint16_t len;
} OutBuf;
static OutBuf   l_out[QF_MAX_ACTIVE + 1U];
static uint32_t l_text_lost;             /* measurement counter */

uint32_t BSP_TextLost(void) { return l_text_lost; }

static void uart_write_blocking(const char *s, uint16_t n)
{
    HAL_UART_Transmit(&huart2, (uint8_t *)s, n, HAL_MAX_DELAY);
}

int _write(int file, char *ptr, int len)
{
    (void)file;
    uart_write_blocking(ptr, (uint16_t)len);
    return len;
}

static int current_ao_prio(void)
{
    if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return -1;
    }
    TaskHandle_t const cur = xTaskGetCurrentTaskHandle();
    for (uint_fast8_t p = 1U; p <= QF_MAX_ACTIVE; p++) {
        if (l_ao[p] != NULL && l_ao[p]->thread == cur) {
            return (int)p;
        }
    }
    return -1;
}

static void flush_line(OutBuf *o, QActive *sender)
{
    (void)sender;                         /* used by QS only */
    if (o->len == 0U) {
        return;
    }
    TextEvt *t = Q_NEW_X(TextEvt, TEXT_POOL_MARGIN, TEXT_SIG);
    if (t == NULL) {
        l_text_lost++;
    } else {
        memcpy(t->text, o->line, o->len);
        t->len = o->len;
        if (!QACTIVE_POST_X(AO_Console, &t->super, CONSOLE_MARGIN, sender)) {
            l_text_lost++;                    /* the event went back to its pool */
        }
    }
    o->len = 0U;
}

int __wrap_printf(const char *fmt, ...)
{
    va_list ap;
    int prio = current_ao_prio();

    if (prio < 0) {                       /* boot, or not an AO: straight out */
        va_start(ap, fmt);
        int n = vprintf(fmt, ap);
        va_end(ap);
        return n;
    }

    OutBuf * const o = &l_out[prio];
    va_start(ap, fmt);
    int n = vsnprintf(o->fmt, sizeof(o->fmt), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return n;
    }
    uint32_t len = ((uint32_t)n < sizeof(o->fmt)) ? (uint32_t)n : sizeof(o->fmt) - 1u;
    for (uint32_t i = 0; i < len; i++) {
        char c = o->fmt[i];
        o->line[o->len++] = c;
        if (c == '\n' || o->len >= TEXT_MAX) {
            flush_line(o, l_ao[prio]);
        }
    }
    return n;
}

/* ======================================================================= */
/* USART2: receive -> CMD events, transmit for Console                      */
/* ======================================================================= */

static volatile uint32_t l_rx_bytes, l_rx_overruns, l_rx_dropped, l_rx_lines_lost;
static LineEvt *l_rx_line;               /* line being received (ISR only) */

uint32_t BSP_RxBytes(void)     { return l_rx_bytes; }
uint32_t BSP_RxOverruns(void)  { return l_rx_overruns; }
uint32_t BSP_RxDropped(void)   { return l_rx_dropped; }
uint32_t BSP_RxLinesLost(void) { return l_rx_lines_lost; }

static void rx_char(uint8_t c, BaseType_t *woken)
{
    if (c == '\r' || c == '\n') {
        if (l_rx_line != NULL) {
#if LAB5_ISR_NO_MARGIN
            QACTIVE_POST_FROM_ISR(AO_Console, &l_rx_line->super, woken, NULL);
#else
            if (!QACTIVE_POST_X_FROM_ISR(AO_Console, &l_rx_line->super, CONSOLE_MARGIN,
                                         woken, NULL)) {
                l_rx_lines_lost++;
            }
#endif
            l_rx_line = NULL;
        }
        return;
    }
    if (l_rx_line == NULL) {
#if LAB5_ISR_NO_MARGIN
        l_rx_line = Q_NEW_FROM_ISR(LineEvt, CMD_SIG);
#else
        Q_NEW_X_FROM_ISR(l_rx_line, LineEvt, 1U, CMD_SIG);
        if (l_rx_line == NULL) {
            l_rx_dropped++;               /* no event block: byte lost */
            return;
        }
#endif
        l_rx_line->len = 0U;
        l_rx_line->too_long = false;
    }
    if (l_rx_line->len < LINE_MAX - 1U) {
        l_rx_line->text[l_rx_line->len++] = (char)c;
    } else {
        l_rx_line->too_long = true;       /* Console prints "ERR line too long" */
    }
}

/* Transmit: the buffer is Console's, lent to the driver until TX_DONE. */
static const uint8_t *l_tx;
static uint16_t       l_tx_len;
static QEvt const     l_txDoneEvt = QEVT_INITIALIZER(TX_DONE_SIG);

void BSP_ConsoleTx(const char *buf, uint16_t len)
{
    if (len == 0U) {                      /* nothing to send: done at once */
        QACTIVE_POST(AO_Console, &l_txDoneEvt, NULL);
        return;
    }
    taskENTER_CRITICAL();
    l_tx = (const uint8_t *)buf;
    l_tx_len = len;
    USART2->CR1 |= USART_CR1_TXEIE;
    taskEXIT_CRITICAL();
}

void BSP_Usart2Irq(void)
{
    BaseType_t woken = pdFALSE;
    uint32_t sr = USART2->SR;

    if (sr & (USART_SR_ORE | USART_SR_RXNE)) {
        /* Reading DR clears RXNE and ORE; the byte in DR is still valid. */
        uint8_t d = (uint8_t)(USART2->DR & 0xFFu);
        if (sr & USART_SR_ORE) {
            l_rx_overruns++;
        }
        l_rx_bytes++;
        rx_char(d, &woken);
    }
    if ((USART2->CR1 & USART_CR1_TXEIE) && (sr & USART_SR_TXE)) {
        if (l_tx_len > 0U) {
            USART2->DR = *l_tx++;
            l_tx_len--;
        }
        if (l_tx_len == 0U) {
            USART2->CR1 &= ~USART_CR1_TXEIE;
            QACTIVE_POST_FROM_ISR(AO_Console, &l_txDoneEvt, &woken, NULL);
        }
    }
    portYIELD_FROM_ISR(woken);
}

void BSP_SystemReset(void)
{
    taskDISABLE_INTERRUPTS();
    /* finish a block that is still going out, byte by byte */
    while (l_tx_len > 0U) {
        while ((USART2->SR & USART_SR_TXE) == 0U) { }
        USART2->DR = *l_tx++;
        l_tx_len--;
    }
    while ((USART2->SR & USART_SR_TC) == 0U) { }
    NVIC_SystemReset();
}

/* ======================================================================= */
/* B1 (EXTI15_10) -> BUTTON                                                  */
/* ======================================================================= */

void BSP_ButtonIrq(void)
{
    BaseType_t woken = pdFALSE;
    if (__HAL_GPIO_EXTI_GET_IT(B1_Pin) != RESET) {
        __HAL_GPIO_EXTI_CLEAR_IT(B1_Pin);
        uint32_t t = DWT->CYCCNT;
        GPIOC->BSRR = GPIO_PIN_9;             /* PC9 high: event B seen (as LR3/LR4) */
        ButtonEvt *b;
        Q_NEW_X_FROM_ISR(b, ButtonEvt, 2U, BUTTON_SIG);
        if (b == NULL) {
            g_meas.btn_lost++;
        } else {
            b->t_cyc = t;
            if (!QACTIVE_POST_X_FROM_ISR(AO_Button, &b->super, 1U, &woken, NULL)) {
                g_meas.btn_lost++;
            }
        }
    }
    portYIELD_FROM_ISR(woken);
}

void BSP_ProbeButtonDone(void)
{
    GPIOC->BSRR = (uint32_t)GPIO_PIN_9 << 16U;  /* PC9 low */
}

/* ======================================================================= */
/* VSYNC (PA1, EXTI1) -> VSYNC, one event per arming                         */
/* ======================================================================= */

/* The real VSYNC pulse is 3 lines (~3.5 ms in CIF).  The camera data wires
 * put short spikes on PA1 (hundreds per second during a frame); LR4 polled
 * the pin and missed them, the interrupt does not.  So the falling edge
 * counts only after a rising edge of a pulse with a sane width. */
#define VSYNC_MIN_US   500U
#define VSYNC_MAX_US   20000U

static uint32_t s_vsync_rise;               /* DWT at the rising edge */
static bool     s_vsync_rise_ok;            /* a rising edge seen since arming */

void BSP_VsyncArm(void)
{
    taskENTER_CRITICAL();
    EXTI->PR = VSYNC_EXTI_LINE;               /* forget an edge seen while disarmed */
    s_vsync_rise_ok = false;
    EXTI->IMR |= VSYNC_EXTI_LINE;
    taskEXIT_CRITICAL();
}

void BSP_VsyncDisarm(void)
{
    taskENTER_CRITICAL();
    EXTI->IMR &= ~VSYNC_EXTI_LINE;
    taskEXIT_CRITICAL();
}

void EXTI1_IRQHandler(void)
{
    BaseType_t woken = pdFALSE;
    if (EXTI->PR & VSYNC_EXTI_LINE) {
        EXTI->PR = VSYNC_EXTI_LINE;
        uint32_t t = DWT->CYCCNT;
        if ((GPIOA->IDR & GPIO_PIN_1) != 0U) {   /* rising edge */
            s_vsync_rise = t;
            s_vsync_rise_ok = true;
            portYIELD_FROM_ISR(woken);
            return;
        }
        uint32_t w = (t - s_vsync_rise) / (SystemCoreClock / 1000000U);
        bool ok = s_vsync_rise_ok && w >= VSYNC_MIN_US && w <= VSYNC_MAX_US;
        s_vsync_rise_ok = false;
        if (!ok) {
            g_meas.vsync_glitch++;
            portYIELD_FROM_ISR(woken);
            return;
        }
        EXTI->IMR &= ~VSYNC_EXTI_LINE;        /* one event per BSP_VsyncArm() */
        VsyncEvt *v;
        Q_NEW_X_FROM_ISR(v, VsyncEvt, 2U, VSYNC_SIG);
        if (v == NULL) {
            g_meas.vsync_lost++;
        } else {
            v->t_cyc = t;
            if (!QACTIVE_POST_X_FROM_ISR(AO_Camera, &v->super, 1U, &woken, NULL)) {
                g_meas.vsync_lost++;
            }
        }
    }
    portYIELD_FROM_ISR(woken);
}

/* ======================================================================= */
/* init, QP callbacks                                                        */
/* ======================================================================= */

void BSP_Init(void)
{
    /* VSYNC: both edges on PA1 (falling = end of the VSYNC pulse = frame
     * start), masked until Camera arms it. */
    __HAL_RCC_SYSCFG_CLK_ENABLE();
    SYSCFG->EXTICR[0] &= ~SYSCFG_EXTICR1_EXTI1;   /* EXTI1 <- port A */
    EXTI->IMR  &= ~VSYNC_EXTI_LINE;
    EXTI->EMR  &= ~VSYNC_EXTI_LINE;
    EXTI->RTSR |=  VSYNC_EXTI_LINE;
    EXTI->FTSR |=  VSYNC_EXTI_LINE;
    EXTI->PR    =  VSYNC_EXTI_LINE;
    HAL_NVIC_SetPriority(EXTI1_IRQn, 6, 0);

    Platform_TraceInit();
#if LAB5_BUS_MUTEX
    BSP_BusMutexInit();
#endif
}

void QF_onStartup(void)
{
    /* The interrupts that post events start only now, when every AO exists. */
    __HAL_UART_ENABLE_IT(&huart2, UART_IT_RXNE);
    HAL_NVIC_EnableIRQ(USART2_IRQn);
    __HAL_GPIO_EXTI_CLEAR_IT(B1_Pin);
    HAL_NVIC_EnableIRQ(EXTI15_10_IRQn);
    HAL_NVIC_EnableIRQ(EXTI1_IRQn);
    Platform_TraceSetLongOpTask(AO_Camera->thread);   /* PC10: Camera running */
}

void QF_onCleanup(void)
{
}

/* A QP contract failed (queue overflow, pool exhausted, ...): say where and
 * restart. */
Q_NORETURN Q_onError(char const * const module, int_t const id)
{
    char num[12];
    int i = (int)sizeof(num) - 1;
    num[i] = '\0';
    unsigned v = (unsigned)id;
    do { num[--i] = (char)('0' + v % 10u); v /= 10u; } while (v != 0u && i > 0);

    taskDISABLE_INTERRUPTS();
    Platform_ConsoleWriteRaw("\r\nFATAL Q_onError module=");
    Platform_ConsoleWriteRaw(module);
    Platform_ConsoleWriteRaw(" id=");
    Platform_ConsoleWriteRaw(&num[i]);
    Platform_ConsoleWriteRaw(" -> reset\r\n");
    for (volatile uint32_t d = 0; d < 2000000u; d++) { }   /* let the line out */
    NVIC_SystemReset();
    for (;;) { }
}

/* ======================================================================= */
/* FreeRTOS hooks                                                            */
/* ======================================================================= */

/* Tick interrupt: QP time events, then PC11 pulse + DWT extension (as LR4). */
void vApplicationTickHook(void)
{
    BaseType_t woken = pdFALSE;
    QTIMEEVT_TICK_FROM_ISR(0U, &woken, NULL);
    Platform_TraceTick();
    portYIELD_FROM_ISR(woken);
}

/* configSUPPORT_STATIC_ALLOCATION: the idle task's memory. */
void vApplicationGetIdleTaskMemory(StaticTask_t **tcb, StackType_t **stack,
                                   configSTACK_DEPTH_TYPE *size)
{
    static StaticTask_t idle_tcb;
    static StackType_t  idle_stack[configMINIMAL_STACK_SIZE];
    *tcb = &idle_tcb;
    *stack = idle_stack;
    *size = configMINIMAL_STACK_SIZE;
}

/* ======================================================================= */
/* test build: a FreeRTOS mutex around I2C (the old way)                     */
/* ======================================================================= */
#if LAB5_BUS_MUTEX
static StaticSemaphore_t l_bus_mutex_buf;
static SemaphoreHandle_t l_bus_mutex;

static void BSP_BusMutexInit(void)
{
    l_bus_mutex = xSemaphoreCreateMutexStatic(&l_bus_mutex_buf);
}

void BSP_BusMutexLock(void)
{
    (void)xSemaphoreTake(l_bus_mutex, portMAX_DELAY);
}

void BSP_BusMutexUnlock(void)
{
    (void)xSemaphoreGive(l_bus_mutex);
}
#endif
