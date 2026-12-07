/**
 * @file  console.c
 * @brief AO Console: the only user of USART2.  printf() of other AOs comes
 *        here as TEXT events, a frame strip as STRIP (sent one base64 line
 *        per step).  Command lines come as CMD and go to the AO that owns
 *        the resource.  TX is interrupt driven (TX_DONE).
 */
#include "app.h"
#include "bsp.h"
#include "metrics.h"
#include "stream.h"
#include "ov7670.h"
#include <stdio.h>
#include <string.h>

Q_DEFINE_THIS_MODULE("console")

#define DEFER_LEN   CONSOLE_DEFER_LEN   /* > TEXT pool: a deferred event is never lost */
#define TX_BUF_LEN  160U
#define POST_MARGIN 3U          /* room kept for TX_DONE, STRIP_NEXT and recall */

typedef enum { STRIP_HEADER, STRIP_BODY, STRIP_END, STRIP_DONE } StripPhase;

typedef struct {
    QActive  super;

    QEQueue  deferQ;
    QEvtPtr  deferSto[DEFER_LEN];

    char     tx[TX_BUF_LEN];    /* handed to the driver until TX_DONE */

    /* the strip being sent (copied from STRIP; the buffer stays with its owner) */
    bool       strip_active;
    StripPhase phase;
    uint32_t   off;
    StripEvt   strip;

    int8_t   mode;              /* camera mode for PING, from CONSOLE_INFO */
    int8_t   flash_ok;          /* FINIT result for PING, from CONSOLE_INFO */
    bool     reset_pending;
} Console;

static Console l_console;
QActive * const AO_Console = &l_console.super;

static QState Console_initial(Console * const me, void const * const par);
static QState Console_active(Console * const me, QEvt const * const e);
static QState Console_idle(Console * const me, QEvt const * const e);
static QState Console_sending(Console * const me, QEvt const * const e);

void Console_ctor(void)
{
    Console * const me = &l_console;
    QActive_ctor(&me->super, Q_STATE_CAST(&Console_initial));
    QEQueue_init(&me->deferQ, me->deferSto, Q_DIM(me->deferSto));
    me->strip_active = false;
    me->mode = (int8_t)ov7670_current_mode();
    me->flash_ok = 0;           /* 0 until FINIT */
    me->reset_pending = false;
    g_meas.defer_min_free = (uint16_t)DEFER_LEN;
}

/* ---- helpers -------------------------------------------------------------- */

static void send_text(Console * const me, TextEvt const * const t)
{
    uint16_t n = t->len;
    if (n > TX_BUF_LEN) {
        n = TX_BUF_LEN;
    }
    memcpy(me->tx, t->text, n);
    BSP_ConsoleTx(me->tx, n);
}

/* Prepare the next line of the strip in me->tx.  Returns its length, or 0 when
 * the strip is finished (then STRIP_SENT has been posted). */
static uint16_t strip_next_line(Console * const me)
{
    StripEvt const * const s = &me->strip;
    int n = 0;

    switch (me->phase) {
    case STRIP_HEADER:
        n = snprintf(me->tx, sizeof(me->tx),
                     "---%s-BEGIN w=%lu start=%lu lines=%lu bytes=%d crc=%08lX "
                     "got=%lu drop=%lu linemin=%lu linemax=%lu short=%lu---\r\n",
                     s->marker, (unsigned long)s->width, (unsigned long)s->start_line,
                     (unsigned long)s->lines, (int)s->size, (unsigned long)s->crc,
                     (unsigned long)s->got, (unsigned long)s->drop,
                     (unsigned long)s->line_min, (unsigned long)s->line_max,
                     (unsigned long)s->short_lines);
        me->phase = (s->size > 0u) ? STRIP_BODY : STRIP_END;
        break;
    case STRIP_BODY: {
        uint32_t chunk = s->size - me->off;
        if (chunk > STREAM_B64_LINE_BYTES) {
            chunk = STREAM_B64_LINE_BYTES;
        }
        uint32_t col = Stream_B64Encode(s->buf + me->off, chunk, me->tx);
        me->tx[col++] = '\r';
        me->tx[col++] = '\n';
        n = (int)col;
        me->off += chunk;
        if (me->off >= s->size) {
            me->phase = STRIP_END;
        }
        break;
    }
    case STRIP_END:
        n = snprintf(me->tx, sizeof(me->tx), "---%s-END---\r\n", s->marker);
        me->phase = STRIP_DONE;
        break;
    case STRIP_DONE:
    default: {
        me->strip_active = false;
        DoneEvt * const d = Q_NEW(DoneEvt, STRIP_SENT_SIG);
        d->ok = true;
        QACTIVE_POST(s->replyTo, &d->super, &me->super);
        return 0U;
    }
    }
    if (n < 0) {
        n = 0;
    } else if (n > (int)sizeof(me->tx)) {
        n = (int)sizeof(me->tx);
    }
    return (uint16_t)n;
}

