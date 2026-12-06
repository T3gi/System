/**
 * @file  diag_cmds.c
 * @brief Old diagnostic commands, moved out of console.c without changes.
 *        SCCB ones run in Bus, PROBE/WARM/DUP in Camera, F* in Logger.
 */
#include "app.h"
#include "ov7670.h"
#include "ov7670_capture.h"
#include "w25q64.h"
#include "platform_time.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- parsing ------------------------------------------------------------- */

void Cmd_Parse(CmdArgs *a, const char *line, uint32_t len)
{
    if (len >= sizeof(a->buf)) {
        len = sizeof(a->buf) - 1u;
    }
    memcpy(a->buf, line, len);
    a->buf[len] = '\0';
    a->argc = 0;
    for (int i = 0; i < CMD_ARGV_MAX; i++) {
        a->argv[i] = NULL;
    }

    char *s = a->buf;
    while (*s && a->argc < CMD_ARGV_MAX) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        a->argv[a->argc++] = s;
        while (*s && *s != ' ' && *s != '\t') s++;
        if (*s) *s++ = '\0';
    }
    if (a->argc > 0) {
        /* Upper-case the verb so both "probe" and "PROBE" work. */
        for (char *c = a->argv[0]; *c; c++) {
            if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
        }
    }
}

static bool is_one_of(const char *verb, const char *const *list)
{
    for (; *list != NULL; list++) {
        if (strcmp(verb, *list) == 0) return true;
    }
    return false;
}

static const char *const k_sccb[]   = { "ID", "RD", "WR", "FREEZE", "AUTO", "WIN",
                                        "SCCB", "SCCBTEST", NULL };
static const char *const k_camera[] = { "PROBE", "WARM", "DUP", NULL };
static const char *const k_flash[]  = { "FINIT", "FID", "FSPEED", "FSTATUS", "FTEST",
                                        "FERASE", "FDUMP", NULL };

bool Diag_IsSccb(const char *verb)   { return is_one_of(verb, k_sccb); }
bool Diag_IsCamera(const char *verb) { return is_one_of(verb, k_camera); }
bool Diag_IsFlash(const char *verb)  { return is_one_of(verb, k_flash); }

/* ---- SCCB group: runs in Bus, the owner of I2C1 ---------------------------- */

bool Diag_SccbCommand(const CmdArgs *a)
{
    char *const *argv = a->argv;
    int argc = a->argc;

    if (!strcmp(argv[0], "ID")) {
        int h = OV7670_ReadReg(0x0A), l = OV7670_ReadReg(0x0B);
        printf("ID PID=0x%02X VER=0x%02X\r\n", h & 0xFF, l & 0xFF);
    } else if (!strcmp(argv[0], "FREEZE")) {
        ov7670_freeze_auto(1);
    } else if (!strcmp(argv[0], "AUTO")) {
        ov7670_freeze_auto(0);
    } else if (!strcmp(argv[0], "RD")) {
        if (argc < 2) { printf("ERR usage RD <reg>\r\n"); return true; }
        uint8_t r = (uint8_t)strtol(argv[1], NULL, 16);
        printf("RD 0x%02X = 0x%02X\r\n", r, OV7670_ReadReg(r) & 0xFF);
    } else if (!strcmp(argv[0], "WR")) {
        if (argc < 3) { printf("ERR usage WR <reg> <val>\r\n"); return true; }
        uint8_t r = (uint8_t)strtol(argv[1], NULL, 16);
        uint8_t v = (uint8_t)strtol(argv[2], NULL, 16);
        OV7670_WriteReg(r, v);
        Platform_DelayMs(10);
        printf("WR 0x%02X = 0x%02X (readback 0x%02X)\r\n",
               r, v, OV7670_ReadReg(r) & 0xFF);
    } else if (!strcmp(argv[0], "SCCB")) {
        if (argc >= 2) {
            int b = (int)strtol(argv[1], NULL, 0);
            int rc = OV7670_BusSelect(b, argc >= 3 ? (int)strtol(argv[2], NULL, 0) : 3);
            if (rc == -2) { printf("ERR bad backend\r\n"); return true; }
            if (rc < 0)   { printf("ERR init\r\n"); return true; }
        }
        OV7670_BusReport();
    } else if (!strcmp(argv[0], "SCCBTEST")) {
        int which = (argc >= 2) ? (int)strtol(argv[1], NULL, 0) : -1;
        int n     = (argc >= 3) ? (int)strtol(argv[2], NULL, 0) : 200;
        int att   = (argc >= 4) ? (int)strtol(argv[3], NULL, 0) : 1;
        int stopw = (argc >= 5) ? (int)strtol(argv[4], NULL, 0) : 1;
        if (n < 1) n = 1;
        OV7670_BusTest(which, n, att, stopw);
    } else if (!strcmp(argv[0], "WIN")) {
        if (argc < 5) { printf("ERR usage WIN <hs> <he> <vs> <ve>\r\n"); return true; }
        int hs = (int)strtol(argv[1], NULL, 0), he = (int)strtol(argv[2], NULL, 0);
        int vs = (int)strtol(argv[3], NULL, 0), ve = (int)strtol(argv[4], NULL, 0);
        ov7670_set_hw(hs, he, vs, ve);
        printf("WIN h[%d..%d] v[%d..%d]\r\n", hs, he, vs, ve);
    } else {
        return false;
    }
    printf("OK\r\n");
    return true;
}

