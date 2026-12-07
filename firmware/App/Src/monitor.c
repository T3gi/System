/**
 * @file  monitor.c
 * @brief AO Monitor (was task tick): TICK / temperature / LOAD lines every
 *        second and the measurement commands.  Keeps its own copies of
 *        TEMP, LUMA and DAMPER from the published events.
 */
#include "app.h"
#include "bsp.h"
#include "metrics.h"
#include "damper.h"
#include "platform_time.h"
#include <stdio.h>
#include <stdlib.h>

#define TICK_PERIOD_MS 1000U

typedef struct {
    QActive  super;
    QTimeEvt tickTe;
    QTimeEvt contTe;
    bool     temp_ok;
    int16_t  temp_c100;
    bool     luma_ok;
    uint8_t  luma;
    uint8_t  damper;
    uint32_t lock_until_ms;
} Monitor;

static Monitor l_monitor;
QActive * const AO_Monitor = &l_monitor.super;

static QState Monitor_initial(Monitor * const me, void const * const par);
static QState Monitor_running(Monitor * const me, QEvt const * const e);

void Monitor_ctor(void)
{
    Monitor * const me = &l_monitor;
    QActive_ctor(&me->super, Q_STATE_CAST(&Monitor_initial));
    QTimeEvt_ctorX(&me->tickTe, &me->super, MONITOR_TICK_SIG, 0U);
    QTimeEvt_ctorX(&me->contTe, &me->super, MONITOR_CONT_SIG, 0U);
    me->temp_ok = false;            /* error line until the first reading */
    me->temp_c100 = 0;
    me->luma_ok = false;            /* "lum=-" until the first frame */
    me->luma = 0U;
    me->damper = (uint8_t)DAMPER_CLOSED;
    me->lock_until_ms = 0U;
}

/* TICK line + temperature line, same format as before. */
static void tick_line(Monitor * const me)
{
    uint32_t now = Platform_GetTick();
    uint32_t lock_ms = 0U;
    if (me->lock_until_ms != 0U && (int32_t)(me->lock_until_ms - now) > 0) {
        lock_ms = me->lock_until_ms - now;
    }
    printf("TICK t=%lu rx=%lu ore=%lu drop=%lu cmds=%lu damper=%s lock_s=%lu lum=",
           (unsigned long)now,
           (unsigned long)BSP_RxBytes(),
           (unsigned long)BSP_RxOverruns(),
           (unsigned long)BSP_RxDropped(),
           (unsigned long)g_meas.cmds,
           (me->damper == (uint8_t)DAMPER_OPEN) ? "OPEN" : "CLOSED",
           (unsigned long)(lock_ms / 1000U));
    if (me->luma_ok) {
        printf("%u\r\n", (unsigned)me->luma);
    } else {
        printf("-\r\n");          /* no frame yet: 0 would look like a dark picture */
    }
    if (me->temp_ok) {
        int32_t t = me->temp_c100;
        int32_t int_part = t / 100;
        int32_t frac_part = t % 100;
        if (frac_part < 0) {
            frac_part = -frac_part;
        }
        printf("[MPU6050] Температура: %ld.%02ld °C\r\n", (long)int_part, (long)frac_part);
    } else {
        printf("[MPU6050] Помилка отримання температури!\r\n");
    }
}

static void schedule(Monitor * const me, uint32_t ms)
{
    if (ms != 0U) {
        (void)QTimeEvt_disarm(&me->contTe);
        QTimeEvt_armX(&me->contTe, MS(ms), 0U);
    }
}

static QState Monitor_initial(Monitor * const me, void const * const par)
{
    Q_UNUSED_PAR(par);
    QActive_subscribe(&me->super, TEMP_SIG);
    QActive_subscribe(&me->super, LUMA_SIG);
    QActive_subscribe(&me->super, DAMPER_SIG);
    QTimeEvt_armX(&me->tickTe, MS(TICK_PERIOD_MS), MS(TICK_PERIOD_MS));
    return Q_TRAN(&Monitor_running);
}

static QState Monitor_running(Monitor * const me, QEvt const * const e)
{
    switch (e->sig) {
    case MONITOR_TICK_SIG:
        tick_line(me);
        Metrics_Load();
        return Q_HANDLED();
    case TEMP_SIG: {
        TempEvt const * const t = Q_EVT_CAST(TempEvt);
        me->temp_ok = t->ok;
        if (t->ok) {
            me->temp_c100 = t->c100;
        }
        return Q_HANDLED();
    }
    case LUMA_SIG: {
        LumaEvt const * const l = Q_EVT_CAST(LumaEvt);
        me->luma_ok = l->ok;
        me->luma = l->luma;
        return Q_HANDLED();
    }
    case DAMPER_SIG: {
        DamperEvt const * const d = Q_EVT_CAST(DamperEvt);
        me->damper = d->state;
        me->lock_until_ms = d->lock_until_ms;
        return Q_HANDLED();
    }
    case CMD_SIG: {
        LineEvt const * const l = Q_EVT_CAST(LineEvt);
        static CmdArgs a;                 /* Monitor's own scratch */
        Cmd_Parse(&a, l->text, l->len);
        schedule(me, Metrics_Command(&a));
        return Q_HANDLED();
    }
    case MONITOR_CONT_SIG:
        schedule(me, Metrics_Continue());
        return Q_HANDLED();
    default:
        return Q_SUPER(&QHsm_top);
    }
}
