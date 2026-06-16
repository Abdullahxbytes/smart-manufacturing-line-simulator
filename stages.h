#ifndef STAGES_H
#define STAGES_H

#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE   700

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <signal.h>
#include <mqueue.h>
#include <semaphore.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <ncurses.h>

#define MQ_RAW_NAME   "/smfg_raw"
#define MQ_Q1_NAME    "/smfg_q1"
#define MQ_Q2_NAME    "/smfg_q2"
#define MQ_Q3_NAME    "/smfg_q3"
#define MQ_Q4_NAME    "/smfg_q4"
#define SHM_NAME      "/smfg_state"
#define SEM_MUTEX     "/smfg_mutex"

#define MQ_MAX_MSG      20
#define NUM_STAGES       4
#define NUM_QUEUES       5
#define TOTAL_PRODUCTS  50

typedef struct {
    int id;
    int status;
    int defect;
} Product;

#define STATUS_MACHINED   (1 << 0)
#define STATUS_ASSEMBLED  (1 << 1)
#define STATUS_TESTED     (1 << 2)
#define STATUS_PAINTED    (1 << 3)

typedef struct {
    int  processed[NUM_STAGES];
    int  defective[NUM_STAGES];
    int  in_progress[NUM_STAGES];
    int  total_completed;
    int  total_defective;
    char stage_name[NUM_STAGES][32];
    volatile int shutdown;
} FactoryState;

void stage_ingestion (mqd_t in_q, mqd_t out_q);
void stage_assembly  (mqd_t in_q, mqd_t out_q);
void stage_qc        (mqd_t in_q, mqd_t out_q);
void stage_packaging (mqd_t in_q, mqd_t out_q);
void run_dashboard   (void);

#endif 