/* What to do when the transmitter is free: a deferred event first (TEXT lines
 * from other AOs go between base64 lines), otherwise the next strip line. */
static void console_next(Console * const me)
{
    if (QActive_recall(&me->super, &me->deferQ)) {
        return;
    }
    if (me->strip_active) {
        static QEvt const nextEvt = QEVT_INITIALIZER(STRIP_NEXT_SIG);
        QACTIVE_POST(&me->super, &nextEvt, &me->super);
    } else if (me->reset_pending) {
        BSP_SystemReset();          /* "RESET" and "OK" are out */
    }
}

static void defer(Console * const me, QEvt const * const e)
{
    if (!QActive_defer(&me->super, &me->deferQ, e)) {
        g_meas.defer_lost++;
    }
    g_meas.defer_min_free = me->deferQ.nMin;   /* QEQueue keeps the running minimum */
}

/* ---- commands ---------------------------------------------------------------- */

static void cmd_modes(void)
{
    for (unsigned i = 0; i < ov7670_mode_count(); i++) {
        const ov7670_mode_t *m = ov7670_mode_info((int)i);
        printf("MODEDEF %u %s %ux%u\r\n", i, m->name, m->width, m->height);
    }
}

static bool is_camera_verb(const char *v)
{
    return !strcmp(v, "MODE") || !strcmp(v, "STRIP") || !strcmp(v, "FRAME")
        || !strcmp(v, "SNAP") || Diag_IsCamera(v);
}

static bool is_flash_verb(const char *v)
{
    return Diag_IsFlash(v) || !strcmp(v, "FLASHREAD");
}

/* Forward the command event to the owner of its resource. */
static void forward(Console * const me, QActive * const owner, QEvt const * const e)
{
    (void)me;                             /* sender: used by QS only */
    if (!QACTIVE_POST_X(owner, e, 2U, &me->super)) {
        printf("ERR busy\r\n");
        printf("OK\r\n");
    }
}

static void handle_command(Console * const me, QEvt const * const e)
{
    LineEvt const * const l = Q_EVT_CAST(LineEvt);

    if (l->too_long) {
        printf("ERR line too long\r\n");
        return;
    }
    g_meas.cmds++;
    /* Echo what we actually parsed (a mangled command is then obvious). */
    printf("CMD [%.*s]\r\n", (int)l->len, l->text);

    static CmdArgs a;            /* Console's own scratch */
    Cmd_Parse(&a, l->text, l->len);
    if (a.argc == 0) {
        return;
    }
    const char *v = a.argv[0];

    if (!strcmp(v, "PING")) {
        const ov7670_mode_t *m = ov7670_mode_info(me->mode);
        printf("PONG build=%s %s mode=%d %s flash=%d rx=%lu ore=%lu cmds=%lu\r\n",
               __DATE__, __TIME__, me->mode, (m != NULL) ? m->name : "?", me->flash_ok,
               (unsigned long)BSP_RxBytes(), (unsigned long)BSP_RxOverruns(),
               (unsigned long)g_meas.cmds);
        printf("OK\r\n");
    } else if (!strcmp(v, "HELP") || !strcmp(v, "?")) {
        Console_Help();
        printf("OK\r\n");
    } else if (!strcmp(v, "MODES")) {
        cmd_modes();
        printf("OK\r\n");
    } else if (!strcmp(v, "RESET")) {
        printf("RESET\r\nOK\r\n");
        me->reset_pending = true;
    } else if (is_camera_verb(v)) {
        forward(me, AO_Camera, e);
    } else if (Diag_IsSccb(v) || !strcmp(v, "BUSFAIL")) {
        forward(me, AO_Bus, e);
    } else if (is_flash_verb(v)) {
        forward(me, AO_Logger, e);
    } else if (Metrics_IsCommand(v)) {
        forward(me, AO_Monitor, e);
    } else {
        printf("ERR unknown '%s'\r\n", v);
        printf("OK\r\n");
    }
}

