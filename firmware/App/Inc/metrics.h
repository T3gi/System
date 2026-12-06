/**
 * @file  metrics.h
 * @brief LR5 measurement counters.  Each field is written by one AO (or ISR)
 *        and only read by the measurement commands.
 */
#ifndef METRICS_H
#define METRICS_H

#include <stdint.h>

typedef struct {
    uint32_t n;
    uint32_t min_cyc;
    uint32_t max_cyc;
    uint64_t sum_cyc;
} MeasStat;

static inline void Meas_Add(volatile MeasStat *s, uint32_t cyc)
{
    if (s->n == 0u || cyc < s->min_cyc) s->min_cyc = cyc;
    if (cyc > s->max_cyc) s->max_cyc = cyc;
    s->sum_cyc += cyc;
    s->n++;
}

typedef struct {
    /* Console */
    uint32_t cmds;            /* command lines received                  */
    uint32_t defer_lost;      /* events that did not fit the defer queue */
    uint16_t defer_min_free;  /* lowest free space of Console's defer queue */

    /* Button */
    MeasStat btn_latency;     /* EXTI ISR -> BUTTON handled (cycles)     */
    uint32_t btn_ignored;     /* presses while a frame was being sent    */
    uint32_t btn_late_done;   /* CAPTURE_DONE that came after the timeout */
    uint32_t btn_timeouts;    /* OP_TIMEOUT                              */

    /* ISRs (bsp.c) */
    uint32_t btn_lost;        /* EXTI: no event or no queue room         */
    uint32_t vsync_lost;      /* EXTI1: no event or no queue room        */

    /* Sensor */
    MeasStat bus_wait;        /* BUS_REQ posted -> BUS_DONE received     */
    MeasStat period;          /* SENSOR_TICK to SENSOR_TICK              */
    uint32_t sensor_ok;
    uint32_t sensor_fail;
    uint32_t sensor_busy;     /* tick while the previous read was pending */
    uint32_t sensor_faults;   /* entries into the fault state            */

    /* Bus */
    uint32_t bus_xfers;
    uint32_t bus_errors;
    uint32_t bus_faults;      /* entries into the fault state            */
    uint32_t bus_fail_inject; /* BUSFAIL: transfers still to fail        */

    /* Logger */
    uint32_t journal_written;
    uint32_t journal_failed;
    uint32_t journal_test;
    uint32_t journal_deferred_lost;
    uint16_t logger_defer_min_free;
    MeasStat log_time;        /* LOG received -> record written          */

    /* Camera */
    uint32_t vsync_late;      /* VSYNC handled too late, frame skipped   */
    uint32_t vsync_glitch;    /* short spike on VSYNC, ignored           */
    uint32_t samples;         /* brightness samples published            */
    MeasStat strip_capture;   /* one strip read (IRQs off)               */

    /* Hog */
    MeasStat csw;             /* post -> handler start, higher priority  */
} Meas;

extern volatile Meas g_meas;

#endif /* METRICS_H */
