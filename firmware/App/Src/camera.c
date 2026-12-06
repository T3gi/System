/**
 * @file  camera.c
 * @brief AO Camera: the only user of the OV7670 port and the frame buffer
 *        (was tasks camera + frame with a semaphore in LR4).  Brightness
 *        samples (FR-04) and the frame transfer.  The start of a frame comes
 *        as a VSYNC event from the EXTI1 interrupt instead of a wait loop.
 *        States: docs/statecharts/camera.puml ("home" = sampling or absent).
 */
#include "app.h"
#include "bsp.h"
#include "metrics.h"
#include "stream.h"
#include "vision.h"
#include "ov7670.h"
#include "ov7670_capture.h"
#include "platform_time.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CAMERA_PAUSE_MS       500U   /* FR-04: pause between samples */
#define CAMERA_SAMPLE_LINES     8U   /* lines used for brightness (~16 ms, IRQs off) */
#define CAMERA_ERR_BROKEN     (-7)   /* lines missing or short: not a real picture */
#define SYNC_TIMEOUT_MS      2000U
#define MODE_SETTLE_MS       1200U   /* AEC/AGC/AWB convergence after MODE */
#define MODE_WARM_FRAMES        3U
#define RETRY_MS               10U   /* Console queue full: post the strip again */
#define VSYNC_LATE_US        1000U   /* later than this the first lines may be gone */
#define DEFER_LEN               4U

/* test build: the whole frame in one step */
#ifndef LAB5_FRAME_ONE_STEP
#define LAB5_FRAME_ONE_STEP 0
#endif
/* test build: BUSLOAD under a mutex (old way) */
#ifndef LAB5_BUS_MUTEX
#define LAB5_BUS_MUTEX 0
#endif
#if LAB5_BUS_MUTEX
void BSP_BusMutexLock(void);
void BSP_BusMutexUnlock(void);
#endif

typedef enum { JOB_BUTTON, JOB_FRAME, JOB_STRIP, JOB_SNAP } JobKind;

typedef struct {
    QActive  super;
    QTimeEvt sampleTe;
    QTimeEvt syncTe;
    QTimeEvt settleTe;
    QTimeEvt retryTe;
    QEQueue  deferQ;
    QEvtPtr  deferSto[DEFER_LEN];

    bool     present;
    int      mode;            /* current mode (Camera's own copy) */
    int      last_err;        /* last sample error, printed once */

    /* streaming job */
    JobKind  job;
    uint32_t lb;              /* bytes per line */
    uint32_t width;
    uint32_t total;           /* lines in the frame */
    uint32_t y;               /* first line of the current strip */
    uint32_t n;               /* lines in the current strip */
    bool     verify;          /* FRAME ... verify: one more strip at the end */
    bool     verifying;
    uint32_t frame_crc;
    uint32_t frame_bytes;
    StripEvt pending;         /* strip waiting for room in Console's queue */

    /* MODE */
    int      mode_target;
    uint8_t  warm_left;

    /* BUSLOAD */
    uint32_t load_left;
    uint32_t load_err;
    uint32_t load_n;
    uint32_t load_t0;
} Camera;

static Camera l_camera;
QActive * const AO_Camera = &l_camera.super;

static QState Camera_initial(Camera * const me, void const * const par);
static QState Camera_active(Camera * const me, QEvt const * const e);
static QState Camera_absent(Camera * const me, QEvt const * const e);
static QState Camera_sampling(Camera * const me, QEvt const * const e);
static QState Camera_pause(Camera * const me, QEvt const * const e);
static QState Camera_waitSync(Camera * const me, QEvt const * const e);
static QState Camera_streaming(Camera * const me, QEvt const * const e);
static QState Camera_stripSync(Camera * const me, QEvt const * const e);
static QState Camera_stripSend(Camera * const me, QEvt const * const e);
static QState Camera_configuring(Camera * const me, QEvt const * const e);
static QState Camera_loading(Camera * const me, QEvt const * const e);

