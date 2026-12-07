/**
 * @file  hog.c
 * @brief AO Hog (prio 6): only for measurements (STARVE, CSWITCH, INVERT),
 *        like the hog / csw test tasks of LR4.  Not part of the product.
 */
#include "app.h"
#include "metrics.h"
#include "platform_time.h"
#include <stdio.h>


typedef struct {
    QActive  super;
    uint32_t total_ms;
    uint32_t left_ms;
} Hog;

static Hog l_hog;
QActive * const AO_Hog = &l_hog.super;

static QState Hog_initial(Hog * const me, void const * const par);
static QState Hog_any(Hog * const me, QEvt const * const e);
static QState Hog_idle(Hog * const me, QEvt const * const e);
static QState Hog_busy(Hog * const me, QEvt const * const e);

static QEvt const chunkEvt = QEVT_INITIALIZER(HOG_CHUNK_SIG);

void Hog_ctor(void)
{
    Hog * const me = &l_hog;
    QActive_ctor(&me->super, Q_STATE_CAST(&Hog_initial));
}

static QState Hog_initial(Hog * const me, void const * const par)
{
    Q_UNUSED_PAR(par);
    return Q_TRAN(&Hog_idle);
}

static QState Hog_any(Hog * const me, QEvt const * const e)
{
    (void)me;
    switch (e->sig) {
    case CSW_PING_SIG:
        Meas_Add(&g_meas.csw, Platform_CycleCount() - Q_EVT_CAST(CountEvt)->t_cyc);
        return Q_HANDLED();
    default:
        return Q_SUPER(&QHsm_top);
    }
}

static QState Hog_idle(Hog * const me, QEvt const * const e)
{
    switch (e->sig) {
    case HOG_START_SIG:
        me->total_ms = Q_EVT_CAST(CountEvt)->n;
        if (me->total_ms == 0U) {
            me->total_ms = 1U;
        }
        me->left_ms = me->total_ms;
        QACTIVE_POST(&me->super, &chunkEvt, &me->super);
        return Q_TRAN(&Hog_busy);
    default:
        return Q_SUPER(&Hog_any);
    }
}

static QState Hog_busy(Hog * const me, QEvt const * const e)
{
    switch (e->sig) {
    case HOG_CHUNK_SIG: {
        uint32_t t0 = Platform_CycleCount();
        uint32_t cyc = 1000U * Platform_CyclesPerUs();
        while ((Platform_CycleCount() - t0) < cyc) { }      /* 1 ms of "work" */
        if (--me->left_ms > 0U) {
            QACTIVE_POST(&me->super, &chunkEvt, &me->super);
            return Q_HANDLED();
        }
        printf("STARVE done busy_ms=%lu\r\n", (unsigned long)me->total_ms);
        return Q_TRAN(&Hog_idle);
    }
    case HOG_START_SIG:                     /* already busy */
        return Q_HANDLED();
    default:
        return Q_SUPER(&Hog_any);
    }
}
