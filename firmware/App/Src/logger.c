/**
 * @file  logger.c
 * @brief AO Logger: journal FR-07, the only user of SPI2 / W25Q64.  Starts
 *        erase / program and checks BUSY every 1 ms (state busy) instead of
 *        waiting in a loop; LOG events that come meanwhile are deferred.
 */
#include "app.h"
#include "bsp.h"
#include "metrics.h"
#include "journal.h"
#include "stream.h"
#include "w25q64.h"
#include "platform_time.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFER_LEN         LOGGER_DEFER_LEN
#define POLL_MS           1U
#define ERASE_TIMEOUT_MS  1000U   /* sector erase: 45 ms typical, 400 ms max */
#define PROG_TIMEOUT_MS   50U     /* page program: 0.7 ms typical, 3 ms max  */
#define FLASHREAD_CHUNK   1024U

/* test build: wait for the flash with vTaskDelay(1) in the handler (wrong) */
#ifndef LAB5_LOGGER_BLOCKING
#define LAB5_LOGGER_BLOCKING 0
#endif
#if LAB5_LOGGER_BLOCKING
#include "FreeRTOS.h"
#include "task.h"
#endif

typedef struct {
    QActive  super;
    QTimeEvt pollTe;
    QTimeEvt timeoutTe;
    QEQueue  deferQ;
    QEvtPtr  deferSto[DEFER_LEN];

    bool     journal_ok;
    journal_op_t op;
    QActive *replyTo;
    uint32_t t_start;            /* DWT when the LOG was taken */

    /* FLASHREAD */
    uint32_t fr_addr, fr_len, fr_off, fr_crc;
    uint8_t  fr_buf[FLASHREAD_CHUNK];
} Logger;

static Logger l_logger;
QActive * const AO_Logger = &l_logger.super;

static QState Logger_initial(Logger * const me, void const * const par);
static QState Logger_ready(Logger * const me, QEvt const * const e);
static QState Logger_idle(Logger * const me, QEvt const * const e);
static QState Logger_busy(Logger * const me, QEvt const * const e);
static QState Logger_erasing(Logger * const me, QEvt const * const e);
static QState Logger_programming(Logger * const me, QEvt const * const e);
static QState Logger_streaming(Logger * const me, QEvt const * const e);

void Logger_ctor(bool journal_ok)
{
    Logger * const me = &l_logger;
    QActive_ctor(&me->super, Q_STATE_CAST(&Logger_initial));
    QTimeEvt_ctorX(&me->pollTe, &me->super, FLASH_POLL_SIG, 0U);
    QTimeEvt_ctorX(&me->timeoutTe, &me->super, FLASH_TIMEOUT_SIG, 0U);
    QEQueue_init(&me->deferQ, me->deferSto, Q_DIM(me->deferSto));
    me->journal_ok = journal_ok;
    me->replyTo = NULL;
    g_meas.logger_defer_min_free = (uint16_t)DEFER_LEN;
}

/* ---- helpers ------------------------------------------------------------------ */

static void reply(Logger * const me, QActive * const to, bool ok)
{
    (void)me;                             /* sender: used by QS only */
    if (to == NULL) {
        return;
    }
    DoneEvt * const d = Q_NEW(DoneEvt, LOG_DONE_SIG);
    d->ok = ok;
    QACTIVE_POST(to, &d->super, &me->super);
}

static void finish(Logger * const me, bool ok)
{
    if (ok) {
        g_meas.journal_written++;
        Meas_Add(&g_meas.log_time, Platform_CycleCount() - me->t_start);
    } else {
        g_meas.journal_failed++;
        printf("ERR journal write\r\n");      /* same message as before */
    }
    reply(me, me->replyTo, ok);
    me->replyTo = NULL;
}

static void defer(Logger * const me, QEvt const * const e)
{
    if (!QActive_defer(&me->super, &me->deferQ, e)) {
        g_meas.journal_deferred_lost++;
        if (e->sig == LOG_SIG) {
            reply(me, Q_EVT_CAST(LogEvt)->replyTo, false);
        } else {
            printf("ERR busy\r\n");
            printf("OK\r\n");
        }
    }
    g_meas.logger_defer_min_free = me->deferQ.nMin;
}

