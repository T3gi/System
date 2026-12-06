/**
 * @file  app.h
 * @brief LR5: signals, events and active objects of the application.
 *        Design: docs/qp-design.md, state machines: docs/statecharts/.
 */
#ifndef APP_H
#define APP_H

#include "qpc.h"
#include <stdbool.h>
#include <stdint.h>

/* Tick rate, also used by FreeRTOSConfig.h (configTICK_RATE_HZ). */
#ifndef BSP_TICKS_PER_SEC
#define BSP_TICKS_PER_SEC 1000U
#endif
/* Milliseconds -> ticks, rounded up, at least 1 (QTimeEvt_armX rejects 0). */
#define MS_RAW_(ms_) (((uint32_t)(ms_) * BSP_TICKS_PER_SEC + 999U) / 1000U)
#define MS(ms_)      ((MS_RAW_(ms_) == 0U) ? 1U : MS_RAW_(ms_))

/* ---- priorities (QP priority = FreeRTOS priority, unique) --------------- */
enum AoPriorities {
    PRIO_CAMERA     = 1,
    PRIO_LOGGER     = 2,
    PRIO_CONSOLE    = 3,
    PRIO_MONITOR    = 4,
    PRIO_CONTROLLER = 5,
    PRIO_HOG        = 6,
    PRIO_SENSOR     = 7,
    PRIO_BUS        = 8,
    PRIO_BUTTON     = 9,
};

/* ---- signals ---------------------------------------------------------------
 * Published signals come first (they index the subscriber table). */
enum AppSignals {
    TEMP_SIG = Q_USER_SIG,  /* Sensor -> all: new temperature (TempEvt)        */
    LUMA_SIG,               /* Camera -> all: brightness of a frame (LumaEvt)  */
    DAMPER_SIG,             /* Controller -> all: damper state (DamperEvt)     */
    MAX_PUB_SIG,

    /* interrupts */
    BUTTON_SIG = MAX_PUB_SIG, /* EXTI15_10, B1 pressed (ButtonEvt)             */
    CMD_SIG,                /* USART2 RX: one command line (LineEvt)          */
    TX_DONE_SIG,            /* USART2 TX: the current block has been sent     */
    VSYNC_SIG,              /* EXTI1: start of a camera frame (VsyncEvt)       */

    /* Button <-> Camera: the frame operation */
    CAPTURE_REQ_SIG,        /* Button -> Camera: capture + stream a frame      */
    CAPTURE_DONE_SIG,       /* Camera -> Button: frame finished (DoneEvt)      */
    CANCEL_SIG,             /* Button -> Camera: stop the frame (timeout)      */
    OP_TIMEOUT_SIG,         /* Button: the frame took too long                 */

    /* Bus (I2C owner) */
    BUS_REQ_SIG,            /* client -> Bus (BusReqEvt)                       */
    BUS_DONE_SIG,           /* Bus -> client (BusDoneEvt)                      */
    BUS_RECOVER_SIG,        /* Bus: time to leave the fault state              */

    /* Sensor */
    SENSOR_TICK_SIG,        /* Sensor: 1 s sampling period                     */
    SENSOR_RETRY_SIG,       /* Sensor: retry while in fault                    */

    /* Controller */
    LOCK_TIMEOUT_SIG,       /* Controller: FR-06 lock is over                  */
    BLINK_SIG,              /* Controller: next LED blink phase                */

    /* Logger (W25Q64 owner) */
    LOG_SIG,                /* Controller -> Logger: write a record (LogEvt)   */
    LOG_DONE_SIG,           /* Logger -> requester (DoneEvt)                   */
    FLASH_POLL_SIG,         /* Logger: check the flash BUSY bit                */
    FLASH_TIMEOUT_SIG,      /* Logger: erase/program took too long             */

    /* Monitor */
    MONITOR_TICK_SIG,       /* Monitor: 1 s heartbeat                          */
    MONITOR_CONT_SIG,       /* Monitor: delayed step of INVERT                 */

