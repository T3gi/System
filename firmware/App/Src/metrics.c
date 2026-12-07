/**
 * @file  metrics.c
 * @brief LR5 measurement commands (the LR4 ones + QSTAT, BUSWAIT, LATENCY),
 *        run by AO Monitor.  Measurement code, so FreeRTOS calls are allowed.
 */
#include "app.h"
#include "bsp.h"
#include "metrics.h"
#include "platform_trace.h"
#include "platform_time.h"

#include "FreeRTOS.h"
#include "task.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

volatile Meas g_meas;

#ifndef LAB5_BUS_MUTEX
#define LAB5_BUS_MUTEX 0
#endif

static const char *const k_cmds[] = {
    "TASKS", "STACK", "HEAP", "TRACE", "CSWITCH", "STARVE", "INVERT", "QFLOOD",
    "JSTAT", "QSTAT", "BUSWAIT", "LATENCY", NULL
};

bool Metrics_IsCommand(const char *verb)
{
    for (const char *const *c = k_cmds; *c != NULL; c++) {
        if (strcmp(verb, *c) == 0) return true;
    }
    return false;
}

void Metrics_Help(void)
{
    printf("  -- FreeRTOS (LR4), run by AO Monitor --\r\n");
    printf("  TASKS                      run-time stats + task list\r\n");
    printf("  STACK                      free stack per task (words) + MSP\r\n");
    printf("  HEAP                       FreeRTOS heap (LR5: not used, all static)\r\n");
    printf("  TRACE [n]                  last n context switches (DWT time)\r\n");
    printf("  CSWITCH [n]                event delivery cost to a higher-prio AO\r\n");
    printf("  STARVE <ms>                prio-6 AO posts itself work for ms\r\n");
    printf("  INVERT [n]                 Camera: n I2C reads, Hog: CPU\r\n");
    printf("  QFLOOD [n]                 n journal records without waiting\r\n");
    printf("  JSTAT                      journal counters\r\n");
    printf("  -- QP/C (LR5) --\r\n");
    printf("  QSTAT                      AO queues, defer queues, event pools, losses\r\n");
    printf("  BUSWAIT [R]                Sensor bus wait + period (R = reset)\r\n");
    printf("  LATENCY [R]                event B latency EXTI -> Button (R = reset)\r\n");
    printf("  BUSLOAD [n]                Camera: n SCCB reads through Bus\r\n");
    printf("  BUSFAIL [n]                Bus: next n transfers fail\r\n");
}

static uint32_t cyc_to_us(uint32_t cyc)
{
    return cyc / Platform_CyclesPerUs();
}

static void print_stat(const char *name, volatile MeasStat const *s)
{
    if (s->n == 0U) {
        printf("STAT name=%s n=0\r\n", name);
        return;
    }
    printf("STAT name=%s n=%lu min_us=%lu avg_us=%lu max_us=%lu\r\n", name,
           (unsigned long)s->n, (unsigned long)cyc_to_us(s->min_cyc),
           (unsigned long)cyc_to_us((uint32_t)(s->sum_cyc / s->n)),
           (unsigned long)cyc_to_us(s->max_cyc));
}

static void stat_reset(volatile MeasStat *s)
{
    s->n = 0U;
    s->min_cyc = 0U;
    s->max_cyc = 0U;
    s->sum_cyc = 0U;
}

/* ---- LOAD --------------------------------------------------------------------- */

void Metrics_Load(void)
{
    static uint64_t prev_total, prev_idle;
    uint64_t total = Platform_RtosStatsCounter();
    uint64_t idle  = ulTaskGetIdleRunTimeCounter();
    uint64_t dt = total - prev_total;
    uint64_t di = idle - prev_idle;
    prev_total = total;
    prev_idle  = idle;
    if (dt == 0U) {
        return;
    }
    unsigned busy = (unsigned)(100u - (unsigned)((di * 100u) / dt));
    printf("LOAD pct=%u%%\r\n", busy);
}

/* ---- TASKS, STACK, HEAP ------------------------------------------------------------- */

static TaskStatus_t s_st[16];            /* Monitor's own scratch */

static char state_letter(eTaskState s)
{
    switch (s) {
    case eRunning:   return 'X';
    case eReady:     return 'R';
    case eBlocked:   return 'B';
    case eSuspended: return 'S';
    case eDeleted:   return 'D';
    default:         return '?';
    }
}

