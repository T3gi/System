/**
 * @file  controller.c
 * @brief AO Controller: damper (FR-02, 03, 05, 06), LED (FR-08), journal
 *        requests (FR-07).  States: operating -> automatic / locked; the
 *        5 min lock is the state locked (in LR4 a time stamp + a mutex).
 */
#include "app.h"
#include "bsp.h"
#include "damper.h"
#include "vision.h"
#include "servo.h"
#include "platform_board.h"
#include "platform_time.h"
#include <stdio.h>

#define DAMPER_CLOSED_DEG   0     /* servo angle of a closed damper */
#define DAMPER_OPEN_DEG    90     /* FR-02: open = 90 degrees */
#define LED_BLINK_MS      500     /* FR-08: one blink phase after a journal write */
#define LED_BLINK_PHASES    4     /* opposite, new state, opposite, new state */

/* test build: extra work in the LUMA handler, ms */
#ifndef LAB5_CTRL_BUSY_MS
#define LAB5_CTRL_BUSY_MS 0
#endif

typedef struct {
    QActive  super;
    QTimeEvt lockTe;
    QTimeEvt blinkTe;
    bool     journal_ok;
    int16_t  temp_c100;       /* last good temperature, written to the journal */
    uint8_t  blink_left;      /* LED phases still to show, 0 = no blinking */
} Controller;

static Controller l_ctrl;
QActive * const AO_Controller = &l_ctrl.super;

static QState Controller_initial(Controller * const me, void const * const par);
static QState Controller_operating(Controller * const me, QEvt const * const e);
static QState Controller_automatic(Controller * const me, QEvt const * const e);
static QState Controller_locked(Controller * const me, QEvt const * const e);

void Controller_ctor(bool journal_ok)
{
    Controller * const me = &l_ctrl;
    QActive_ctor(&me->super, Q_STATE_CAST(&Controller_initial));
    QTimeEvt_ctorX(&me->lockTe, &me->super, LOCK_TIMEOUT_SIG, 0U);
    QTimeEvt_ctorX(&me->blinkTe, &me->super, BLINK_SIG, 0U);
    me->journal_ok = journal_ok;
    me->temp_c100 = 0;
    me->blink_left = 0U;
}

/* ---- helpers -------------------------------------------------------------------- */

static void led_show(Controller * const me)
{
    bool open = (Damper_State() == DAMPER_OPEN);
    if (me->blink_left == 0U) {
        Platform_LedSet(open);
        return;
    }
    uint8_t phase = (uint8_t)(LED_BLINK_PHASES - me->blink_left);
    Platform_LedSet((phase % 2U == 0U) ? !open : open);
}

static void publish_damper(Controller * const me, uint32_t lock_until_ms)
{
    (void)me;                             /* sender: used by QS only */
    DamperEvt * const d = Q_NEW(DamperEvt, DAMPER_SIG);
    d->state = (uint8_t)Damper_State();
    d->source = (uint8_t)Damper_LastSource();
    d->lock_until_ms = lock_until_ms;
    QACTIVE_PUBLISH(&d->super, &me->super);
}

/* The damper has just changed: servo, DAMPER line, journal (FR-07), LED. */
static void damper_changed(Controller * const me, uint32_t lock_until_ms)
{
    uint32_t now = Platform_GetTick();
    const char *state = "CLOSED";
    const char *source = "TEMP";

    if (Damper_State() == DAMPER_OPEN) {
        Servo_SetAngle(DAMPER_OPEN_DEG);
        state = "OPEN";
    } else {
        Servo_SetAngle(DAMPER_CLOSED_DEG);
    }
    if (Damper_LastSource() == DAMPER_SRC_CAMERA) {
        source = "CAMERA";
    }
    printf("DAMPER %s src=%s t=%lu\r\n", state, source, (unsigned long)now);
    publish_damper(me, lock_until_ms);

    if (me->journal_ok) {
        LogEvt * const l = Q_NEW(LogEvt, LOG_SIG);
        l->replyTo = &me->super;
        l->t_ms = now;
        l->temp_c100 = me->temp_c100;
        l->state = (uint8_t)Damper_State();
        l->source = (uint8_t)Damper_LastSource();
        l->test = false;
        if (!QACTIVE_POST_X(AO_Logger, &l->super, 1U, &me->super)) {
            printf("ERR journal write\r\n");      /* Logger queue full */
        }
        /* FR-08: blink twice after a journal write */
        (void)QTimeEvt_disarm(&me->blinkTe);
        me->blink_left = LED_BLINK_PHASES;
        QTimeEvt_armX(&me->blinkTe, MS(LED_BLINK_MS), MS(LED_BLINK_MS));
    }
    led_show(me);
}