    /* Console (USART2 owner) */
    TEXT_SIG,               /* anyone -> Console: one line of text (TextEvt)   */
    STRIP_SIG,              /* Camera/Logger -> Console: stream a buffer as base64 */
    STRIP_NEXT_SIG,         /* Console -> itself: next base64 line             */
    STRIP_SENT_SIG,         /* Console -> requester: buffer streamed (DoneEvt) */
    CONSOLE_INFO_SIG,       /* Camera/Logger -> Console: mode / flash for PING */

    /* Camera (OV7670 owner) */
    SAMPLE_TMO_SIG,         /* Camera: 500 ms pause before the next sample     */
    SYNC_TMO_SIG,           /* Camera: no VSYNC in time                        */
    SETTLE_TMO_SIG,         /* Camera: AEC/AWB settling after MODE             */
    RETRY_TMO_SIG,          /* Camera: Console queue was full, post again      */

    /* Hog (measurement fixture) */
    HOG_START_SIG,          /* Monitor -> Hog: busy for n ms (CountEvt)        */
    HOG_CHUNK_SIG,          /* Hog -> itself: next 1 ms of work                */
    CSW_PING_SIG,           /* Monitor -> Hog: event delivery cost             */

    MAX_SIG
};

/* ---- events ----------------------------------------------------------------- */

typedef struct {            /* TEMP */
    QEvt     super;
    int16_t  c100;          /* hundredths of a degree */
    bool     ok;
} TempEvt;

typedef struct {            /* LUMA */
    QEvt     super;
    uint8_t  luma;
    bool     ok;            /* false: broken frame, no brightness ("lum=-") */
} LumaEvt;

typedef struct {            /* DAMPER */
    QEvt     super;
    uint32_t lock_until_ms; /* 0 = not locked */
    uint8_t  state;         /* damper_state_t */
    uint8_t  source;        /* damper_source_t */
} DamperEvt;

typedef struct {            /* BUTTON */
    QEvt     super;
    uint32_t t_cyc;         /* DWT at the interrupt */
} ButtonEvt;

typedef struct {            /* VSYNC */
    QEvt     super;
    uint32_t t_cyc;         /* DWT at the VSYNC falling edge */
} VsyncEvt;

typedef struct {            /* CAPTURE_DONE, LOG_DONE, STRIP_SENT */
    QEvt     super;
    bool     ok;
} DoneEvt;

enum BusOp {
    BUS_OP_MPU_TEMP = 0,    /* MPU6050 temperature (2 registers)               */
    BUS_OP_SCCB_READ,       /* one camera register                             */
    BUS_OP_SCCB_WRITE,
    BUS_OP_CAM_CONFIG,      /* whole mode register set (MODE command)          */
};

typedef struct {            /* BUS_REQ */
    QEvt     super;
    QActive *replyTo;
    uint8_t  op;            /* enum BusOp */
    uint8_t  reg;
    uint8_t  val;           /* SCCB write: value; CAM_CONFIG: mode */
} BusReqEvt;

typedef struct {            /* BUS_DONE */
    QEvt     super;
    int32_t  value;         /* SCCB read: register; MPU: temperature c100 */
    uint8_t  op;
    bool     ok;
} BusDoneEvt;

typedef struct {            /* LOG */
    QEvt     super;
    QActive *replyTo;       /* NULL: no LOG_DONE wanted */
    uint32_t t_ms;
    int16_t  temp_c100;
    uint8_t  state;
    uint8_t  source;
    bool     test;          /* QFLOOD record: counted, not written */
} LogEvt;

/* Event pool sizes (main.c) and the defer queues that must hold them. */
#ifndef POOL_SMALL_N
#define POOL_SMALL_N         48U
#endif
#ifndef POOL_MEDIUM_N
#define POOL_MEDIUM_N         6U
#endif
#ifndef POOL_TEXT_N
#define POOL_TEXT_N          64U     /* HELP is ~50 lines in one step */
#endif
#define CONSOLE_DEFER_LEN    (POOL_TEXT_N + 8U)   /* > TEXT pool: never lost */
#define LOGGER_DEFER_LEN      8U