/* FLASHREAD: next 1 KB chunk to Console (same STRIP format as before) */
static bool flashread_chunk(Logger * const me)
{
    uint32_t n = me->fr_len - me->fr_off;
    if (n > FLASHREAD_CHUNK) {
        n = FLASHREAD_CHUNK;
    }
    int rc = w25_fast_read(me->fr_addr + me->fr_off, me->fr_buf, n);
    if (rc != 0) {
        printf("ERR fast_read rc=%d\r\n", rc);
        return false;
    }

    StripEvt * const s = Q_NEW(StripEvt, STRIP_SIG);
    memset((uint8_t *)s + sizeof(QEvt), 0, sizeof(StripEvt) - sizeof(QEvt));
    s->replyTo = &me->super;
    s->buf = me->fr_buf;
    s->marker = "STRIP";
    s->size = n;
    s->width = n;
    s->start_line = me->fr_off;
    s->lines = 1U;
    s->crc = Stream_Crc32Update(0, me->fr_buf, n);
    if (!QACTIVE_POST_X(AO_Console, &s->super, 3U, &me->super)) {
        /* Console's queue is full: read the same chunk again in 10 ms */
        QTimeEvt_armX(&me->timeoutTe, MS(10U), 0U);
        return true;
    }
    me->fr_crc = Stream_Crc32Update(me->fr_crc, me->fr_buf, n);
    me->fr_off += n;
    return true;
}

/* LOG in idle: returns the next state */
static QState start_log(Logger * const me, QEvt const * const e)
{
    LogEvt const * const l = Q_EVT_CAST(LogEvt);
    if (l->test) {                            /* QFLOOD: counted, not written */
        g_meas.journal_test++;
        return Q_HANDLED();
    }
    me->replyTo = l->replyTo;
    me->t_start = Platform_CycleCount();
    if (!me->journal_ok
        || !Journal_Prepare(l->state, l->source, l->temp_c100, l->t_ms, &me->op)) {
        finish(me, false);
        return Q_HANDLED();
    }
#if LAB5_LOGGER_BLOCKING
    /* test build only */
    if (me->op.need_erase) {
        (void)w25_erase_sector_start(me->op.addr);
        while (w25_busy()) { vTaskDelay(1); }
    }
    bool ok = (w25_page_program_start(me->op.addr, me->op.rec, JOURNAL_RECORD_SIZE) == 0);
    while (w25_busy()) { vTaskDelay(1); }
    if (ok) {
        Journal_Commit();
    }
    finish(me, ok);
    return Q_HANDLED();
#else
    if (me->op.need_erase) {
        if (w25_erase_sector_start(me->op.addr) != 0) {
            finish(me, false);
            return Q_HANDLED();
        }
        return Q_TRAN(&Logger_erasing);
    }
    if (w25_page_program_start(me->op.addr, me->op.rec, JOURNAL_RECORD_SIZE) != 0) {
        finish(me, false);
        return Q_HANDLED();
    }
    return Q_TRAN(&Logger_programming);
#endif
}

/* CMD in idle: returns the next state */
static QState logger_command(Logger * const me, QEvt const * const e)
{
    LineEvt const * const l = Q_EVT_CAST(LineEvt);
    static CmdArgs a;                         /* Logger's own scratch */
    Cmd_Parse(&a, l->text, l->len);

    if (!strcmp(a.argv[0], "FLASHREAD")) {
        if (a.argc < 3) { printf("ERR usage FLASHREAD <addr> <len>\r\n"); return Q_HANDLED(); }
        me->fr_addr = (uint32_t)strtol(a.argv[1], NULL, 0);
        me->fr_len  = (uint32_t)strtol(a.argv[2], NULL, 0);
        me->fr_off = 0U;
        me->fr_crc = 0U;
        printf("---FLASH-BEGIN addr=%lu len=%lu chunk=%lu---\r\n",
               (unsigned long)me->fr_addr, (unsigned long)me->fr_len,
               (unsigned long)FLASHREAD_CHUNK);
        if (me->fr_len == 0U) {
            printf("---FLASH-END bytes=0 crc=00000000---\r\n");
            printf("OK\r\n");
            return Q_HANDLED();
        }
        return flashread_chunk(me) ? Q_TRAN(&Logger_streaming) : Q_HANDLED();
    }
    int flash_ok = -1;
    (void)Diag_FlashCommand(&a, &flash_ok);   /* prints OK itself */
    if (flash_ok >= 0) {                      /* FINIT: PING shows flash=0/1 */
        ConsoleInfoEvt * const ci = Q_NEW(ConsoleInfoEvt, CONSOLE_INFO_SIG);
        ci->mode = -1;
        ci->flash_ok = (int8_t)flash_ok;
        (void)QACTIVE_POST_X(AO_Console, &ci->super, 3U, &me->super);
    }
    return Q_HANDLED();
}