/* ---- state machine ------------------------------------------------------------------ */

static QState Controller_initial(Controller * const me, void const * const par)
{
    Q_UNUSED_PAR(par);
    QActive_subscribe(&me->super, TEMP_SIG);
    QActive_subscribe(&me->super, LUMA_SIG);
    led_show(me);
    return Q_TRAN(&Controller_automatic);
}

static QState Controller_operating(Controller * const me, QEvt const * const e)
{
    switch (e->sig) {
    case TEMP_SIG: {                        /* substates decide; here only remember */
        TempEvt const * const t = Q_EVT_CAST(TempEvt);
        if (t->ok) {
            me->temp_c100 = t->c100;
        }
        return Q_HANDLED();
    }
    case LUMA_SIG: {                        /* FR-05: hand over the lens */
#if LAB5_CTRL_BUSY_MS > 0
        {   /* test build only */
            uint32_t t0 = Platform_GetTick();
            while (Platform_GetTick() - t0 < LAB5_CTRL_BUSY_MS) { }
        }
#endif
        LumaEvt const * const l = Q_EVT_CAST(LumaEvt);
        if (!l->ok || !Vision_Update(l->luma)) {
            return Q_HANDLED();
        }
        uint32_t now = Platform_GetTick();
        (void)Damper_OnCameraTrigger(now);
        damper_changed(me, now + DAMPER_LOCK_MS);
        return Q_TRAN(&Controller_locked);  /* from locked too: restarts FR-06 */
    }
    case BLINK_SIG:
        if (me->blink_left > 0U) {
            me->blink_left--;
        }
        if (me->blink_left == 0U) {
            (void)QTimeEvt_disarm(&me->blinkTe);
        }
        led_show(me);
        return Q_HANDLED();
    case LOG_DONE_SIG:
        if (!Q_EVT_CAST(DoneEvt)->ok) {
            printf("ERR journal write\r\n");
        }
        return Q_HANDLED();
    default:
        return Q_SUPER(&QHsm_top);
    }
}

static QState Controller_automatic(Controller * const me, QEvt const * const e)
{
    switch (e->sig) {
    case TEMP_SIG: {                        /* FR-02, FR-03 */
        TempEvt const * const t = Q_EVT_CAST(TempEvt);
        if (!t->ok) {
            return Q_HANDLED();
        }
        me->temp_c100 = t->c100;
        if (Damper_OnTemperature(t->c100, Platform_GetTick())) {
            damper_changed(me, 0U);
        }
        return Q_HANDLED();
    }
    default:
        return Q_SUPER(&Controller_operating);
    }
}

static QState Controller_locked(Controller * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:                       /* FR-06 */
        QTimeEvt_armX(&me->lockTe, MS(DAMPER_LOCK_MS), 0U);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->lockTe);
        return Q_HANDLED();
    case LOCK_TIMEOUT_SIG:
        publish_damper(me, 0U);             /* lock_s back to 0 on the TICK line */
        return Q_TRAN(&Controller_automatic);
    /* TEMP: handled by the superstate (remembered, no decision) */
    default:
        return Q_SUPER(&Controller_operating);
    }
}
