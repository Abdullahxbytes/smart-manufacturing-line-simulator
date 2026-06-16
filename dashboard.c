#include "stages.h"

static sem_t        *d_sem   = SEM_FAILED;
static FactoryState *d_state = NULL;

static volatile sig_atomic_t d_quit      = 0;   /* set by signal or 'q'    */
static volatile sig_atomic_t d_complete  = 0;   /* set when all done       */

static void dash_sig_handler(int sig)
{
    (void)sig;
    d_quit = 1;   /* second Ctrl-C while on the "press any key" screen exits */
}


static void dashboard_attach_ipc(void)
{
    d_sem = sem_open(SEM_MUTEX, 0);
    if (d_sem == SEM_FAILED) {
        perror("sem_open [dashboard]");
        exit(EXIT_FAILURE);
    }

    int fd = shm_open(SHM_NAME, O_RDWR, 0);
    if (fd == -1) {
        perror("shm_open [dashboard]");
        exit(EXIT_FAILURE);
    }

    d_state = mmap(NULL, sizeof(FactoryState),
                   PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (d_state == MAP_FAILED) {
        perror("mmap [dashboard]");
        close(fd);
        exit(EXIT_FAILURE);
    }
    close(fd);
}

/*Semaphore helpers*/
static void dash_lock(void)
{
    int r;
    do { r = sem_wait(d_sem); } while (r == -1 && errno == EINTR);
    if (r == -1) perror("sem_wait [dashboard]");
}

static void dash_unlock(void)
{
    if (sem_post(d_sem) == -1)
        perror("sem_post [dashboard]");
}


/* Colour-pair indices */
#define CP_HEADER  1   /* Cyan bold  – titles / stage names               */
#define CP_NORMAL  2   /* Green      – healthy counts                      */
#define CP_DEFECT  3   /* Red bold   – defect counts                       */
#define CP_ACTIVE  4   /* Yellow     – product currently in stage          */
#define CP_BORDER  5   /* White      – box lines (ASCII)                   */
#define CP_DIM     6   /* White dim  – idle / zero values                  */
#define CP_BANNER  7   /* Black on Green – completion banner               */

/* ──────────────────────────────────────────────────────────────
 * Box geometry 
 * ────────────────────────────────────────────────────────────── */
#define BOX_COL    2
#define BOX_WIDTH  72

/* Column offsets from (BOX_COL + 1) */
#define COL_STAGE    1
#define COL_DONE    17
#define COL_DEFECT  28
#define COL_INFLIGHT 40
#define COL_PCT     55
#define COL_BAR     63

static void draw_hline_ascii(int row, int col, int width,
                              char left, char fill, char right)
{
    if (has_colors()) attron(COLOR_PAIR(CP_BORDER));
    mvaddch(row, col, (chtype)left);
    for (int i = 1; i < width - 1; i++)
        addch((chtype)fill);
    addch((chtype)right);
    if (has_colors()) attroff(COLOR_PAIR(CP_BORDER));
}

/* ASCII vertical borders for a row */
static void draw_vborder_ascii(int row, int col, int width)
{
    if (has_colors()) attron(COLOR_PAIR(CP_BORDER));
    mvaddch(row, col,             '|');
    mvaddch(row, col + width - 1, '|');
    if (has_colors()) attroff(COLOR_PAIR(CP_BORDER));
}

static void draw_dashboard(const FactoryState *s)
{
    clear();

    /* ── Top border ── */
    draw_hline_ascii(0, BOX_COL, BOX_WIDTH, '+', '-', '+');

    /* ── Title ── */
    draw_vborder_ascii(1, BOX_COL, BOX_WIDTH);
    if (has_colors()) attron(COLOR_PAIR(CP_HEADER) | A_BOLD);
    mvprintw(1, BOX_COL + 2,
             "  SMART MANUFACTURING SIMULATOR  --  Live Dashboard");
    if (has_colors()) attroff(COLOR_PAIR(CP_HEADER) | A_BOLD);

    /* ── Title / column-header separator (double-dash for emphasis) ── */
    draw_hline_ascii(2, BOX_COL, BOX_WIDTH, '+', '=', '+');

    /* ── Column headers ── */
    draw_vborder_ascii(3, BOX_COL, BOX_WIDTH);
    if (has_colors()) attron(COLOR_PAIR(CP_BORDER) | A_BOLD);
    mvprintw(3, BOX_COL + COL_STAGE,    "%-15s", "STAGE");
    mvprintw(3, BOX_COL + COL_DONE,     "%-10s", "DONE");
    mvprintw(3, BOX_COL + COL_DEFECT,   "%-14s", "DEFECTS");
    mvprintw(3, BOX_COL + COL_INFLIGHT, "%-14s", "IN-FLIGHT");
    mvprintw(3, BOX_COL + COL_PCT,      "%-8s",  "DEFECT%");
    mvprintw(3, BOX_COL + COL_BAR,      "%-7s",  "LOAD");
    if (has_colors()) attroff(COLOR_PAIR(CP_BORDER) | A_BOLD);

    /* ── Header / data separator ── */
    draw_hline_ascii(4, BOX_COL, BOX_WIDTH, '+', '-', '+');

    /* ── Per-stage data rows ── */
    for (int i = 0; i < NUM_STAGES; i++) {
        int row = 5 + (i * 2);   /* rows 5, 7, 9, 11 */

        draw_vborder_ascii(row, BOX_COL, BOX_WIDTH);

        /* Stage name */
        if (has_colors()) attron(COLOR_PAIR(CP_HEADER));
        mvprintw(row, BOX_COL + COL_STAGE, "%-15.15s", s->stage_name[i]);
        if (has_colors()) attroff(COLOR_PAIR(CP_HEADER));

        /* Done count */
        if (has_colors()) attron(COLOR_PAIR(CP_NORMAL));
        mvprintw(row, BOX_COL + COL_DONE, "%-10d", s->processed[i]);
        if (has_colors()) attroff(COLOR_PAIR(CP_NORMAL));

        /* Defect count — red if non-zero */
        if (s->defective[i] > 0) {
            if (has_colors()) attron(COLOR_PAIR(CP_DEFECT) | A_BOLD);
            mvprintw(row, BOX_COL + COL_DEFECT, "%-14d", s->defective[i]);
            if (has_colors()) attroff(COLOR_PAIR(CP_DEFECT) | A_BOLD);
        } else {
            if (has_colors()) attron(COLOR_PAIR(CP_DIM));
            mvprintw(row, BOX_COL + COL_DEFECT, "%-14d", 0);
            if (has_colors()) attroff(COLOR_PAIR(CP_DIM));
        }

        /* FIX-2: In-Flight — plain ASCII ">" prefix, correct field width.
         * s->in_progress[i] holds the product ID (non-zero) or 0 = idle.  */
        if (s->in_progress[i] > 0) {
            if (has_colors()) attron(COLOR_PAIR(CP_ACTIVE) | A_BOLD);
            /* "> #<id>" left-justified in 14 chars */
            mvprintw(row, BOX_COL + COL_INFLIGHT,
                     "> #%-11d", s->in_progress[i]);
            if (has_colors()) attroff(COLOR_PAIR(CP_ACTIVE) | A_BOLD);
        } else {
            if (has_colors()) attron(COLOR_PAIR(CP_DIM));
            mvprintw(row, BOX_COL + COL_INFLIGHT, "%-14s", "idle");
            if (has_colors()) attroff(COLOR_PAIR(CP_DIM));
        }

        /* Defect percentage */
        float pct = (s->processed[i] > 0)
                    ? (100.0f * s->defective[i] / s->processed[i])
                    : 0.0f;
        if (pct >= 20.0f) {
            if (has_colors()) attron(COLOR_PAIR(CP_DEFECT) | A_BOLD);
        } else {
            if (has_colors()) attron(COLOR_PAIR(CP_NORMAL));
        }
        mvprintw(row, BOX_COL + COL_PCT, "%5.1f%%  ", pct);
        if (has_colors()) attroff(A_BOLD | COLOR_PAIR(CP_DEFECT)
                                         | COLOR_PAIR(CP_NORMAL));

        /* FIX-1: ASCII load bar — '#' for filled, '.' for empty
         * Bar width = 6; each block represents TOTAL_PRODUCTS/6 items.    */
        {
            int bar_width = 6;
            int filled = (s->processed[i] * bar_width) / TOTAL_PRODUCTS;
            if (filled > bar_width) filled = bar_width;

            if (has_colors()) attron(COLOR_PAIR(CP_NORMAL));
            mvaddch(row, BOX_COL + COL_BAR, '[');
            for (int b = 0; b < bar_width; b++)
                addch((chtype)(b < filled ? '#' : '.'));
            addch(']');
            if (has_colors()) attroff(COLOR_PAIR(CP_NORMAL));
        }

        /* Inner row separator (not after the last stage row) */
        if (i < NUM_STAGES - 1)
            draw_hline_ascii(row + 1, BOX_COL, BOX_WIDTH, '+', '-', '+');
    }

    /* ── Data / totals separator ── */
    draw_hline_ascii(12, BOX_COL, BOX_WIDTH, '+', '=', '+');

    /* ── Totals row ── */
    draw_vborder_ascii(13, BOX_COL, BOX_WIDTH);

    if (has_colors()) attron(COLOR_PAIR(CP_HEADER) | A_BOLD);
    mvprintw(13, BOX_COL + COL_STAGE, "%-15s", "TOTALS");
    if (has_colors()) attroff(COLOR_PAIR(CP_HEADER) | A_BOLD);

    if (has_colors()) attron(COLOR_PAIR(CP_NORMAL) | A_BOLD);
    mvprintw(13, BOX_COL + COL_DONE,
             "%d / %-5d", s->total_completed, TOTAL_PRODUCTS);
    if (has_colors()) attroff(COLOR_PAIR(CP_NORMAL) | A_BOLD);

    if (s->total_defective > 0) {
        if (has_colors()) attron(COLOR_PAIR(CP_DEFECT) | A_BOLD);
        mvprintw(13, BOX_COL + COL_DEFECT, "%-14d", s->total_defective);
        if (has_colors()) attroff(COLOR_PAIR(CP_DEFECT) | A_BOLD);
    } else {
        if (has_colors()) attron(COLOR_PAIR(CP_DIM));
        mvprintw(13, BOX_COL + COL_DEFECT, "%-14d", 0);
        if (has_colors()) attroff(COLOR_PAIR(CP_DIM));
    }

    float total_pct = (s->total_completed > 0)
                      ? (100.0f * s->total_defective / s->total_completed)
                      : 0.0f;
    if (has_colors())
        attron(COLOR_PAIR(total_pct >= 20.0f ? CP_DEFECT : CP_NORMAL));
    mvprintw(13, BOX_COL + COL_PCT, "%5.1f%%  ", total_pct);
    if (has_colors())
        attroff(COLOR_PAIR(CP_DEFECT) | COLOR_PAIR(CP_NORMAL));

    /* ── Bottom border ── */
    draw_hline_ascii(14, BOX_COL, BOX_WIDTH, '+', '-', '+');

    /* ── Help / status line ── */
    if (has_colors()) attron(COLOR_PAIR(CP_DIM));
    mvprintw(16, BOX_COL, " [q] Quit   [Ctrl-C] Shutdown   Refresh: 200ms");
    if (has_colors()) attroff(COLOR_PAIR(CP_DIM));
}

/* ──────────────────────────────────────────────────────────────
 * FIX-3: draw_completion_banner
 *
 * Overwrites rows 18-20 with a prominent "COMPLETE" notice and
 * blocks until the user presses any key (or a second SIGINT).
 * Called after the main loop exits due to completion or shutdown.
 * ────────────────────────────────────────────────────────────── */
static void draw_completion_banner(const FactoryState *s)
{
    /* Draw the banner rows inside the existing box area */
    if (has_colors()) attron(COLOR_PAIR(CP_BANNER) | A_BOLD);
    mvprintw(18, BOX_COL,
             "  ** SIMULATION COMPLETE: %d products processed, "
             "%d defective (%.1f%%) **  ",
             s->total_completed,
             s->total_defective,
             (s->total_completed > 0)
                 ? (100.0f * s->total_defective / s->total_completed)
                 : 0.0f);
    if (has_colors()) attroff(COLOR_PAIR(CP_BANNER) | A_BOLD);

    if (has_colors()) attron(COLOR_PAIR(CP_HEADER) | A_BOLD);
    mvprintw(20, BOX_COL,
             "  Press ANY KEY to return to the terminal...");
    if (has_colors()) attroff(COLOR_PAIR(CP_HEADER) | A_BOLD);

    refresh();

    /* Reset d_quit so that SIGTERM sent by the orchestrator during
     * child reaping does not silently skip the keypress wait.
     * Only a second manual Ctrl-C (SIGINT) should force-exit.       */
    d_quit = 0;

    /* Switch getch() to blocking mode so we do not busy-spin */
    nodelay(stdscr, FALSE);

    while (1) {
        int ch = getch();

        /* Any real key (Enter, Space, letters, arrows …) exits */
        if (ch != ERR && ch != KEY_RESIZE)
            break;

        /* A second deliberate Ctrl-C from the user also exits */
        if (d_quit)
            break;
    }

    /* Restore non-blocking mode in case anything runs after this */
    nodelay(stdscr, TRUE);
}

/* ──────────────────────────────────────────────────────────────
 * run_dashboard — entry point called from main.c after fork()
 * ────────────────────────────────────────────────────────────── */
void run_dashboard(void)
{
    /* ── Signal handlers ── */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = dash_sig_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;   /* No SA_RESTART: let nanosleep return EINTR          */

    if (sigaction(SIGINT,  &sa, NULL) == -1) perror("sigaction SIGINT  [dash]");
    if (sigaction(SIGTERM, &sa, NULL) == -1) perror("sigaction SIGTERM [dash]");

    /* ── Attach IPC ── */
    dashboard_attach_ipc();

    /* ── ncurses init ── */
    if (initscr() == NULL) {
        fprintf(stderr, "[dashboard] initscr() failed\n");
        exit(EXIT_FAILURE);
    }

    cbreak();
    noecho();
    curs_set(0);              /* Hide cursor                                  */
    nodelay(stdscr, TRUE);    /* Non-blocking getch()                         */
    keypad(stdscr, TRUE);

    if (has_colors()) {
        start_color();
        use_default_colors();                              /* transparent bg  */
        init_pair(CP_HEADER, COLOR_CYAN,    -1);
        init_pair(CP_NORMAL, COLOR_GREEN,   -1);
        init_pair(CP_DEFECT, COLOR_RED,     -1);
        init_pair(CP_ACTIVE, COLOR_YELLOW,  -1);
        init_pair(CP_BORDER, COLOR_WHITE,   -1);
        init_pair(CP_DIM,    COLOR_WHITE,   -1);
        init_pair(CP_BANNER, COLOR_BLACK,   COLOR_GREEN); /* completion msg  */
    }

    /* ── Main 200ms refresh loop ── */
    while (!d_quit) {

        /* ── Check for simulation completion or orchestrator shutdown ── */
        dash_lock();
        int done     = d_state->total_completed;
        int shutdown = d_state->shutdown;
        dash_unlock();

        if (done >= TOTAL_PRODUCTS || shutdown) {
            d_complete = 1;
            break;   /* Exit loop; show completion banner before endwin()    */
        }

        /* ── Snapshot shared state ── */
        FactoryState snap;
        dash_lock();
        memcpy(&snap, d_state, sizeof(FactoryState));
        dash_unlock();

        /* ── Redraw ── */
        draw_dashboard(&snap);
        refresh();

        /* ── Non-blocking key check ── */
        int ch = getch();
        if (ch == 'q' || ch == 'Q') {
            dash_lock();
            d_state->shutdown = 1;
            dash_unlock();
            d_quit = 1;
            break;
        }

        /* ── Sleep 200ms, restart on EINTR ── */
        struct timespec rem = { .tv_sec = 0, .tv_nsec = 200000000L };
        while (nanosleep(&rem, &rem) == -1 && errno == EINTR)
            if (d_quit) break;
    }

    /* ── FIX-3: If simulation completed normally, hold screen ── */
    /* ── Hold screen on completion — always show banner if all done ── */
    if (d_complete) {
        FactoryState final_snap;
        dash_lock();
        memcpy(&final_snap, d_state, sizeof(FactoryState));
        dash_unlock();

        /* Force total_completed to full count so dashboard shows 50/50 */
        final_snap.total_completed = TOTAL_PRODUCTS;

        draw_dashboard(&final_snap);
        draw_completion_banner(&final_snap);
        /* draw_completion_banner() blocks until keypress — endwin()
         * is only called after the user presses a key below.          */
    }

    /* ── Restore terminal ── */
    endwin();

    printf("\n[Dashboard pid=%d] exiting\n", getpid());
    fflush(stdout);

    munmap(d_state, sizeof(FactoryState));
    sem_close(d_sem);

    exit(EXIT_SUCCESS);
}