/* ---- camera port group: runs in Camera, the owner of the OV7670 port -------- */

/**
 * Capture a strip and report, for each line, how far away the nearest
 * identical line is (moved from console.c unchanged).
 */
static void cmd_dup(uint32_t line_bytes)
{
    int got = OV7670_CaptureStrip(line_bytes, 0, STRIP_LINES);
    if (got <= 0) { printf("ERR dup capture %d\r\n", got); return; }
    uint8_t *buf = OV7670_Buffer();
    uint32_t lines = (uint32_t)got / line_bytes;
    for (uint32_t i = 1; i < lines && i < 8; i++) {
        uint32_t d = OV7670_LineDiff(buf, buf + i * line_bytes, line_bytes);
        printf("DUP line0 vs line%lu diff=%lu/%lu\r\n",
               (unsigned long)i, (unsigned long)d, (unsigned long)line_bytes);
    }
}

bool Diag_CameraCommand(const CmdArgs *a)
{
    char *const *argv = a->argv;
    int argc = a->argc;

    if (!strcmp(argv[0], "PROBE")) {
        OV7670_ProbeGeometry();
    } else if (!strcmp(argv[0], "WARM")) {
        int n = (argc >= 2) ? (int)strtol(argv[1], NULL, 0) : 3;
        for (int i = 0; i < n; i++) (void)OV7670_SyncFrame(2000);
        printf("WARM %d frames\r\n", n);
    } else if (!strcmp(argv[0], "DUP")) {
        uint32_t lb = (argc >= 2) ? (uint32_t)strtol(argv[1], NULL, 0) : 352u;
        cmd_dup(lb);
    } else {
        return false;
    }
    printf("OK\r\n");
    return true;
}

/* ---- flash group: runs in Logger, the owner of SPI2 and the W25Q64 ----------- */

