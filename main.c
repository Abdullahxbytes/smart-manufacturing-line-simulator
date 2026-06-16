#include "stages.h"

/*Global IPC handles*/
static mqd_t          g_mq[NUM_QUEUES];
static int            g_shm_fd = -1;
static FactoryState  *g_state  = NULL;
static sem_t         *g_sem    = SEM_FAILED;

static pid_t g_children[NUM_STAGES + 1];
static int   g_num_children = 0;

static volatile sig_atomic_t g_shutdown = 0;

/*Signal handler*/
static void sig_handler(int sig)
{
    (void)sig;
    g_shutdown = 1;
    if (g_state && g_state != MAP_FAILED)
        g_state->shutdown = 1;
}

static void raise_msg_max(void)
{
    FILE *f = fopen("/proc/sys/fs/mqueue/msg_max", "w");
    if (!f) {
        perror("fopen /proc/sys/fs/mqueue/msg_max (non-fatal, try sudo)");
        return;
    }
    fprintf(f, "50\n");
    fclose(f);
}

/* setup_ipc*/
static void setup_ipc(void)
{
    const char *names[NUM_QUEUES] = {
        MQ_RAW_NAME, MQ_Q1_NAME, MQ_Q2_NAME, MQ_Q3_NAME, MQ_Q4_NAME
    };

    /* Raise kernel limit before opening queues */
    raise_msg_max();

    struct mq_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.mq_flags   = 0;                        /* blocking                 */
    attr.mq_maxmsg  = MQ_MAX_MSG;               /* now 20, defined in .h   */
    attr.mq_msgsize = (long)sizeof(Product);

    for (int i = 0; i < NUM_QUEUES; i++) {
        mq_unlink(names[i]);                    /* remove stale objects     */
        g_mq[i] = mq_open(names[i],
                           O_CREAT | O_RDWR,
                           S_IRUSR | S_IWUSR,
                           &attr);
        if (g_mq[i] == (mqd_t)-1) {
            perror("mq_open");
            fprintf(stderr, "Failed queue: %s  "
                    "(try: echo 50 | sudo tee /proc/sys/fs/mqueue/msg_max)\n",
                    names[i]);
            exit(EXIT_FAILURE);
        }
    }

    /* Shared memory */
    shm_unlink(SHM_NAME);
    g_shm_fd = shm_open(SHM_NAME, O_CREAT | O_RDWR, S_IRUSR | S_IWUSR);
    if (g_shm_fd == -1) { perror("shm_open"); exit(EXIT_FAILURE); }
    if (ftruncate(g_shm_fd, (off_t)sizeof(FactoryState)) == -1) {
        perror("ftruncate"); exit(EXIT_FAILURE);
    }
    g_state = mmap(NULL, sizeof(FactoryState),
                   PROT_READ | PROT_WRITE, MAP_SHARED, g_shm_fd, 0);
    if (g_state == MAP_FAILED) { perror("mmap"); exit(EXIT_FAILURE); }

    memset(g_state, 0, sizeof(FactoryState));
    strncpy(g_state->stage_name[0], "Machining",  31);
    strncpy(g_state->stage_name[1], "Assembly",   31);
    strncpy(g_state->stage_name[2], "QA Testing", 31);
    strncpy(g_state->stage_name[3], "Painting",   31);
    g_state->shutdown = 0;

    /* Named semaphore */
    sem_unlink(SEM_MUTEX);
    g_sem = sem_open(SEM_MUTEX, O_CREAT, S_IRUSR | S_IWUSR, 1);
    if (g_sem == SEM_FAILED) { perror("sem_open"); exit(EXIT_FAILURE); }
}

/* ── cleanup_ipc ── */
static void cleanup_ipc(void)
{
    const char *names[NUM_QUEUES] = {
        MQ_RAW_NAME, MQ_Q1_NAME, MQ_Q2_NAME, MQ_Q3_NAME, MQ_Q4_NAME
    };
    for (int i = 0; i < NUM_QUEUES; i++) {
        if (g_mq[i] != (mqd_t)-1) {
            mq_close(g_mq[i]);
            if (mq_unlink(names[i]) == -1 && errno != ENOENT)
                perror("mq_unlink");
        }
    }
    if (g_state && g_state != MAP_FAILED)
        munmap(g_state, sizeof(FactoryState));
    if (g_shm_fd != -1) close(g_shm_fd);
    if (shm_unlink(SHM_NAME) == -1 && errno != ENOENT)
        perror("shm_unlink");
    if (g_sem != SEM_FAILED) {
        sem_close(g_sem);
        if (sem_unlink(SEM_MUTEX) == -1 && errno != ENOENT)
            perror("sem_unlink");
    }
}

/* ── reap_children ── */
static void reap_children(void)
{
    for (int i = 0; i < g_num_children; i++) {
        if (g_children[i] > 0) {
            printf("[Orchestrator] SIGTERM -> pid %d\n", g_children[i]);
            if (kill(g_children[i], SIGTERM) == -1 && errno != ESRCH)
                perror("kill");
        }
    }
    for (int i = 0; i < g_num_children; i++) {
        if (g_children[i] <= 0) continue;
        int status, waited = 0;
        while (waited < 30) {
            pid_t r = waitpid(g_children[i], &status, WNOHANG);
            if (r == g_children[i]) {
                if (WIFEXITED(status))
                    printf("[Orchestrator] pid %d exited (%d)\n",
                           g_children[i], WEXITSTATUS(status));
                else if (WIFSIGNALED(status))
                    printf("[Orchestrator] pid %d killed (sig %d)\n",
                           g_children[i], WTERMSIG(status));
                break;
            }
            if (r == -1 && errno == ECHILD) break;
            struct timespec ts = {0, 100000000L};
            while (nanosleep(&ts, &ts) == -1 && errno == EINTR) ;
            waited++;
        }
        if (waited == 30) {
            fprintf(stderr, "[Orchestrator] SIGKILL -> pid %d\n",
                    g_children[i]);
            kill(g_children[i], SIGKILL);
            waitpid(g_children[i], &status, 0);
        }
    }
}