void Console_Help(void)
{
    printf("COMMANDS\r\n");
    printf("  PING                       -> PONG\r\n");
    printf("  ID                         read PID/VER over SCCB\r\n");
    printf("  MODE <n>                   0=VGA 1=CIF 2=QVGA 3=QCIF_BUILTIN\r\n");
    printf("                             4=QCIF_LINUX 5=CIF_FULLWIN 6=QVGA_FULLWIN\r\n");
    printf("                             7=VGA_FULLARRAY 656x488\r\n");
    printf("  MODES                      list modes\r\n");
    printf("  PROBE                      measure real HREF/PCLK geometry\r\n");
    printf("  FREEZE | AUTO              latch / release AEC+AGC+AWB\r\n");
    printf("  RD <reg>                   read register (hex)\r\n");
    printf("  SCCB [n] [attempts]        select back-end 0=HAL 1=HAL_MEM 2=BITBANG\r\n");
    printf("  SCCBTEST [n|-1] [reads] [attempts] [stopwait]  reliability test\r\n");
    printf("  WR <reg> <val>             write register (hex)\r\n");
    printf("  WIN <hs> <he> <vs> <ve>    set hardware window (decimal)\r\n");
    printf("  SNAP                       ONE frame, 2x2 averaged -> 176x144\r\n");
    printf("  FRAME [lineBytes] [lines] [verify]  capture+stream a whole frame\r\n");
    printf("  STRIP <lineBytes> <start> <lines>   capture + base64 one strip\r\n");
    printf("  DUP <lineBytes>            report duplicate-line distance\r\n");
    printf("  WARM <n>                   discard n frames\r\n");
    printf("  -- W25Q64 SPI flash on SPI2 (CS=PB12 SCK=PB13 MISO=PB14 MOSI=PB15) --\r\n");
    printf("  FINIT [0..7]               bring up SPI2 (0=21MHz .. 4=1.3MHz, default 4)\r\n");
    printf("  FID | FSTATUS | FSPEED <n> JEDEC id / status / clock\r\n");
    printf("  FTEST [addr]               erase+program+verify one page\r\n");
    printf("  FERASE [blocks]            erase N x 64KB (VGA frame needs 10)\r\n");
    printf("  FDUMP [addr] [len]         hex dump\r\n");
    printf("  FLASHREAD <addr> <len>     stream a range base64+CRC\r\n");
    printf("  RESET                      reboot the MCU\r\n");
    Metrics_Help();
}

/* ---- state machine ---------------------------------------------------------------- */

static QState Console_initial(Console * const me, void const * const par)
{
    Q_UNUSED_PAR(par);
    return Q_TRAN(&Console_idle);
}

/* active: commands are handled at once in both substates; they only post
 * events, the UART is touched in idle/sending. */
static QState Console_active(Console * const me, QEvt const * const e)
{
    switch (e->sig) {
    case CMD_SIG:
        handle_command(me, e);
        return Q_HANDLED();
    case CONSOLE_INFO_SIG: {
        ConsoleInfoEvt const * const ci = Q_EVT_CAST(ConsoleInfoEvt);
        if (ci->mode >= 0) {
            me->mode = ci->mode;
        }
        if (ci->flash_ok >= 0) {
            me->flash_ok = ci->flash_ok;
        }
        return Q_HANDLED();
    }
    default:
        return Q_SUPER(&QHsm_top);
    }
}

/* idle: the transmitter is free */
static QState Console_idle(Console * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        console_next(me);
        return Q_HANDLED();
    case TEXT_SIG:
        send_text(me, Q_EVT_CAST(TextEvt));
        return Q_TRAN(&Console_sending);
    case STRIP_SIG:
        me->strip = *Q_EVT_CAST(StripEvt);   /* copy: the event is gone after this step */
        Q_ASSERT_ID(200, me->strip.replyTo != NULL);
        me->strip_active = true;
        me->phase = STRIP_HEADER;
        me->off = 0U;
        BSP_ConsoleTx(me->tx, strip_next_line(me));
        return Q_TRAN(&Console_sending);
    case STRIP_NEXT_SIG: {
        if (!me->strip_active) {
            return Q_HANDLED();               /* stale: nothing to do */
        }
        uint16_t n = strip_next_line(me);
        if (n == 0U) {                        /* strip finished */
            console_next(me);
            return Q_HANDLED();
        }
        BSP_ConsoleTx(me->tx, n);
        return Q_TRAN(&Console_sending);
    }
    default:
        return Q_SUPER(&Console_active);
    }
}

/* sending: the driver owns me->tx; everything that needs the UART waits */
static QState Console_sending(Console * const me, QEvt const * const e)
{
    switch (e->sig) {
    case TEXT_SIG:
    case STRIP_SIG:
    case STRIP_NEXT_SIG:
        defer(me, e);
        return Q_HANDLED();
    case TX_DONE_SIG:
        return Q_TRAN(&Console_idle);
    default:
        return Q_SUPER(&Console_active);
    }
}