void Camera_ctor(bool camera_ok)
{
    Camera * const me = &l_camera;
    QActive_ctor(&me->super, Q_STATE_CAST(&Camera_initial));
    QTimeEvt_ctorX(&me->sampleTe, &me->super, SAMPLE_TMO_SIG, 0U);
    QTimeEvt_ctorX(&me->syncTe,   &me->super, SYNC_TMO_SIG, 0U);
    QTimeEvt_ctorX(&me->settleTe, &me->super, SETTLE_TMO_SIG, 0U);
    QTimeEvt_ctorX(&me->retryTe,  &me->super, RETRY_TMO_SIG, 0U);
    QEQueue_init(&me->deferQ, me->deferSto, Q_DIM(me->deferSto));
    me->present = camera_ok;
    me->mode = ov7670_current_mode();
    me->last_err = 0;
}

/* ---- VSYNC ---------------------------------------------------------------- */

static void vsync_arm(Camera * const me)
{
    BSP_VsyncArm();
    QTimeEvt_armX(&me->syncTe, MS(SYNC_TIMEOUT_MS), 0U);
}

static void vsync_disarm(Camera * const me)
{
    BSP_VsyncDisarm();
    (void)QTimeEvt_disarm(&me->syncTe);
}

/* VSYNC came late (another AO was running), the first lines may be gone:
 * wait for the next frame. */
static bool vsync_late(QEvt const * const e)
{
    uint32_t age = Platform_CycleCount() - Q_EVT_CAST(VsyncEvt)->t_cyc;
    if (age <= VSYNC_LATE_US * Platform_CyclesPerUs()) {
        return false;
    }
    g_meas.vsync_late++;
    BSP_VsyncArm();
    return true;
}

/* ---- helpers ----------------------------------------------------------------- */

static QState go_home(Camera * const me)
{
    return me->present ? Q_TRAN(&Camera_sampling) : Q_TRAN(&Camera_absent);
}

/* Read one strip right after VSYNC, with timing for the metrics. */
static int read_strip(uint32_t lb, uint32_t y, uint32_t n)
{
    uint32_t t0 = Platform_CycleCount();
    int got = OV7670_CaptureStripNow(lb, y, n);
    Meas_Add(&g_meas.strip_capture, Platform_CycleCount() - t0);
    return got;
}

/* FR-04, FR-05: brightness of the top 8 lines (old App_CameraRun). */
static void sample(Camera * const me)
{
    const ov7670_mode_t *m = ov7670_mode_info(me->mode);
    int got = read_strip((uint32_t)m->width * 2u, 0, CAMERA_SAMPLE_LINES);
    if (got >= 0) {
        /* Missing bytes are padded with zeros, which would look like a hand. */
        ov7670_capture_stats_t st = OV7670_LastCapture();
        if (st.lines != CAMERA_SAMPLE_LINES || st.dropouts != 0 || st.short_lines != 0) {
            got = CAMERA_ERR_BROKEN;
        }
    }
    LumaEvt * const l = Q_NEW(LumaEvt, LUMA_SIG);
    if (got < 0) {
        if (got != me->last_err) {         /* print once, not twice a second */
            printf("ERR camera frame ret=%d mode=%s\r\n", got, m->name);
        }
        me->last_err = got;
        l->ok = false;
        l->luma = 0U;
    } else {
        me->last_err = 0;
        l->ok = true;
        l->luma = Vision_MeanLuma(OV7670_Buffer(), (uint32_t)got);
        g_meas.samples++;
    }
    QACTIVE_PUBLISH(&l->super, &me->super);
}

/* Hand the buffer to Console.  If its queue is full, try again in 10 ms. */
static void post_strip(Camera * const me)
{
    StripEvt * const s = Q_NEW(StripEvt, STRIP_SIG);
    StripEvt const keep = me->pending;
    memcpy((uint8_t *)s + sizeof(QEvt), (uint8_t const *)&keep + sizeof(QEvt),
           sizeof(StripEvt) - sizeof(QEvt));
    if (!QACTIVE_POST_X(AO_Console, &s->super, 3U, &me->super)) {
        QTimeEvt_armX(&me->retryTe, MS(RETRY_MS), 0U);
    }
}

