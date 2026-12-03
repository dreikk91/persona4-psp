/* b535 disk jobs: memory-stick work the drawing thread must not wait for, on one low-priority thread.
   PSP b534: a static pack group read (8 KB) took 861 ms in a cutscene while the game read its own files from the same
   stick, and 10 skin cache writes took 1.09 s in the frame a battle's characters first appeared; both ran on the
   drawing thread. A job is two functions: work() on the disk thread (sceIo calls and pure checks only: no malloc, free
   or p4_log, the arena and the log are the drawing thread's), then finish() on the drawing thread at the next
   disk_jobs_reap() (each frame) or disk_jobs_drain(). Jobs run and finish in the order posted. One producer (the drawing
   thread), one consumer (the disk thread). Without the thread (creation failed, or p4_disk_jobs 0) a job runs and
   finishes at once, as before b535.
   b536: priority 0x1a, above the game's threads (user_main 0x20, p4 0x1e), below audio (0x18) and flip (0x0f). b535
   had 0x28: in a CPU-bound battle (75 ms frames, the drawing thread never idle) the disk thread did not run at all
   (two jobs waited for minutes); its work is mostly waiting on the stick, so a higher priority costs little CPU. */
int p4_disk_jobs = 1;
typedef void (*DiskJobFn)(void *arg);
enum { DJ_SLOTS = 32 };
typedef struct { DiskJobFn work, finish; void *arg; } DiskJob;
static DiskJob dj_job[DJ_SLOTS];
static volatile unsigned dj_posted, dj_worked, dj_finished; /* counters: posted >= worked >= finished */
static SceUID dj_sema = -1;
static int dj_thread = -1, dj_failed;
static unsigned dj_jobs, dj_waits, dj_sync;

static int dj_main(SceSize args, void *argp)
{
    (void)args, (void)argp;
    for (;;) {
        sceKernelWaitSema(dj_sema, 1, 0);
        while (dj_worked != dj_posted) {
            DiskJob *j = &dj_job[dj_worked % DJ_SLOTS];
            __asm__ volatile("" ::: "memory");
            if (j->work)
                j->work(j->arg);
            __asm__ volatile("" ::: "memory");
            dj_worked++;
        }
    }
    return 0;
}

static int dj_start(void)
{
    if (dj_thread >= 0)
        return 1;
    if (dj_failed || !p4_disk_jobs)
        return 0;
    dj_sema = sceKernelCreateSema("p4disk", 0, 0, 1 << 20, 0);
    dj_thread = dj_sema >= 0 ? sceKernelCreateThread("p4disk", dj_main, 0x1a, 8192, PSP_THREAD_ATTR_USER, 0) : -1;
    if (dj_thread < 0 || sceKernelStartThread(dj_thread, 0, 0) < 0) {
        p4_log("disk jobs: thread failed %x, disk work stays on the drawing thread\n", dj_thread);
        dj_failed = 1, dj_thread = -1;
        return 0;
    }
    return 1;
}

/* the finished jobs' finish(), in order */
static void disk_jobs_reap(void)
{
    while (dj_finished != dj_worked) {
        __asm__ volatile("" ::: "memory");
        DiskJob *j = &dj_job[dj_finished % DJ_SLOTS];
        if (j->finish)
            j->finish(j->arg);
        j->work = j->finish = 0, j->arg = 0;
        dj_finished++;
    }
}

/* every posted job worked and finished (before a movie, or when the ring is full) */
static void disk_jobs_drain(void)
{
    if (dj_posted != dj_worked)
        dj_waits++;
    while (dj_posted != dj_worked)
        sceKernelDelayThread(1000);
    disk_jobs_reap();
}

static void disk_job_post(DiskJobFn work, DiskJobFn finish, void *arg)
{
    dj_jobs++;
    if (!dj_start()) {
        dj_sync++;
        if (work) work(arg);
        if (finish) finish(arg);
        return;
    }
    if (dj_posted - dj_finished >= DJ_SLOTS)
        disk_jobs_drain();
    dj_job[dj_posted % DJ_SLOTS] = (DiskJob){ work, finish, arg };
    __asm__ volatile("" ::: "memory");
    dj_posted++;
    sceKernelSignalSema(dj_sema, 1);
}

static int disk_jobs_busy(void) { return dj_posted != dj_finished; }