/* ──────────────────────────────────────────────────────────────
 * feeder_loop — inject products into MQ_RAW (g_mq[0])
 * ────────────────────────────────────────────────────────────── */
static void feeder_loop(void)
{
    for (int id = 1; id <= TOTAL_PRODUCTS && !g_shutdown; id++) {
        Product p;
        memset(&p, 0, sizeof(p));
        p.id = id;

        printf("[Feeder] injecting #%d\n", id); fflush(stdout);

        int r;
        do {
            r = mq_send(g_mq[0], (const char *)&p, sizeof(p), 0);
        } while (r == -1 && errno == EINTR && !g_shutdown);

        if (r == -1 && errno != EINTR) {
            perror("mq_send feeder"); break;
        }
    }
    printf("[Feeder] done injecting %d products\n", TOTAL_PRODUCTS);
    fflush(stdout);
}

static void sink_loop(void)
{
    Product p;
    unsigned int prio = 0;

    printf("[Sink] draining finished-goods queue...\n"); fflush(stdout);

    while (!g_shutdown) {
        /* Check completion */
        int done;
        int r;
        do { r = sem_wait(g_sem); } while (r == -1 && errno == EINTR);
        done = g_state->total_completed;
        sem_post(g_sem);

        if (done >= TOTAL_PRODUCTS) {
            printf("[Sink] all %d products accounted for.\n",
                   TOTAL_PRODUCTS);
            fflush(stdout);
            break;
        }

        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_nsec += 100000000L;         /* +100 ms                  */
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec++;
            deadline.tv_nsec -= 1000000000L;
        }

        ssize_t nb = mq_timedreceive(g_mq[4],
                                     (char *)&p,
                                     sizeof(p),
                                     &prio,
                                     &deadline);
        if (nb == (ssize_t)sizeof(Product)) {
            /* Product drained — total_completed already updated by Stage-4 */
            printf("[Sink] drained product #%d (defect=%d)\n",
                   p.id, p.defect);
            fflush(stdout);
        } else if (nb == -1 && errno != ETIMEDOUT && errno != EINTR) {
            perror("mq_timedreceive sink");
            break;
        }
        /* ETIMEDOUT and EINTR are both normal — loop back and recheck       */
    }
}

/* ──────────────────────────────────────────────────────────────
 * main
 * ────────────────────────────────────────────────────────────── */
int main(void)
{
    /* ── Signals ── */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sig_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGINT,  &sa, NULL) == -1) { perror("sigaction"); exit(1); }
    if (sigaction(SIGTERM, &sa, NULL) == -1) { perror("sigaction"); exit(1); }

    /* ── IPC ── */
    printf("[Orchestrator pid=%d] setting up IPC...\n", getpid());
    setup_ipc();
    printf("[Orchestrator] IPC ready. MQ_MAX_MSG=%d TOTAL=%d\n",
           MQ_MAX_MSG, TOTAL_PRODUCTS);

    /* ── Fork workers ── */
    typedef void (*stage_fn)(mqd_t, mqd_t);
    struct { stage_fn fn; int in; int out; const char *label; }
    stages[NUM_STAGES] = {
        { stage_ingestion, 0, 1, "Ingestion" },
        { stage_assembly,  1, 2, "Assembly"  },
        { stage_qc,        2, 3, "QC"        },
        { stage_packaging, 3, 4, "Packaging" },
    };

    for (int i = 0; i < NUM_STAGES; i++) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork worker");
            g_state->shutdown = 1;
            reap_children(); cleanup_ipc(); exit(EXIT_FAILURE);
        }
        if (pid == 0) {
            if (g_shm_fd != -1) close(g_shm_fd);
            stages[i].fn(g_mq[stages[i].in], g_mq[stages[i].out]);
            /* never returns */
        }
        g_children[g_num_children++] = pid;
        printf("[Orchestrator] forked %s pid=%d\n", stages[i].label, pid);
    }

    /* ── Fork dashboard ── */
    {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork dashboard");
            g_state->shutdown = 1;
            reap_children(); cleanup_ipc(); exit(EXIT_FAILURE);
        }
        if (pid == 0) {
            for (int i = 0; i < NUM_QUEUES; i++)
                if (g_mq[i] != (mqd_t)-1) mq_close(g_mq[i]);
            if (g_shm_fd != -1) close(g_shm_fd);
            run_dashboard();   /* never returns */
        }
        g_children[g_num_children++] = pid;
        printf("[Orchestrator] forked dashboard pid=%d\n", pid);
    }

    /* ── Feed → Drain ── */
    feeder_loop();
    if (!g_shutdown) sink_loop();

    /* Signal all children to stop */
    int r;
    do { r = sem_wait(g_sem); } while (r == -1 && errno == EINTR);
    g_state->shutdown = 1;
    sem_post(g_sem);

    reap_children();
    cleanup_ipc();

    printf("[Orchestrator] clean exit.\n");
    return EXIT_SUCCESS;
}