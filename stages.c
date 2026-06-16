#include "stages.h"

/* ──────────────────────────────────────────────────────────────
 * Module-private IPC handles (re-opened by name in each child)
 * ────────────────────────────────────────────────────────────── */
static sem_t        *s_sem   = SEM_FAILED;
static FactoryState *s_state = NULL;

/* ── sem helpers ── */
static void sem_lock(void)
{
    int r;
    do { r = sem_wait(s_sem); } while (r == -1 && errno == EINTR);
    if (r == -1) perror("sem_wait [worker]");
}
static void sem_unlock(void)
{
    if (sem_post(s_sem) == -1) perror("sem_post [worker]");
}

/* ── nanosleep wrapper – restart on EINTR ── */
static void work_sleep_us(useconds_t us)
{
    struct timespec rem = {
        .tv_sec  = (long)(us / 1000000U),
        .tv_nsec = (long)((us % 1000000U) * 1000UL)
    };
    while (nanosleep(&rem, &rem) == -1 && errno == EINTR) ;
}

/* ── Blocking receive: returns 1 ok, 0 = exit ── */
static int recv_product(mqd_t q, Product *out)
{
    unsigned int prio = 0;
    ssize_t nb;
    do {
        nb = mq_receive(q, (char *)out, sizeof(Product), &prio);
        if (nb == (ssize_t)sizeof(Product)) return 1;
        if (nb == -1 && errno == EINTR)     continue;
        if (nb == -1) { perror("mq_receive [worker]"); return 0; }
        fprintf(stderr, "[worker pid=%d] bad msg size %zd\n", getpid(), nb);
    } while (!s_state->shutdown);
    return 0;
}

/* ── Blocking send: returns 1 ok, 0 = exit ── */
static int send_product(mqd_t q, const Product *p)
{
    int r;
    do {
        r = mq_send(q, (const char *)p, sizeof(Product), 0);
        if (r == 0)            return 1;
        if (errno == EINTR)    continue;
        perror("mq_send [worker]"); return 0;
    } while (!s_state->shutdown);
    return 0;
}

