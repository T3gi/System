/**
 * @file  button.c
 * @brief AO Button: B1 press and the frame operation (was task btn in LR4).
 *        States: ready -> idle / busy, see docs/statecharts/button.puml.
 */
#include "app.h"
#include "bsp.h"
#include "metrics.h"
#include "platform_time.h"
#include <stdio.h>

/* longer than a CIF frame (~31 s) */
#ifndef CAPTURE_TIMEOUT_MS
#define CAPTURE_TIMEOUT_MS 60000U
#endif

typedef struct {
    QActive  super;
    QTimeEvt opTe;
} Button;

static Button l_button;
QActive * const AO_Button = &l_button.super;

static QState Button_initial(Button * const me, void const * const par);
static QState Button_ready(Button * const me, QEvt const * const e);
static QState Button_idle(Button * const me, QEvt const * const e);
static QState Button_busy(Button * const me, QEvt const * const e);

void Button_ctor(void)
{
    Button * const me = &l_button;
    QActive_ctor(&me->super, Q_STATE_CAST(&Button_initial));
    QTimeEvt_ctorX(&me->opTe, &me->super, OP_TIMEOUT_SIG, 0U);
}

/* Same as Process_Button_Event() before: PC9 low, latency, EVT lines. */
static void report_press(QEvt const * const e)
{
    BSP_ProbeButtonDone();
    uint32_t t_isr = Q_EVT_CAST(ButtonEvt)->t_cyc;
    uint32_t now = Platform_CycleCount();
    uint32_t latency = now - t_isr;
    uint32_t cpu = Platform_CyclesPerUs();
    Meas_Add(&g_meas.btn_latency, latency);
    printf("EVT t_us=%lu name=btn_press\r\n", (unsigned long)(t_isr / cpu));
    printf("EVT t_us=%lu name=capture_start latency_us=%lu\r\n",
           (unsigned long)(now / cpu), (unsigned long)(latency / cpu));
}

static QState Button_initial(Button * const me, void const * const par)
{
    Q_UNUSED_PAR(par);
    return Q_TRAN(&Button_idle);
}

static QState Button_ready(Button * const me, QEvt const * const e)
{
    switch (e->sig) {
    case CAPTURE_DONE_SIG:                  /* came after the timeout */
        g_meas.btn_late_done++;
        printf("EVT t_us=%lu name=late_capture_done ignored\r\n",
               (unsigned long)(Platform_CycleCount() / Platform_CyclesPerUs()));
        return Q_HANDLED();
    default:
        return Q_SUPER(&QHsm_top);
    }
}

static QState Button_idle(Button * const me, QEvt const * const e)
{
    switch (e->sig) {
    case BUTTON_SIG: {
        report_press(e);
        static QEvt const captureEvt = QEVT_INITIALIZER(CAPTURE_REQ_SIG);
        QACTIVE_POST(AO_Camera, &captureEvt, &me->super);
        return Q_TRAN(&Button_busy);
    }
    default:
        return Q_SUPER(&Button_ready);
    }
}

static QState Button_busy(Button * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        QTimeEvt_armX(&me->opTe, MS(CAPTURE_TIMEOUT_MS), 0U);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->opTe);
        return Q_HANDLED();
    case BUTTON_SIG:                        /* no second frame, as before */
        report_press(e);
        g_meas.btn_ignored++;
        return Q_HANDLED();
    case CAPTURE_DONE_SIG:
        return Q_TRAN(&Button_idle);
    case OP_TIMEOUT_SIG: {
        g_meas.btn_timeouts++;
        printf("ERR frame timeout t=%lu\r\n", (unsigned long)Platform_GetTick());
        static QEvt const cancelEvt = QEVT_INITIALIZER(CANCEL_SIG);
        QACTIVE_POST(AO_Camera, &cancelEvt, &me->super);
        return Q_TRAN(&Button_idle);
    }
    default:
        return Q_SUPER(&Button_ready);
    }
}
