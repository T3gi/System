/**
 * @file  boot.c
 * @brief Boot sequence (old App_Init), runs before QF_run().
 */
#include "app.h"
#include "selftest.h"
#include "damper.h"
#include "vision.h"
#include "journal.h"
#include "ov7670.h"
#include "servo.h"
#include "platform_time.h"
#include <stdio.h>

#define DAMPER_CLOSED_DEG     0    /* servo angle of a closed damper */
#define JOURNAL_BOOT_PRINT   10    /* PRD test 3: records printed at boot */
#define CAMERA_SETTLE_MS   1200    /* AWB/AEC convergence */

BootResult Boot_Run(void)
{
    BootResult r = { false, false };

    selftest_result_t st = SelfTest_Run();

    /* The self-test sweep leaves the servo at 180 degrees; start closed. */
    Damper_Init();
    Servo_SetAngle(DAMPER_CLOSED_DEG);

    if (st.w25q64 && Journal_Init()) {
        r.journal_ok = true;
        Journal_PrintLast(JOURNAL_BOOT_PRINT);
    }

    r.camera_ok = st.ov7670;
    if (st.ov7670) {
        ov7670_configure(ov7670_current_mode());
        Platform_DelayMs(CAMERA_SETTLE_MS);
    } else {
        printf("ERR OV7670 not detected on SCCB\r\n");
    }
    Vision_Reset();

    printf("READY\r\n");
    Console_Help();
    printf("OK\r\n");
    return r;
}