bool Diag_FlashCommand(const CmdArgs *a, int *flash_ok)
{
    char *const *argv = a->argv;
    int argc = a->argc;
    *flash_ok = -1;

    if (!strcmp(argv[0], "FINIT")) {
        /* Prescaler index: clock = APB1(42 MHz) / 2^(idx+1). */
        int idx = (argc >= 2) ? (int)strtol(argv[1], NULL, 0) : 4;
        if (idx < 0 || idx > 7) { printf("ERR presc 0..7\r\n"); return true; }
        int rc = w25_init((uint32_t)idx);
        *flash_ok = (rc == 0) ? 1 : 0;
        uint8_t mfg = 0, type = 0, cap = 0;
        (void)w25_read_id(&mfg, &type, &cap);
        printf("FINIT rc=%d clk=%lu Hz id=%02X %02X %02X %s\r\n",
               rc, (unsigned long)(42000000u >> (idx + 1)), mfg, type, cap,
               (mfg == 0xEF) ? "[Winbond]" : "[no/bad response]");
        if (rc != 0)
            printf("FINIT hint: check 3V3, GND, WP#(pin3) and HOLD#(pin7) tied "
                   "HIGH, CS=PB12 SCK=PB13 MISO=PB14 MOSI=PB15\r\n");
    } else if (!strcmp(argv[0], "FID")) {
        uint8_t mfg = 0, type = 0, cap = 0;
        int rc = w25_read_id(&mfg, &type, &cap);
        printf("FID rc=%d %02X %02X %02X (expect EF 40 17)\r\n", rc, mfg, type, cap);
    } else if (!strcmp(argv[0], "FSPEED")) {
        if (argc < 2) { printf("ERR usage FSPEED 0..7\r\n"); return true; }
        int idx = (int)strtol(argv[1], NULL, 0);
        if (idx < 0 || idx > 7) { printf("ERR presc 0..7\r\n"); return true; }
        w25_set_speed((uint32_t)idx);
        uint8_t mfg = 0, type = 0, cap = 0;
        (void)w25_read_id(&mfg, &type, &cap);
        printf("FSPEED idx=%d -> %lu Hz, id=%02X %02X %02X\r\n",
               idx, (unsigned long)(42000000u >> (idx + 1)), mfg, type, cap);
    } else if (!strcmp(argv[0], "FSTATUS")) {
        uint8_t st = w25_read_status();
        printf("FSTATUS 0x%02X busy=%d wel=%d\r\n", st,
               (st & W25_SR1_BUSY) ? 1 : 0, (st & W25_SR1_WEL) ? 1 : 0);
    } else if (!strcmp(argv[0], "FTEST")) {
        uint32_t addr = (argc >= 2) ? (uint32_t)strtol(argv[1], NULL, 0) : 0u;
        int32_t bad = -1;
        uint32_t t0 = Platform_GetTick();
        int rc = w25_self_test(addr, &bad);
        printf("FTEST addr=0x%06lX rc=%d firstbad=%ld ms=%lu %s\r\n",
               (unsigned long)addr, rc, (long)bad,
               (unsigned long)(Platform_GetTick() - t0),
               (rc == 0) ? "[erase+program+verify OK]" : "[FAILED]");
    } else if (!strcmp(argv[0], "FERASE")) {
        uint32_t nblocks = (argc >= 2) ? (uint32_t)strtol(argv[1], NULL, 0) : 10u;
        uint32_t t0 = Platform_GetTick();
        for (uint32_t b = 0; b < nblocks; b++) {
            int rc = w25_erase_block(b * W25_BLOCK_SIZE);
            if (rc != 0) {
                printf("ERR erase block %lu rc=%d\r\n", (unsigned long)b, rc);
                return true;
            }
            printf("FERASE block %lu/%lu done\r\n",
                   (unsigned long)(b + 1u), (unsigned long)nblocks);
        }
        printf("FERASE %lu blocks (%lu KB) in %lu ms\r\n",
               (unsigned long)nblocks, (unsigned long)(nblocks * 64u),
               (unsigned long)(Platform_GetTick() - t0));
    } else if (!strcmp(argv[0], "FDUMP")) {
        uint32_t addr = (argc >= 2) ? (uint32_t)strtol(argv[1], NULL, 0) : 0u;
        uint32_t len  = (argc >= 3) ? (uint32_t)strtol(argv[2], NULL, 0) : 64u;
        if (len > 256u) len = 256u;
        static uint8_t tmp[256];          /* Logger's own scratch, not on its stack */
        int rc = w25_fast_read(addr, tmp, len);
        if (rc != 0) { printf("ERR fast_read rc=%d\r\n", rc); return true; }
        for (uint32_t i = 0; i < len; i += 16) {
            printf("FDUMP %06lX:", (unsigned long)(addr + i));
            for (uint32_t j = 0; j < 16 && i + j < len; j++)
                printf(" %02X", tmp[i + j]);
            printf("\r\n");
        }
    } else {
        return false;
    }
    printf("OK\r\n");
    return true;
}