#define TEXT_MAX 116U
typedef struct {            /* TEXT */
    QEvt     super;
    uint16_t len;
    char     text[TEXT_MAX];
} TextEvt;

#define LINE_MAX 96U        /* same limit as before */
typedef struct {            /* CMD: a command line from the UART */
    QEvt     super;
    uint8_t  len;
    bool     too_long;
    char     text[LINE_MAX];
} LineEvt;

typedef struct {            /* STRIP: buffer to stream as base64 (Stream_SendB64 format) */
    QEvt     super;
    QActive *replyTo;
    const uint8_t *buf;     /* stays with the requester's data until STRIP_SENT */
    const char *marker;     /* "STRIP", "SNAP", "VERIFY" */
    uint32_t size;
    uint32_t width;
    uint32_t start_line;
    uint32_t lines;
    uint32_t crc;
    uint32_t got, drop, line_min, line_max, short_lines;
} StripEvt;

typedef struct {            /* CONSOLE_INFO */
    QEvt     super;
    int8_t   mode;          /* -1: unchanged */
    int8_t   flash_ok;      /* -1: unchanged */
} ConsoleInfoEvt;

typedef struct {            /* HOG_START, CSW_PING */
    QEvt     super;
    uint32_t n;             /* HOG_START: ms of work */
    uint32_t t_cyc;         /* CSW_PING: DWT when posted */
} CountEvt;

/* ---- active objects ------------------------------------------------------------ */

extern QActive * const AO_Button;
extern QActive * const AO_Bus;
extern QActive * const AO_Sensor;
extern QActive * const AO_Hog;
extern QActive * const AO_Controller;
extern QActive * const AO_Monitor;
extern QActive * const AO_Console;
extern QActive * const AO_Logger;
extern QActive * const AO_Camera;

/* What the boot sequence found; passed to the constructors. */
typedef struct {
    bool camera_ok;
    bool journal_ok;
} BootResult;

void Button_ctor(void);
void Bus_ctor(void);
void Sensor_ctor(void);
void Hog_ctor(void);
void Controller_ctor(bool journal_ok);
void Monitor_ctor(void);
void Console_ctor(void);
void Logger_ctor(bool journal_ok);
void Camera_ctor(bool camera_ok);

/** Boot: self-test, journal, camera mode, READY banner (before QF_run). */
BootResult Boot_Run(void);

/** Print the command list (Console HELP and the boot banner). */
void Console_Help(void);

/* ---- old diagnostic commands (diag_cmds.c), run by the owner AO ---------- */
#define CMD_ARGV_MAX 6
typedef struct {
    int   argc;
    char *argv[CMD_ARGV_MAX];
    char  buf[LINE_MAX];
} CmdArgs;

/** Copy a command line and split it into words; verb in upper case. */
void Cmd_Parse(CmdArgs *a, const char *line, uint32_t len);

/** Return true if the verb belongs to the group (then it printed its output). */
bool Diag_SccbCommand(const CmdArgs *a);    /* Bus:    ID RD WR FREEZE AUTO WIN SCCB SCCBTEST */
bool Diag_CameraCommand(const CmdArgs *a);  /* Camera: PROBE WARM DUP STRIP FRAME SNAP */
/* Logger: FINIT FID FSPEED FSTATUS FTEST FERASE FDUMP; *flash_ok = FINIT result or -1 */
bool Diag_FlashCommand(const CmdArgs *a, int *flash_ok);
bool Diag_IsSccb(const char *verb);
bool Diag_IsCamera(const char *verb);
bool Diag_IsFlash(const char *verb);

/** Measurement commands (metrics.c), run by Monitor.  Return: ms until
 *  Metrics_Continue() must be called (INVERT), or 0. */
bool     Metrics_IsCommand(const char *verb);
uint32_t Metrics_Command(const CmdArgs *a);
uint32_t Metrics_Continue(void);
void     Metrics_Help(void);
void     Metrics_Load(void);                /* the LOAD line, once a second */

#endif /* APP_H */