static void prepare_strip(Camera * const me, const char *marker, int got,
                          uint32_t width, uint32_t start, uint32_t lines)
{
    ov7670_capture_stats_t st = OV7670_LastCapture();
    StripEvt * const p = &me->pending;
    p->replyTo = &me->super;
    p->buf = OV7670_Buffer();
    p->marker = marker;
    p->size = (uint32_t)got;
    p->width = width;
    p->start_line = start;
    p->lines = lines;
    p->crc = Stream_Crc32Update(0, OV7670_Buffer(), (uint32_t)got);
    p->got = st.lines;
    p->drop = st.dropouts;
    p->line_min = st.line_min;
    p->line_max = st.line_max;
    p->short_lines = st.short_lines;
}

static void job_end_report(bool ok)
{
    /* "capture_done" pairs with "capture_start" in scripts/log_analyzer.py */
    printf("EVT t_us=%lu name=capture_done ok=%d t=%lu\r\n",
           (unsigned long)(Platform_CycleCount() / Platform_CyclesPerUs()), ok ? 1 : 0,
           (unsigned long)Platform_GetTick());
}

/* End of a job.  Failed FRAME/STRIP/SNAP: no "OK" (as before); B1 frame: always OK. */
static void job_finish(Camera * const me, bool ok)
{
    if (me->job == JOB_FRAME && ok) {
        printf("---FRAME-END bytes=%lu crc=%08lX---\r\n",
               (unsigned long)me->frame_bytes, (unsigned long)me->frame_crc);
    }
    if (ok || me->job == JOB_BUTTON) {
        printf("OK\r\n");
    }
    if (me->job == JOB_BUTTON) {
        job_end_report(ok);
        DoneEvt * const d = Q_NEW(DoneEvt, CAPTURE_DONE_SIG);
        d->ok = ok;
        QACTIVE_POST(AO_Button, &d->super, &me->super);
    }
}

/* Start a frame job (B1 or FRAME).  Returns false if the geometry is bad. */
static void start_frame(Camera * const me, JobKind job, uint32_t lb, uint32_t total, bool verify)
{
    const ov7670_mode_t *m = ov7670_mode_info(me->mode);
    me->job = job;
    me->lb = lb;
    me->width = lb / 2u;
    me->total = total;
    me->y = 0U;
    me->verify = verify;
    me->verifying = false;
    me->frame_crc = 0U;
    me->frame_bytes = 0U;
    if (job == JOB_BUTTON) {
        printf("BUTTON capture mode=%s %ux%u\r\n", m->name, m->width, m->height);
    } else {
        uint32_t nstrips = (total + STRIP_LINES - 1u) / STRIP_LINES;
        printf("---FRAME-BEGIN w=%lu h=%lu strip=%u strips=%lu mode=%d %s---\r\n",
               (unsigned long)me->width, (unsigned long)total,
               (unsigned)STRIP_LINES, (unsigned long)nstrips, me->mode, m->name);
    }
}

/* VSYNC in stripSync: read the strip and hand it to Console.  Returns false
 * when the job ended with an error. */
static bool frame_strip(Camera * const me)
{
    me->n = me->total - me->y;
    if (me->n > STRIP_LINES) {
        me->n = STRIP_LINES;
    }
    if (me->verifying) {
        me->n = (me->total > STRIP_LINES) ? STRIP_LINES : me->total;
    }
    uint32_t y = me->verifying ? 0U : me->y;
    int got = read_strip(me->lb, y, me->n);

    if (me->job == JOB_STRIP) {
        printf("DBG strip ret=%d\r\n", got);
        if (got < 0) { printf("ERR strip %d\r\n", got); return false; }
        ov7670_capture_stats_t st = OV7670_LastCapture();
        printf("STRIPINFO lines=%lu dropouts=%lu bytes=%d\r\n",
               (unsigned long)st.lines, (unsigned long)st.dropouts, got);
        if (st.dropouts != 0) { printf("ERR dropouts\r\n"); return false; }
        prepare_strip(me, "STRIP", got, me->width, y, me->n);
        return true;
    }
    if (got < 0) {
        if (me->job == JOB_BUTTON) {
            printf("ERR strip %d\r\n", got);
        } else if (me->verifying) {
            printf("DBG verify strip failed ret=%d\r\n", got);
            me->verifying = false;           /* still close the frame */
            me->y = me->total;
            return true;
        } else {
            ov7670_capture_stats_t st = OV7670_LastCapture();
            printf("ERR frame strip start=%lu ret=%d lines=%lu drop=%lu\r\n",
                   (unsigned long)y, got, (unsigned long)st.lines,
                   (unsigned long)st.dropouts);
        }
        return false;
    }
    if (me->verifying) {
        prepare_strip(me, "VERIFY", got, me->width, 0U, me->n);
        return true;
    }
    if (me->job == JOB_FRAME) {
        me->frame_crc = Stream_Crc32Update(me->frame_crc, OV7670_Buffer(), (uint32_t)got);
        me->frame_bytes += (uint32_t)got;
    }
    prepare_strip(me, "STRIP", got, me->width, y, me->n);
    return true;
}