/* Same two tables as in LR4.  vTaskGetRunTimeStats / vTaskList need the heap,
 * which we do not have, so the tables are printed here. */
static void cmd_tasks(void)
{
    uint64_t total = 0U;
    UBaseType_t n = uxTaskGetSystemState(s_st, 16, NULL);
    for (UBaseType_t i = 0; i < n; i++) {
        total += s_st[i].ulRunTimeCounter;
    }
    printf("TASKS runtime (name abs_cycles pct)\r\n");
    for (UBaseType_t i = 0; i < n; i++) {
        uint64_t c = s_st[i].ulRunTimeCounter;
        unsigned pct = (total != 0U) ? (unsigned)((c * 100U) / total) : 0U;
        char num[24];                         /* newlib-nano printf has no %llu */
        int k = (int)sizeof(num) - 1;
        num[k] = '\0';
        do { num[--k] = (char)('0' + (unsigned)(c % 10U)); c /= 10U; } while (c != 0U && k > 0);
        if (pct == 0U && s_st[i].ulRunTimeCounter != 0U) {
            printf("%-11s\t%s\t\t<1%%\r\n", s_st[i].pcTaskName, &num[k]);
        } else {
            printf("%-11s\t%s\t\t%u%%\r\n", s_st[i].pcTaskName, &num[k], pct);
        }
    }
    printf("TASKS list (name state prio free_words num)\r\n");
    for (UBaseType_t i = 0; i < n; i++) {
        printf("%-11s\t%c\t%u\t%u\t%u\r\n", s_st[i].pcTaskName,
               state_letter(s_st[i].eCurrentState), (unsigned)s_st[i].uxCurrentPriority,
               (unsigned)s_st[i].usStackHighWaterMark, (unsigned)s_st[i].xTaskNumber);
    }
}

static void cmd_stack(void)
{
    TaskStatus_t *st = s_st;
    UBaseType_t n = uxTaskGetSystemState(st, 16, NULL);
    for (UBaseType_t i = 0; i < n; i++) {
        printf("STACK task=%s prio=%u free_min_words=%u free_min_bytes=%u\r\n",
               st[i].pcTaskName, (unsigned)st[i].uxCurrentPriority,
               (unsigned)st[i].usStackHighWaterMark,
               (unsigned)st[i].usStackHighWaterMark * 4u);
    }
    printf("STACK task=MSP reserved=%lu used_peak=%lu\r\n",
           (unsigned long)Platform_MspReservedBytes(),
           (unsigned long)Platform_MspUsedBytes());
}

static void cmd_heap(void)
{
    /* no FreeRTOS heap in LR5, everything is static */
    printf("HEAP free=0 min_ever_free=0 total=0 used_peak=0 static=1\r\n");
}

/* ---- QSTAT ---------------------------------------------------------------------------- */

static void cmd_qstat(void)
{
    for (uint8_t p = 9U; p >= 1U; p--) {
        const char *name = BSP_AoName(p);
        if (name != NULL) {
            printf("QUEUE %s max_used=%u/%u\r\n", name,
                   (unsigned)BSP_QueueMaxUsed(p), (unsigned)BSP_QueueLen(p));
        }
    }
    printf("DEFER Console min_free=%u/%u\r\n", (unsigned)g_meas.defer_min_free,
           (unsigned)CONSOLE_DEFER_LEN);
    printf("DEFER Logger min_free=%u/%u\r\n", (unsigned)g_meas.logger_defer_min_free,
           (unsigned)LOGGER_DEFER_LEN);
    for (uint8_t pool = POOL_SMALL; pool <= POOL_TEXT; pool++) {
        unsigned total = (unsigned)QF_getPoolUse(pool) + (unsigned)QF_getPoolFree(pool);
        printf("POOL %u min_free=%u/%u\r\n", (unsigned)pool,
               (unsigned)QF_getPoolMin(pool), total);
    }
    printf("LOST lines=%lu logs=%lu\r\n",
           (unsigned long)BSP_RxLinesLost(), (unsigned long)BSP_TextLost());
    printf("LOST defer=%lu journal=%lu btn=%lu vsync=%lu\r\n",
           (unsigned long)g_meas.defer_lost, (unsigned long)g_meas.journal_deferred_lost,
           (unsigned long)g_meas.btn_lost, (unsigned long)g_meas.vsync_lost);
    printf("CAMERA samples=%lu vsync_late=%lu vsync_glitch=%lu\r\n",
           (unsigned long)g_meas.samples, (unsigned long)g_meas.vsync_late,
           (unsigned long)g_meas.vsync_glitch);    print_stat("strip_capture", &g_meas.strip_capture);
    print_stat("log_time", &g_meas.log_time);
}

