/* Keeps the game thread and the render thread on the fast cores of a big.LITTLE phone.
   A mid-range SoC (Snapdragon 720G: 2 x Cortex-A76 + 6 x Cortex-A55; Helio G9x; Exynos 98x) has a few fast cores and a
   cluster of slow ones. The Linux scheduler moves a thread that sleeps every frame (the game thread and the render thread
   both wait on each other) down to the slow cluster, where the same work takes 2 to 3 times as long: the render thread's
   18 to 24 ms per frame in the logs. The two threads that decide the frame rate are restricted to every core that is not in
   the slowest cluster; audio, movies and the driver's own threads stay where the system puts them.
   <save>/cpu_affinity.txt containing 0 switches this off. */
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "usm_android.h"

#define MAXCPU 32

static unsigned long g_mask[MAXCPU / (8 * sizeof(unsigned long)) ? MAXCPU / (8 * sizeof(unsigned long)) : 1];
static int g_big;   /* cores in the mask; 0 = leave scheduling alone */

static long read_freq(int cpu) {
    char p[96];
    long v = 0;
    snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", cpu);
    FILE* f = fopen(p, "r");
    if (!f) {
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", cpu);
        f = fopen(p, "r");
    }
    if (f) {
        if (fscanf(f, "%ld", &v) != 1) v = 0;
        fclose(f);
    }
    return v;
}

static void probe(void) {
    int on = 1;
    FILE* f = fopen(USM_DIR "cpu_affinity.txt", "r");
    if (f) {
        if (fscanf(f, "%d", &on) != 1) on = 1;
        fclose(f);
    }
    if (!on) {
        vlog("cpu: affinity off (cpu_affinity.txt)\n");
        return;
    }
    long n = sysconf(_SC_NPROCESSORS_CONF), fr[MAXCPU];
    if (n > MAXCPU) n = MAXCPU;
    long lo = 0, hi = 0;
    for (int i = 0; i < n; i++) {
        fr[i] = read_freq(i);
        if (fr[i] > 0 && (!lo || fr[i] < lo)) lo = fr[i];
        if (fr[i] > hi) hi = fr[i];
    }
    if (!lo || lo == hi) {  /* one cluster, or the frequencies cannot be read: nothing to choose between */
        vlog("cpu: %ld cores, no big/little split found: scheduling left alone\n", n);
        return;
    }
    for (int i = 0; i < n; i++)
        if (fr[i] > lo) {
            g_mask[i / (8 * sizeof(unsigned long))] |= 1ul << (i % (8 * sizeof(unsigned long)));
            g_big++;
        }
    vlog("cpu: %ld cores, %d fast ones (max %ld MHz; the slow cluster tops out at %ld MHz)\n", n, g_big, hi / 1000, lo / 1000);
}

/* the calling thread: only the fast cores. Cheap and safe to call from any thread, any number of times. */
void usm_prefer_big_cores(const char* who) {
    static int probed;
    if (!probed) probed = 1, probe();
    if (!g_big) return;
    if (syscall(SYS_sched_setaffinity, 0, sizeof g_mask, g_mask) == 0) vlog("cpu: %s thread on the %d fast cores\n", who, g_big);
    else vlog("cpu: %s thread: sched_setaffinity refused\n", who);
}