#if LAB5_FRAME_ONE_STEP
/* test build: all strips in one step (CRC only, nothing streamed) */
static void frame_one_step(Camera * const me)
{
    for (me->y = 0U; me->y < me->total; me->y += STRIP_LINES) {
        uint32_t n = me->total - me->y;
        if (n > STRIP_LINES) n = STRIP_LINES;
        int got = OV7670_CaptureStrip(me->lb, me->y, n);
        uint32_t crc = (got > 0) ? Stream_Crc32Update(0, OV7670_Buffer(), (uint32_t)got) : 0U;
        printf("STRIPCRC start=%lu ret=%d crc=%08lX\r\n", (unsigned long)me->y, got,
               (unsigned long)crc);
    }
}
#endif

/* ---- commands (diagnostics that need the camera port) ------------------------------ */

/* Returns the next state, or Q_HANDLED() if the command finished here. */
static QState camera_command(Camera * const me, QEvt const * const e)
{
    LineEvt const * const l = Q_EVT_CAST(LineEvt);
    static CmdArgs a;                         /* Camera's own scratch */
    Cmd_Parse(&a, l->text, l->len);
    char *const *argv = a.argv;
    int argc = a.argc;
    const ov7670_mode_t *m = ov7670_mode_info(me->mode);

    if (!strcmp(argv[0], "MODE")) {
        if (argc < 2) { printf("ERR usage MODE <n>\r\n"); return Q_HANDLED(); }
        int n = (int)strtol(argv[1], NULL, 0);
        if (n < 0 || n >= (int)ov7670_mode_count()) {
            printf("ERR bad mode\r\n"); return Q_HANDLED();
        }
        me->mode_target = n;
        return Q_TRAN(&Camera_configuring);
    }
    if (!strcmp(argv[0], "BUSLOAD")) {
        me->load_n = (argc >= 2) ? (uint32_t)strtoul(argv[1], NULL, 0) : 5000U;
        if (me->load_n == 0U) me->load_n = 1U;
        return Q_TRAN(&Camera_loading);
    }
    if (!strcmp(argv[0], "FRAME")) {
        uint32_t lb    = (argc >= 2) ? (uint32_t)strtol(argv[1], NULL, 0)
                                     : (uint32_t)m->width * 2u;
        uint32_t total = (argc >= 3) ? (uint32_t)strtol(argv[2], NULL, 0)
                                     : (uint32_t)m->height;
        if (lb == 0 || lb > MAX_LINE_BYTES || total == 0) {
            printf("ERR frame bad geometry lb=%lu lines=%lu\r\n",
                   (unsigned long)lb, (unsigned long)total);
            return Q_HANDLED();
        }
        start_frame(me, JOB_FRAME, lb, total,
                    (argc >= 4) && (strtol(argv[3], NULL, 0) != 0));
        return Q_TRAN(&Camera_stripSync);
    }
    if (!strcmp(argv[0], "STRIP")) {
        if (argc < 4) {
            printf("ERR usage STRIP <lineBytes> <start> <lines>\r\n");
            return Q_HANDLED();
        }
        me->job = JOB_STRIP;
        me->lb = (uint32_t)strtol(argv[1], NULL, 0);
        me->width = me->lb / 2u;
        me->y = (uint32_t)strtol(argv[2], NULL, 0);
        me->total = me->y + (uint32_t)strtol(argv[3], NULL, 0);
        me->verify = false;
        me->verifying = false;
        printf("DBG strip enter lb=%lu start=%lu n=%lu\r\n", (unsigned long)me->lb,
               (unsigned long)me->y, (unsigned long)(me->total - me->y));
        return Q_TRAN(&Camera_stripSync);
    }
    if (!strcmp(argv[0], "SNAP")) {
        /* One frame averaged 2x2 in the MCU (blocking, as before). */
        uint32_t shortlines = 0;
        int got = OV7670_Snapshot(m->width, &shortlines);
        if (got < 0) {
            printf("ERR snap ret=%d (mode %s is %ux%u; need %ux%u)\r\n",
                   got, m->name, m->width, m->height, SNAP_W * 2u, SNAP_H * 2u);
            return Q_HANDLED();
        }
        printf("SNAPINFO out=%ux%u from=%ux%u bytes=%d short=%lu\r\n",
               (unsigned)SNAP_W, (unsigned)SNAP_H, m->width, m->height, got,
               (unsigned long)shortlines);
        me->job = JOB_SNAP;
        prepare_strip(me, "SNAP", got, SNAP_W, 0U, SNAP_H);
        post_strip(me);
        return Q_TRAN(&Camera_stripSend);
    }
    (void)Diag_CameraCommand(&a);             /* PROBE WARM DUP; prints OK itself */
    return Q_HANDLED();
}