/* ---- TRACE ---------------------------------------------------------------------------- */

/* At most 32 lines at once (LR4 allowed 128): more would not fit the TEXT pool. */
#define TRACE_MAX 32U

static void cmd_trace(uint32_t n)
{
    static platform_trace_t t[TRACE_MAX];
    if (n == 0U || n > TRACE_MAX) {
        n = TRACE_MAX;
    }
    Platform_TraceFreeze(true);
    uint32_t got = Platform_TraceRead(t, n);
    Platform_TraceFreeze(false);
    uint32_t cpu = Platform_RtosCyclesPerUs();
    for (uint32_t i = 0; i < got; i++) {
        uint32_t dt = (i == 0U) ? 0U : (t[i].cycles - t[i - 1U].cycles) / cpu;
        printf("TRC t_us=%lu dt_us=%lu task=%s\r\n",
               (unsigned long)(t[i].cycles / cpu), (unsigned long)dt,
               pcTaskGetName((TaskHandle_t)t[i].task));
    }
}

/* ---- CSWITCH -------------------------------------------------------------------------- */

static void cmd_cswitch(uint32_t n)
{
    if (n == 0U || n > 1000U) {
        n = 100U;
    }
    stat_reset(&g_meas.csw);
    for (uint32_t i = 0; i < n; i++) {
        CountEvt * const e = Q_NEW(CountEvt, CSW_PING_SIG);
        e->n = i;
        e->t_cyc = Platform_CycleCount();
        QACTIVE_POST(AO_Hog, &e->super, AO_Monitor);   /* Hog (6) runs right here */
    }
    volatile MeasStat const *s = &g_meas.csw;
    uint32_t cpu = Platform_CyclesPerUs();
    uint32_t avg = (s->n != 0U) ? (uint32_t)(s->sum_cyc / s->n) : 0U;
    printf("CSWITCH n=%lu min_cyc=%lu avg_cyc=%lu max_cyc=%lu min_ns=%lu avg_ns=%lu max_ns=%lu\r\n",
           (unsigned long)s->n, (unsigned long)s->min_cyc, (unsigned long)avg,
           (unsigned long)s->max_cyc, (unsigned long)(s->min_cyc * 1000u / cpu),
           (unsigned long)(avg * 1000u / cpu), (unsigned long)(s->max_cyc * 1000u / cpu));
}

/* ---- STARVE, INVERT ---------------------------------------------------------------------- */

static void hog_start(uint32_t ms)
{
    CountEvt * const e = Q_NEW(CountEvt, HOG_START_SIG);
    e->n = ms;
    e->t_cyc = 0U;
    QACTIVE_POST(AO_Hog, &e->super, AO_Monitor);
}

/* INVERT: Camera (prio 1) loads the I2C bus with n reads, 200 ms later Hog
 * (prio 6) takes the CPU for 1.5 s.  Then BUSWAIT shows Sensor's bus wait. */
#define INVERT_HOG_DELAY_MS  200U
#define INVERT_HOG_MS       1500U
static bool s_invert_pending;

static void invert_start(uint32_t n)
{
    if (n == 0U) {
        n = 3000U;
    }
    stat_reset(&g_meas.bus_wait);
    LineEvt * const l = Q_NEW(LineEvt, CMD_SIG);
    l->too_long = false;
    int len = snprintf(l->text, sizeof(l->text), "BUSLOAD %lu", (unsigned long)n);
    l->len = (uint8_t)((len > 0) ? len : 0);
    QACTIVE_POST(AO_Camera, &l->super, AO_Monitor);
    printf("INVERT started load=%lu hog_ms=%u after_ms=%u mode=%s\r\n",
           (unsigned long)n, INVERT_HOG_MS, INVERT_HOG_DELAY_MS,
           LAB5_BUS_MUTEX ? "mutex" : "owner");
    s_invert_pending = true;
}

/* ---- QFLOOD, JSTAT, BUSWAIT, LATENCY ---------------------------------------------------- */