/* ── Attach to named semaphore + shared memory ── */
static void worker_attach_ipc(void)
{
    s_sem = sem_open(SEM_MUTEX, 0);
    if (s_sem == SEM_FAILED) { perror("sem_open [worker]"); exit(EXIT_FAILURE); }

    int fd = shm_open(SHM_NAME, O_RDWR, 0);
    if (fd == -1) { perror("shm_open [worker]"); exit(EXIT_FAILURE); }

    s_state = mmap(NULL, sizeof(FactoryState),
                   PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (s_state == MAP_FAILED) {
        perror("mmap [worker]"); close(fd); exit(EXIT_FAILURE);
    }
    close(fd);   /* fd not needed after mmap */
}

void stage_ingestion(mqd_t in_q, mqd_t out_q)
{
    worker_attach_ipc();
    const int IDX = 0;
    unsigned int seed = (unsigned int)(getpid() ^ IDX ^ (int)time(NULL));

    printf("[Stage-1/Ingestion pid=%d] ready\n", getpid()); fflush(stdout);

    while (!s_state->shutdown) {
        Product p;
        if (!recv_product(in_q, &p)) break;
        if (s_state->shutdown)       break;

        sem_lock();
        s_state->in_progress[IDX] = p.id;
        sem_unlock();

        work_sleep_us(300000U + (rand_r(&seed) % 400000U));

        sem_lock();
        s_state->in_progress[IDX] = 0;
        s_state->processed[IDX]++;
        sem_unlock();

        p.status |= STATUS_MACHINED;
        if (!send_product(out_q, &p)) break;
    }

    printf("[Stage-1/Ingestion pid=%d] exiting\n", getpid()); fflush(stdout);
    munmap(s_state, sizeof(FactoryState));
    sem_close(s_sem);
    exit(EXIT_SUCCESS);
}

void stage_assembly(mqd_t in_q, mqd_t out_q)
{
    worker_attach_ipc();
    const int IDX = 1;
    unsigned int seed = (unsigned int)(getpid() ^ IDX ^ (int)time(NULL));

    printf("[Stage-2/Assembly pid=%d] ready\n", getpid()); fflush(stdout);

    while (!s_state->shutdown) {
        Product p;
        if (!recv_product(in_q, &p)) break;
        if (s_state->shutdown)       break;

        sem_lock();
        s_state->in_progress[IDX] = p.id;
        sem_unlock();

        work_sleep_us(200000U + (rand_r(&seed) % 300000U));

        sem_lock();
        s_state->in_progress[IDX] = 0;
        s_state->processed[IDX]++;
        sem_unlock();

        p.status |= STATUS_ASSEMBLED;
        if (!send_product(out_q, &p)) break;
    }

    printf("[Stage-2/Assembly pid=%d] exiting\n", getpid()); fflush(stdout);
    munmap(s_state, sizeof(FactoryState));
    sem_close(s_sem);
    exit(EXIT_SUCCESS);
}

#define QC_DEFECT_RATE_PCT 15

void stage_qc(mqd_t in_q, mqd_t out_q)
{
    worker_attach_ipc();
    const int IDX = 2;
    unsigned int seed = (unsigned int)(getpid() ^ IDX ^ (int)time(NULL));

    printf("[Stage-3/QC pid=%d] ready (defect-rate=%d%%)\n",
           getpid(), QC_DEFECT_RATE_PCT); fflush(stdout);

    while (!s_state->shutdown) {
        Product p;
        if (!recv_product(in_q, &p)) break;
        if (s_state->shutdown)       break;

        sem_lock();
        s_state->in_progress[IDX] = p.id;
        sem_unlock();

        work_sleep_us(150000U + (rand_r(&seed) % 250000U));

        /* Random defect injection */
        if ((int)(rand_r(&seed) % 100) < QC_DEFECT_RATE_PCT) {
            p.defect = 1;
            printf("[Stage-3] Product #%d DEFECT\n", p.id); fflush(stdout);
        }

        sem_lock();
        s_state->in_progress[IDX] = 0;
        s_state->processed[IDX]++;
        if (p.defect) {
            s_state->defective[IDX]++;
            s_state->total_defective++;
        }
        sem_unlock();

        p.status |= STATUS_TESTED;
        if (!send_product(out_q, &p)) break;
    }

    printf("[Stage-3/QC pid=%d] exiting\n", getpid()); fflush(stdout);
    munmap(s_state, sizeof(FactoryState));
    sem_close(s_sem);
    exit(EXIT_SUCCESS);
}

void stage_packaging(mqd_t in_q, mqd_t out_q)
{
    worker_attach_ipc();
    const int IDX = 3;
    unsigned int seed = (unsigned int)(getpid() ^ IDX ^ (int)time(NULL));

    printf("[Stage-4/Packaging pid=%d] ready\n", getpid()); fflush(stdout);

    while (!s_state->shutdown) {
        Product p;
        if (!recv_product(in_q, &p)) break;
        if (s_state->shutdown)       break;

        sem_lock();
        s_state->in_progress[IDX] = p.id;
        sem_unlock();

        work_sleep_us(100000U + (rand_r(&seed) % 200000U));

        sem_lock();
        s_state->in_progress[IDX] = 0;
        s_state->processed[IDX]++;
        s_state->total_completed++;                 
        sem_unlock();

        p.status |= STATUS_PAINTED;

        printf("[Stage-4] Product #%d packaged (%s) total=%d\n",
               p.id,
               p.defect ? "QUARANTINE" : "OK",
               s_state->total_completed);
        fflush(stdout);

        if (!send_product(out_q, &p)) break;
    }

    printf("[Stage-4/Packaging pid=%d] exiting\n", getpid()); fflush(stdout);
    munmap(s_state, sizeof(FactoryState));
    sem_close(s_sem);
    exit(EXIT_SUCCESS);
}