/* ---- state machine ------------------------------------------------------------------- */

static QState Camera_initial(Camera * const me, void const * const par)
{
    Q_UNUSED_PAR(par);
    return go_home(me);
}

static QState Camera_active(Camera * const me, QEvt const * const e)
{
    switch (e->sig) {
    case CANCEL_SIG:                         /* not streaming: nothing to stop */
    case VSYNC_SIG:                          /* stale edge */
    case STRIP_SENT_SIG:
    case SYNC_TMO_SIG:
        return Q_HANDLED();
    case CMD_SIG:                            /* busy with MODE / BUSLOAD / a frame */
        if (!QActive_defer(&me->super, &me->deferQ, e)) {
            printf("ERR busy\r\n");
            printf("OK\r\n");
        }
        return Q_HANDLED();
    case CAPTURE_REQ_SIG:                    /* Button is only idle between frames,
                                              * so this comes during MODE/BUSLOAD */
        printf("ERR camera busy\r\n");
        job_end_report(false);
        {
            DoneEvt * const d = Q_NEW(DoneEvt, CAPTURE_DONE_SIG);
            d->ok = false;
            QACTIVE_POST(AO_Button, &d->super, &me->super);
        }
        return Q_HANDLED();
    default:
        return Q_SUPER(&QHsm_top);
    }
}

/* absent: no camera at boot.  B1 still tries a frame. */
static QState Camera_absent(Camera * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        (void)QActive_recall(&me->super, &me->deferQ);
        return Q_HANDLED();
    case CAPTURE_REQ_SIG: {
        const ov7670_mode_t *m = ov7670_mode_info(me->mode);
        start_frame(me, JOB_BUTTON, (uint32_t)m->width * 2u, m->height, false);
        return Q_TRAN(&Camera_stripSync);
    }
    case CMD_SIG: {
        QState r = camera_command(me, e);
        (void)QActive_recall(&me->super, &me->deferQ);
        return r;
    }
    default:
        return Q_SUPER(&Camera_active);
    }
}

static QState Camera_sampling(Camera * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        (void)QActive_recall(&me->super, &me->deferQ);
        return Q_HANDLED();
    case Q_INIT_SIG:
        return Q_TRAN(&Camera_pause);
    case CAPTURE_REQ_SIG: {
        const ov7670_mode_t *m = ov7670_mode_info(me->mode);
        start_frame(me, JOB_BUTTON, (uint32_t)m->width * 2u, m->height, false);
#if LAB5_FRAME_ONE_STEP
        frame_one_step(me);
        job_finish(me, true);
        return Q_TRAN(&Camera_sampling);
#else
        return Q_TRAN(&Camera_stripSync);
#endif
    }
    case CMD_SIG: {
        QState r = camera_command(me, e);
        (void)QActive_recall(&me->super, &me->deferQ);
        return r;
    }
    default:
        return Q_SUPER(&Camera_active);
    }
}

