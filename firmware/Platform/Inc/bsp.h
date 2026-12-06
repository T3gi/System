/**
 * @file  bsp.h
 * @brief LR5 board support (bsp.c).  No FreeRTOS / HAL types here, so the
 *        AO files can include it.
 */
#ifndef BSP_H
#define BSP_H

#include "qpc.h"
#include <stdbool.h>
#include <stdint.h>

/** Before QF_init(): VSYNC interrupt line, service pins.  Interrupts that
 *  post events stay disabled until QF_onStartup(). */
void BSP_Init(void);

/** After QActive_start(): tell the BSP which AO runs at which priority
 *  (printf routing to Console, queue statistics for QSTAT). */
void BSP_RegisterAo(QActive *ao, uint16_t queue_len, const char *name);

/* ---- USART2, used only by Console ----------------------------------------- */

/** Start sending len bytes from buf with the TXE interrupt.  The buffer stays
 *  with the driver until TX_DONE arrives at Console. */
void BSP_ConsoleTx(const char *buf, uint16_t len);

/** Receive counters kept by the RX interrupt (shown by TICK and PING). */
uint32_t BSP_RxBytes(void);
uint32_t BSP_RxOverruns(void);
uint32_t BSP_RxDropped(void);

/** Wait until the transmitter is idle, then reset the MCU. */
void BSP_SystemReset(void);

/* ---- camera VSYNC (PA1, EXTI1) --------------------------------------------- */

/** Clear a stale edge and enable one VSYNC_SIG for AO_Camera. */
void BSP_VsyncArm(void);
void BSP_VsyncDisarm(void);

/* ---- service pins (measurement) -------------------------------------------- */

/** PC9 low: the button event reached Button (set high in the EXTI ISR). */
void BSP_ProbeButtonDone(void);

/* ---- queue statistics for QSTAT --------------------------------------------- */

/** Largest number of events seen waiting in the queue of the AO with prio p
 *  (traceQUEUE_RECEIVE), and the queue length.  0/0 for an unused prio. */
uint16_t BSP_QueueMaxUsed(uint8_t prio);
uint16_t BSP_QueueLen(uint8_t prio);
/** AO name for prio p, or NULL. */
const char *BSP_AoName(uint8_t prio);

/** Text lines (printf) that found no free event or no room in Console's queue. */
uint32_t BSP_TextLost(void);
/** Command lines lost by the RX interrupt (no free event / no room). */
uint32_t BSP_RxLinesLost(void);

/** Event pool numbers (registered in increasing block size in main.c). */
enum { POOL_SMALL = 1, POOL_MEDIUM = 2, POOL_TEXT = 3 };

#endif /* BSP_H */