/* ---- state machine ----------------------------------------------------------------- */

static QState Logger_initial(Logger * const me, void const * const par)
{
    Q_UNUSED_PAR(par);
    return Q_TRAN(&Logger_idle);
}

static QState Logger_ready(Logger * const me, QEvt const * const e)
{
    (void)me;
    switch (e->sig) {
    case FLASH_POLL_SIG:                      /* stale */
    case FLASH_TIMEOUT_SIG:
    case STRIP_SENT_SIG:
        return Q_HANDLED();
    default:
        return Q_SUPER(&QHsm_top);
    }
}

static QState Logger_idle(Logger * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        (void)QActive_recall(&me->super, &me->deferQ);
        return Q_HANDLED();
    case LOG_SIG: {
        QState r = start_log(me, e);
        if (r == Q_RET_HANDLED) {             /* finished at once: next deferred one */
            (void)QActive_recall(&me->super, &me->deferQ);
        }
        return r;
    }
    case CMD_SIG: {
        QState r = logger_command(me, e);
        if (r == Q_RET_HANDLED) {
            (void)QActive_recall(&me->super, &me->deferQ);
        }
        return r;
    }
    default:
        return Q_SUPER(&Logger_ready);
    }
}

static QState Logger_busy(Logger * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        QTimeEvt_armX(&me->pollTe, MS(POLL_MS), MS(POLL_MS));
        return Q_HANDLED();
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->pollTe);
        (void)QTimeEvt_disarm(&me->timeoutTe);
        return Q_HANDLED();
    case LOG_SIG:
    case CMD_SIG:
        defer(me, e);
        return Q_HANDLED();
    case FLASH_TIMEOUT_SIG:
        finish(me, false);
        return Q_TRAN(&Logger_idle);
    default:
        return Q_SUPER(&Logger_ready);
    }
}

static QState Logger_erasing(Logger * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        QTimeEvt_armX(&me->timeoutTe, MS(ERASE_TIMEOUT_MS), 0U);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->timeoutTe);
        return Q_HANDLED();
    case FLASH_POLL_SIG:
        if (w25_busy()) {
            return Q_HANDLED();
        }
        if (w25_page_program_start(me->op.addr, me->op.rec, JOURNAL_RECORD_SIZE) != 0) {
            finish(me, false);
            return Q_TRAN(&Logger_idle);
        }
        return Q_TRAN(&Logger_programming);
    default:
        return Q_SUPER(&Logger_busy);
    }
}

static QState Logger_programming(Logger * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        QTimeEvt_armX(&me->timeoutTe, MS(PROG_TIMEOUT_MS), 0U);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->timeoutTe);
        return Q_HANDLED();
    case FLASH_POLL_SIG:
        if (w25_busy()) {
            return Q_HANDLED();
        }
        Journal_Commit();
        finish(me, true);
        return Q_TRAN(&Logger_idle);
    default:
        return Q_SUPER(&Logger_busy);
    }
}

static QState Logger_streaming(Logger * const me, QEvt const * const e)
{
    switch (e->sig) {
    case LOG_SIG:
    case CMD_SIG:
        defer(me, e);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->timeoutTe);
        return Q_HANDLED();
    case FLASH_TIMEOUT_SIG:                   /* retry the chunk Console had no room for */
        return flashread_chunk(me) ? Q_HANDLED() : Q_TRAN(&Logger_idle);
    case STRIP_SENT_SIG:
        if (me->fr_off < me->fr_len) {
            if (flashread_chunk(me)) {
                return Q_HANDLED();
            }
            return Q_TRAN(&Logger_idle);      /* read error: no OK */
        }
        printf("---FLASH-END bytes=%lu crc=%08lX---\r\n",
               (unsigned long)me->fr_len, (unsigned long)me->fr_crc);
        printf("OK\r\n");
        return Q_TRAN(&Logger_idle);
    default:
        return Q_SUPER(&Logger_ready);
    }
}