static QState Camera_pause(Camera * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        QTimeEvt_armX(&me->sampleTe, MS(CAMERA_PAUSE_MS), 0U);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->sampleTe);
        return Q_HANDLED();
    case SAMPLE_TMO_SIG:
        return Q_TRAN(&Camera_waitSync);
    default:
        return Q_SUPER(&Camera_sampling);
    }
}

static QState Camera_waitSync(Camera * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        vsync_arm(me);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        vsync_disarm(me);
        return Q_HANDLED();
    case VSYNC_SIG:
        if (vsync_late(e)) {
            return Q_HANDLED();               /* wait for the next frame */
        }
        sample(me);
        return Q_TRAN(&Camera_pause);
    case SYNC_TMO_SIG:                        /* no frame for 2 s */
        if (me->last_err != -1) {
            printf("ERR camera frame ret=%d mode=%s\r\n", -1,
                   ov7670_mode_info(me->mode)->name);
        }
        me->last_err = -1;
        {
            LumaEvt * const l = Q_NEW(LumaEvt, LUMA_SIG);
            l->ok = false;
            l->luma = 0U;
            QACTIVE_PUBLISH(&l->super, &me->super);
        }
        return Q_TRAN(&Camera_pause);
    default:
        return Q_SUPER(&Camera_sampling);
    }
}

/* streaming: a frame / strip / snapshot is going out through Console */
static QState Camera_streaming(Camera * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->retryTe);
        return Q_HANDLED();
    case CANCEL_SIG:                          /* Button's operation timeout */
        printf("EVT t_us=%lu name=capture_cancelled t=%lu\r\n",
               (unsigned long)(Platform_CycleCount() / Platform_CyclesPerUs()),
               (unsigned long)Platform_GetTick());
        return go_home(me);
    case CAPTURE_REQ_SIG:                     /* already streaming */
        return Q_HANDLED();
    default:
        return Q_SUPER(&Camera_active);
    }
}

static QState Camera_stripSync(Camera * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        vsync_arm(me);
        return Q_HANDLED();
    case Q_EXIT_SIG:
        vsync_disarm(me);
        return Q_HANDLED();
    case VSYNC_SIG:
        if (vsync_late(e)) {
            return Q_HANDLED();
        }
        if (!frame_strip(me)) {
            job_finish(me, false);
            return go_home(me);
        }
        if (me->y >= me->total && !me->verifying) {   /* verify failed: close the frame */
            job_finish(me, true);
            return go_home(me);
        }
        post_strip(me);
        return Q_TRAN(&Camera_stripSend);
    case SYNC_TMO_SIG:                                 /* no frame: same as ret -1 before */
        if (me->job == JOB_STRIP) {
            printf("DBG strip ret=%d\r\n", -1);
            printf("ERR strip %d\r\n", -1);
        } else if (me->job == JOB_BUTTON) {
            printf("ERR strip %d\r\n", -1);
        } else if (me->verifying) {
            printf("DBG verify strip failed ret=%d\r\n", -1);
            job_finish(me, true);
            return go_home(me);
        } else {
            printf("ERR frame strip start=%lu ret=%d lines=%lu drop=%lu\r\n",
                   (unsigned long)me->y, -1, 0UL, 0UL);
        }
        job_finish(me, false);
        return go_home(me);
    default:
        return Q_SUPER(&Camera_streaming);
    }
}

static QState Camera_stripSend(Camera * const me, QEvt const * const e)
{
    switch (e->sig) {
    case RETRY_TMO_SIG:
        post_strip(me);
        return Q_HANDLED();
    case STRIP_SENT_SIG:
        if (me->job == JOB_STRIP || me->job == JOB_SNAP || me->verifying) {
            job_finish(me, true);
            return go_home(me);
        }
        me->y += me->n;
        if (me->y < me->total) {
            return Q_TRAN(&Camera_stripSync);
        }
        if (me->job == JOB_FRAME && me->verify) {
            me->verifying = true;             /* re-read the first strip */
            return Q_TRAN(&Camera_stripSync);
        }
        job_finish(me, true);
        return go_home(me);
    default:
        return Q_SUPER(&Camera_streaming);
    }
}

