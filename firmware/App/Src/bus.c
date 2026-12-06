/**
 * @file  bus.c
 * @brief AO Bus: the only user of I2C1 (MPU6050 + camera SCCB), instead of
 *        the I2C mutex of LR4.  Clients send BUS_REQ and get BUS_DONE back.
 *        After 3 errors in a row: state fault, I2C restart.
 */
#include "app.h"
#include "bsp.h"
#include "metrics.h"
#include "mpu6050.h"
#include "ov7670.h"
#include "ov7670_capture.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Q_DEFINE_THIS_MODULE("bus")

#define BUS_FAULT_AFTER   3U      /* failures in a row */
#define BUS_RECOVER_MS  100U

/* test build: Bus waits inside its handler (wrong on purpose) */
#ifndef LAB5_BUS_DELAY_MS
#define LAB5_BUS_DELAY_MS 0
#endif
#if LAB5_BUS_DELAY_MS > 0
#include "platform_time.h"
#endif

typedef struct {
    QActive  super;
    QTimeEvt recoverTe;
    uint8_t  fails;               /* failed transfers in a row */
    uint32_t inject;              /* BUSFAIL: transfers that will fail on purpose */
} Bus;

static Bus l_bus;
QActive * const AO_Bus = &l_bus.super;

static QState Bus_initial(Bus * const me, void const * const par);
static QState Bus_serving(Bus * const me, QEvt const * const e);
static QState Bus_fault(Bus * const me, QEvt const * const e);

void Bus_ctor(void)
{
    Bus * const me = &l_bus;
    QActive_ctor(&me->super, Q_STATE_CAST(&Bus_initial));
    QTimeEvt_ctorX(&me->recoverTe, &me->super, BUS_RECOVER_SIG, 0U);
    me->fails = 0U;
    me->inject = 0U;
}

static void reply(Bus * const me, BusReqEvt const * const req, bool ok, int32_t value)
{
    (void)me;                                       /* sender: used by QS only */
    Q_REQUIRE_ID(100, req->replyTo != NULL);        /* a request must say who waits */
    BusDoneEvt * const d = Q_NEW(BusDoneEvt, BUS_DONE_SIG);
    d->ok = ok;
    d->value = value;
    d->op = req->op;
    QACTIVE_POST(req->replyTo, &d->super, &me->super);
}

/* One transfer.  Returns true on success, the result in *value. */
static bool transfer(Bus * const me, BusReqEvt const * const req, int32_t *value)
{
    *value = 0;
#if LAB5_BUS_DELAY_MS > 0
    Platform_DelayMs(LAB5_BUS_DELAY_MS);           /* test build only */
#endif
    if (me->inject > 0U) {                          /* BUSFAIL: simulated fault */
        me->inject--;
        return false;
    }
    switch (req->op) {
    case BUS_OP_MPU_TEMP: {
        float t = 0.0f;
        if (!MPU6050_ReadTemperature(&t)) {
            return false;
        }
        *value = (int32_t)(t * 100.0f);
        return true;
    }
    case BUS_OP_SCCB_READ: {
        int v = OV7670_ReadReg(req->reg);
        *value = v;
        return v >= 0;
    }
    case BUS_OP_SCCB_WRITE:
        return OV7670_WriteReg(req->reg, req->val) == 0;
    case BUS_OP_CAM_CONFIG:
        ov7670_configure(req->val);                 /* prints the MODE line */
        return true;
    default:
        return false;
    }
}

static void bus_command(Bus * const me, QEvt const * const e)
{
    LineEvt const * const l = Q_EVT_CAST(LineEvt);
    static CmdArgs a;                               /* Bus's own scratch */
    Cmd_Parse(&a, l->text, l->len);

    if (!strcmp(a.argv[0], "BUSFAIL")) {            /* simulated bus errors */
        me->inject = (a.argc > 1) ? (uint32_t)strtoul(a.argv[1], NULL, 0) : 3U;
        printf("BUSFAIL next=%lu transfers fail\r\n", (unsigned long)me->inject);
        printf("OK\r\n");
    } else {
        (void)Diag_SccbCommand(&a);   /* prints OK itself */
    }
}

/* ---- state machine ---------------------------------------------------------- */

static QState Bus_initial(Bus * const me, void const * const par)
{
    Q_UNUSED_PAR(par);
    return Q_TRAN(&Bus_serving);
}

static QState Bus_serving(Bus * const me, QEvt const * const e)
{
    switch (e->sig) {
    case BUS_REQ_SIG: {
        BusReqEvt const * const req = Q_EVT_CAST(BusReqEvt);
        int32_t value;
        bool ok = transfer(me, req, &value);
        g_meas.bus_xfers++;
        reply(me, req, ok, value);
        if (ok) {
            me->fails = 0U;
            return Q_HANDLED();
        }
        g_meas.bus_errors++;
        if (++me->fails >= BUS_FAULT_AFTER) {
            return Q_TRAN(&Bus_fault);
        }
        return Q_HANDLED();
    }
    case CMD_SIG:
        bus_command(me, e);
        return Q_HANDLED();
    default:
        return Q_SUPER(&QHsm_top);
    }
}

static QState Bus_fault(Bus * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        g_meas.bus_faults++;
        printf("BUS fault after %u errors, restarting I2C\r\n", (unsigned)me->fails);
        (void)OV7670_BusSelect(0, 3);               /* bus recovery + I2C init (HAL) */
        QTimeEvt_armX(&me->recoverTe, MS(BUS_RECOVER_MS), 0U);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->recoverTe);
        me->fails = 0U;
        return Q_HANDLED();
    case BUS_REQ_SIG:                               /* answer at once: nobody waits */
        reply(me, Q_EVT_CAST(BusReqEvt), false, 0);
        return Q_HANDLED();
    case BUS_RECOVER_SIG:
        printf("BUS recovered\r\n");
        return Q_TRAN(&Bus_serving);
    case CMD_SIG:
        printf("ERR bus fault\r\n");
        printf("OK\r\n");
        return Q_HANDLED();
    default:
        return Q_SUPER(&QHsm_top);
    }
}
