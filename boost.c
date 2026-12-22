/* boost: naikkan uclamp.min top-app saat ada CPU contention (PSI).
 * Pakai: boost [target 10-60] [durasi_ms 200-2000] | boost stop */
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NODE "/dev/cpuctl/top-app/cpu.uclamp.min"
#define PSI  "/proc/pressure/cpu"
#define PIDF "/data/local/tmp/boost.pid"
#define TRIGGER "some 50000 500000" /* bangun: stall 50 ms dalam 500 ms */
#define STALL 10000ULL              /* perpanjang: stall (us) per 100 ms */

static volatile sig_atomic_t quit;
static void on_signal(int s) { (void)s; quit = 1; }

static int read_file(const char *path, char *buf, size_t n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t r = read(fd, buf, n - 1);
    close(fd);
    if (r < 0) return -1;
    buf[r] = '\0';
    return 0;
}

static int write_file(const char *path, const char *val) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    ssize_t r = write(fd, val, strlen(val));
    close(fd);
    return r < 0 ? -1 : 0;
}

static unsigned long long total_stall(void) {
    char buf[256], *p;
    if (read_file(PSI, buf, sizeof buf) || !(p = strstr(buf, "total="))) return 0;
    return strtoull(p + 6, NULL, 10); /* baris pertama = "some" */
}

static pid_t running_pid(void) {
    char buf[64], path[64];
    if (read_file(PIDF, buf, sizeof buf)) return 0;
    pid_t pid = (pid_t)atoi(buf);
    if (pid <= 0) return 0;
    snprintf(path, sizeof path, "/proc/%d/comm", (int)pid);
    if (read_file(path, buf, sizeof buf) || strcmp(buf, "boost\n")) return 0;
    return pid;
}

/* satu pulse: naikkan, tahan selama masih ada contention, kembalikan */
static void pulse(int target, int ticks) {
    char base[32], now[32], val[16];
    if (read_file(NODE, base, sizeof base) || atof(base) >= target) {
        usleep(100000);
        return;
    }
    snprintf(val, sizeof val, "%d", target);
    if (write_file(NODE, val)) return;

    unsigned long long prev = total_stall();
    for (int left = ticks; left > 0 && !quit; left--) {
        usleep(100000);
        unsigned long long cur = total_stall();
        if (cur - prev >= STALL) left = ticks + 1;
        prev = cur;
    }
    /* jangan timpa jika sudah diubah pihak lain */
    if (!read_file(NODE, now, sizeof now) && atof(now) == target)
        write_file(NODE, base);
}

int main(int argc, char **argv) {
    pid_t old = running_pid();
    if (argc > 1 && !strcmp(argv[1], "stop")) {
        if (old && !kill(old, SIGTERM)) { puts("Boost dihentikan"); return 0; }
        puts("Boost tidak berjalan");
        return 1;
    }

    int target = argc > 1 ? atoi(argv[1]) : 30;
    int dur = argc > 2 ? atoi(argv[2]) : 600;
    if (target < 10 || target > 100 || target % 5 || dur < 200 || dur > 2000 || dur % 100) {
        puts("Target 10-60 (kelipatan 5), durasi 200-2000 (kelipatan 100)");
        return 1;
    }
    if (getuid() != 0) { puts("Butuh root"); return 1; }
    if (old) { kill(old, SIGTERM); sleep(1); }

    struct pollfd p = { .fd = open(PSI, O_RDWR | O_NONBLOCK | O_CLOEXEC), .events = POLLPRI };
    if (p.fd < 0 || write(p.fd, TRIGGER, sizeof TRIGGER) < 0) { perror(PSI); return 1; }
    if (access(NODE, W_OK)) { perror(NODE); return 1; }

    printf("Boost aktif: %d%%, %d ms\n", target, dur);
    fflush(stdout);
    if (daemon(0, 0)) { perror("daemon"); return 1; }

    char pid[16];
    snprintf(pid, sizeof pid, "%d", (int)getpid());
    write_file(PIDF, pid);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal; /* tanpa SA_RESTART agar poll() terputus */
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    /* saat idle proses tidur di poll(), tanpa polling berkala */
    while (!quit) {
        if (poll(&p, 1, -1) <= 0) continue;
        if (p.revents & POLLERR) break;
        if (p.revents & POLLPRI) {
            pulse(target, dur / 100);
            poll(&p, 1, 0); /* buang event lama */
        }
    }
    unlink(PIDF);
    return 0;
}