static void cmd_qflood(uint32_t n)
{
    if (n == 0U || n > 1000U) {
        n = 32U;
    }
    uint32_t ok = 0, dropped = 0;
    for (uint32_t i = 0; i < n; i++) {
        LogEvt * const l = Q_NEW(LogEvt, LOG_SIG);
        memset((uint8_t *)l + sizeof(QEvt), 0, sizeof(LogEvt) - sizeof(QEvt));
        l->replyTo = NULL;
        l->test = true;
        if (QACTIVE_POST_X(AO_Logger, &l->super, 1U, AO_Monitor)) ok++;
        else dropped++;
    }
    printf("QFLOOD sent=%lu queued=%lu dropped=%lu queue_len=%u\r\n",
           (unsigned long)n, (unsigned long)ok, (unsigned long)dropped,
           (unsigned)BSP_QueueLen(PRIO_LOGGER));
}

static void cmd_buswait(bool reset)
{
    printf("BUSWAIT mode=%s\r\n", LAB5_BUS_MUTEX ? "mutex" : "owner");
    print_stat("bus_wait", &g_meas.bus_wait);
    print_stat("sensor_period", &g_meas.period);
    printf("SENSOR ok=%lu fail=%lu busy=%lu faults=%lu\r\n",
           (unsigned long)g_meas.sensor_ok, (unsigned long)g_meas.sensor_fail,
           (unsigned long)g_meas.sensor_busy, (unsigned long)g_meas.sensor_faults);
    printf("BUS xfers=%lu errors=%lu faults=%lu\r\n",
           (unsigned long)g_meas.bus_xfers, (unsigned long)g_meas.bus_errors,
           (unsigned long)g_meas.bus_faults);
    if (reset) {
        stat_reset(&g_meas.bus_wait);
        stat_reset(&g_meas.period);
    }
}

/* ---- dispatch ------------------------------------------------------------------------------ */

uint32_t Metrics_Command(const CmdArgs *a)
{
    const char *v = a->argv[0];
    uint32_t a1 = (a->argc > 1) ? (uint32_t)strtoul(a->argv[1], NULL, 0) : 0U;
    bool r = (a->argc > 1) && (a->argv[1][0] == 'R' || a->argv[1][0] == 'r');

    if (!strcmp(v, "TASKS")) {
        cmd_tasks();
    } else if (!strcmp(v, "STACK")) {
        cmd_stack();
    } else if (!strcmp(v, "HEAP")) {
        cmd_heap();
    } else if (!strcmp(v, "QSTAT")) {
        cmd_qstat();
    } else if (!strcmp(v, "TRACE")) {
        cmd_trace(a1);
    } else if (!strcmp(v, "CSWITCH")) {
        cmd_cswitch(a1);
    } else if (!strcmp(v, "STARVE")) {
        /* max 5 s, so the queues of the starved AOs do not overflow */
        uint32_t ms = a1 ? a1 : 2000U;
        hog_start((ms > 5000U) ? 5000U : ms);
    } else if (!strcmp(v, "INVERT")) {
        invert_start(a1);
        printf("OK\r\n");
        return INVERT_HOG_DELAY_MS;
    } else if (!strcmp(v, "QFLOOD")) {
        cmd_qflood(a1);
    } else if (!strcmp(v, "JSTAT")) {
        printf("JOURNAL written=%lu failed=%lu test=%lu btn_ignored=%lu\r\n",
               (unsigned long)g_meas.journal_written, (unsigned long)g_meas.journal_failed,
               (unsigned long)g_meas.journal_test, (unsigned long)g_meas.btn_ignored);
    } else if (!strcmp(v, "BUSWAIT")) {
        cmd_buswait(r);
    } else if (!strcmp(v, "LATENCY")) {
        print_stat("btn_latency", &g_meas.btn_latency);
        printf("BUTTON ignored=%lu lost=%lu timeouts=%lu late_done=%lu\r\n",
               (unsigned long)g_meas.btn_ignored, (unsigned long)g_meas.btn_lost,
               (unsigned long)g_meas.btn_timeouts, (unsigned long)g_meas.btn_late_done);
        if (r) {
            stat_reset(&g_meas.btn_latency);
        }
    }
    printf("OK\r\n");
    return 0U;
}

uint32_t Metrics_Continue(void)
{
    if (s_invert_pending) {
        s_invert_pending = false;
        hog_start(INVERT_HOG_MS);
    }
    return 0U;
}
