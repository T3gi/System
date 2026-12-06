/**
 * @file  sensor.c
 * @brief AO Sensor: MPU6050 temperature once a second (FR-01), read through
 *        AO Bus, published as TEMP.  Also measures the period and the bus wait.
 */
#include "app.h"
#include "bsp.h"
#include "metrics.h"
#include "platform_time.h"
#include <stdio.h>

#define SENSOR_PERIOD_MS   1000U  /* FR-01 */
#define SENSOR_RETRY_MS     100U
#define SENSOR_FAULT_AFTER    3U  /* failed periods in a row */

/* test build: read the MPU6050 directly under a mutex (old way) */
#ifndef LAB5_BUS_MUTEX
#define LAB5_BUS_MUTEX 0
#endif
#if LAB5_BUS_MUTEX
#include "mpu6050.h"
void BSP_BusMutexLock(void);
void BSP_BusMutexUnlock(void);
#endif

typedef struct {
    QActive  super;
    QTimeEvt tickTe;
    QTimeEvt retryTe;
    uint8_t  fails;
    bool     pending;        /* fault: a retry is waiting for BUS_DONE */
    uint32_t t_req;          /* DWT when BUS_REQ was posted */
    uint32_t t_tick;         /* DWT of the previous SENSOR_TICK */
} Sensor;

static Sensor l_sensor;
QActive * const AO_Sensor = &l_sensor.super;

static QState Sensor_initial(Sensor * const me, void const * const par);
static QState Sensor_operating(Sensor * const me, QEvt const * const e);
static QState Sensor_idle(Sensor * const me, QEvt const * const e);
static QState Sensor_waiting(Sensor * const me, QEvt const * const e);
static QState Sensor_fault(Sensor * const me, QEvt const * const e);

void Sensor_ctor(void)
{
    Sensor * const me = &l_sensor;
    QActive_ctor(&me->super, Q_STATE_CAST(&Sensor_initial));
    QTimeEvt_ctorX(&me->tickTe, &me->super, SENSOR_TICK_SIG, 0U);
    QTimeEvt_ctorX(&me->retryTe, &me->super, SENSOR_RETRY_SIG, 0U);
    me->fails = 0U;
    me->pending = false;
    me->t_tick = 0U;
}

/* ---- helpers ---------------------------------------------------------------- */

static void tick_stats(Sensor * const me)
{
    uint32_t now = Platform_CycleCount();
    if (me->t_tick != 0U) {
        Meas_Add(&g_meas.period, now - me->t_tick);
    }
    me->t_tick = now;
}

static void publish_temp(Sensor * const me, bool ok, int32_t c100)
{
    (void)me;                             /* sender: used by QS only */
    TempEvt * const t = Q_NEW(TempEvt, TEMP_SIG);
    t->ok = ok;
    t->c100 = (int16_t)c100;
    QACTIVE_PUBLISH(&t->super, &me->super);
}

static void request(Sensor * const me)
{
    BusReqEvt * const r = Q_NEW(BusReqEvt, BUS_REQ_SIG);
    r->replyTo = &me->super;
    r->op = BUS_OP_MPU_TEMP;
    r->reg = 0U;
    r->val = 0U;
    me->t_req = Platform_CycleCount();
    QACTIVE_POST(AO_Bus, &r->super, &me->super);
}

/* BUS_DONE arrived: record the wait, return the result. */
static bool take_reply(Sensor * const me, QEvt const * const e, int32_t *c100)
{
    BusDoneEvt const * const d = Q_EVT_CAST(BusDoneEvt);
    Meas_Add(&g_meas.bus_wait, Platform_CycleCount() - me->t_req);
    *c100 = d->value;
    if (d->ok) {
        g_meas.sensor_ok++;
    } else {
        g_meas.sensor_fail++;
    }
    return d->ok;
}

/* ---- state machine -------------------------------------------------------------- */

static QState Sensor_initial(Sensor * const me, void const * const par)
{
    Q_UNUSED_PAR(par);
    QTimeEvt_armX(&me->tickTe, MS(SENSOR_PERIOD_MS), MS(SENSOR_PERIOD_MS));
    return Q_TRAN(&Sensor_idle);
}

static QState Sensor_operating(Sensor * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        me->fails = 0U;
        return Q_HANDLED();
    default:
        return Q_SUPER(&QHsm_top);
    }
}

static QState Sensor_idle(Sensor * const me, QEvt const * const e)
{
    switch (e->sig) {
    case SENSOR_TICK_SIG:
        tick_stats(me);
#if LAB5_BUS_MUTEX
        {   /* test build only */
            float t = 0.0f;
            me->t_req = Platform_CycleCount();
            BSP_BusMutexLock();
            bool ok = MPU6050_ReadTemperature(&t);
            BSP_BusMutexUnlock();
            Meas_Add(&g_meas.bus_wait, Platform_CycleCount() - me->t_req);
            if (ok) { g_meas.sensor_ok++; } else { g_meas.sensor_fail++; }
            publish_temp(me, ok, (int32_t)(t * 100.0f));
        }
        return Q_HANDLED();
#else
        request(me);
        return Q_TRAN(&Sensor_waiting);
#endif
    default:
        return Q_SUPER(&Sensor_operating);
    }
}

static QState Sensor_waiting(Sensor * const me, QEvt const * const e)
{
    switch (e->sig) {
    case BUS_DONE_SIG: {
        int32_t c100;
        bool ok = take_reply(me, e, &c100);
        publish_temp(me, ok, c100);
        if (ok) {
            me->fails = 0U;
            return Q_TRAN(&Sensor_idle);
        }
        if (++me->fails >= SENSOR_FAULT_AFTER) {
            return Q_TRAN(&Sensor_fault);
        }
        return Q_TRAN(&Sensor_idle);
    }
    case SENSOR_TICK_SIG:                 /* the previous reading is still pending */
        tick_stats(me);
        g_meas.sensor_busy++;
        return Q_HANDLED();
    default:
        return Q_SUPER(&Sensor_operating);
    }
}

static QState Sensor_fault(Sensor * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        g_meas.sensor_faults++;
        printf("SENSOR fault t=%lu\r\n", (unsigned long)Platform_GetTick());
        me->pending = false;
        QTimeEvt_armX(&me->retryTe, MS(SENSOR_RETRY_MS), MS(SENSOR_RETRY_MS));
        return Q_HANDLED();
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->retryTe);
        printf("SENSOR recovered t=%lu\r\n", (unsigned long)Platform_GetTick());
        return Q_HANDLED();
    case SENSOR_TICK_SIG:                 /* keep the 1 s rhythm of TEMP for the TICK line */
        tick_stats(me);
        publish_temp(me, false, 0);
        return Q_HANDLED();
    case SENSOR_RETRY_SIG:
        if (!me->pending) {
            me->pending = true;
            request(me);
        }
        return Q_HANDLED();
    case BUS_DONE_SIG: {
        int32_t c100;
        me->pending = false;
        if (take_reply(me, e, &c100)) {
            publish_temp(me, true, c100);
            return Q_TRAN(&Sensor_idle);
        }
        return Q_HANDLED();
    }
    default:
        return Q_SUPER(&QHsm_top);
    }
}
