/**
 * @file  qp_config.h
 * @brief QP/C 8.1.6 configuration for LR5 (from templates/qp_config.h).
 *
 * Only the values that matter for this application are set; everything else
 * keeps the QP defaults.
 */
#ifndef QP_CONFIG_H_
#define QP_CONFIG_H_

/* Nine active objects, priorities 1..9 (app.h).  FreeRTOSConfig.h has
 * configMAX_PRIORITIES = 10, so FreeRTOS priority 9 exists. */
#define QF_MAX_ACTIVE        9U

/* Three event pools: small (<= 24 B), STRIP (64 B), TEXT / command line (128 B). */
#define QF_MAX_EPOOL         3U

/* One tick rate: the FreeRTOS tick (vApplicationTickHook). */
#define QF_MAX_TICK_RATE     1U

/* 32-bit time-event counters: the 5 min FR-06 lock is 300000 ticks at 1 kHz. */
#define QF_TIMEEVT_CTR_SIZE  4U

/* Defer queues up to 255 entries (Console uses 112). */
#define QF_EQUEUE_CTR_SIZE   1U

/* Pools up to 65535 blocks. */
#define QF_MPOOL_CTR_SIZE    2U

#endif /* QP_CONFIG_H_ */