/* configuring: MODE n.  The registers belong to the I2C bus, so Bus writes
 * them; Camera then waits for the sensor to settle without blocking. */
static QState Camera_configuring(Camera * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG: {
        BusReqEvt * const r = Q_NEW(BusReqEvt, BUS_REQ_SIG);
        r->replyTo = &me->super;
        r->op = BUS_OP_CAM_CONFIG;
        r->reg = 0U;
        r->val = (uint8_t)me->mode_target;
        QACTIVE_POST(AO_Bus, &r->super, &me->super);
        me->warm_left = 0U;
        return Q_HANDLED();
    }
    case Q_EXIT_SIG:
        (void)QTimeEvt_disarm(&me->settleTe);
        vsync_disarm(me);
        return Q_HANDLED();
    case BUS_DONE_SIG:
        if (!Q_EVT_CAST(BusDoneEvt)->ok) {     /* Bus is in its fault state */
            printf("ERR bus fault\r\n");
            printf("OK\r\n");
            return go_home(me);
        }
        me->mode = me->mode_target;
        {
            ConsoleInfoEvt * const ci = Q_NEW(ConsoleInfoEvt, CONSOLE_INFO_SIG);
            ci->mode = (int8_t)me->mode;
            ci->flash_ok = -1;
            (void)QACTIVE_POST_X(AO_Console, &ci->super, 3U, &me->super);
        }
        QTimeEvt_armX(&me->settleTe, MS(MODE_SETTLE_MS), 0U);
        return Q_HANDLED();
    case SETTLE_TMO_SIG:
        me->warm_left = MODE_WARM_FRAMES;
        vsync_arm(me);
        return Q_HANDLED();
    case VSYNC_SIG:
    case SYNC_TMO_SIG:
        if (me->warm_left == 0U) {
            return Q_HANDLED();               /* stale: still settling */
        }
        (void)QTimeEvt_disarm(&me->syncTe);
        if (--me->warm_left > 0U) {
            vsync_arm(me);
            return Q_HANDLED();
        }
        printf("OK\r\n");
        return go_home(me);
    default:
        return Q_SUPER(&Camera_active);
    }
}

/* BUSLOAD n: n SCCB reads through Bus, one request at a time */
static void load_next(Camera * const me)
{
    BusReqEvt * const r = Q_NEW(BusReqEvt, BUS_REQ_SIG);
    r->replyTo = &me->super;
    r->op = BUS_OP_SCCB_READ;
    r->reg = 0x0A;                            /* PID */
    r->val = 0U;
    QACTIVE_POST(AO_Bus, &r->super, &me->super);
}

static void load_report(Camera * const me)
{
    printf("BUSLOAD done n=%lu err=%lu ms=%lu mode=%s\r\n",
           (unsigned long)me->load_n, (unsigned long)me->load_err,
           (unsigned long)(Platform_GetTick() - me->load_t0),
           LAB5_BUS_MUTEX ? "mutex" : "owner");
    printf("OK\r\n");
}

static QState Camera_loading(Camera * const me, QEvt const * const e)
{
    switch (e->sig) {
    case Q_ENTRY_SIG:
        me->load_left = me->load_n;
        me->load_err = 0U;
        me->load_t0 = Platform_GetTick();
#if LAB5_BUS_MUTEX
        {   /* wrong variant: the whole burst under the mutex, in one step */
            BSP_BusMutexLock();
            for (uint32_t i = 0; i < me->load_n; i++) {
                if (OV7670_ReadReg(0x0A) < 0) me->load_err++;
            }
            BSP_BusMutexUnlock();
            me->load_left = 0U;
            static QEvt const doneEvt = QEVT_INITIALIZER(BUS_DONE_SIG);
            QACTIVE_POST(&me->super, &doneEvt, &me->super);
        }
#else
        load_next(me);
#endif
        return Q_HANDLED();
    case BUS_DONE_SIG:
#if !LAB5_BUS_MUTEX
        if (!Q_EVT_CAST(BusDoneEvt)->ok) {
            me->load_err++;
        }
        if (--me->load_left > 0U) {
            load_next(me);
            return Q_HANDLED();
        }
#endif
        load_report(me);
        return go_home(me);
    default:
        return Q_SUPER(&Camera_active);
    }
}
