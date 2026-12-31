// Minimal POSIX local-system shim for Blood.
// Eliminates `date` and `kill` subprocess forks and `/proc/self/stat` reads.

#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

uint64_t bs_sys_local_clock(uint8_t *out, uint64_t out_cap) {
    if (!out || out_cap < 8u) return 0u;
    time_t now = time(NULL);
    if (now == (time_t)-1) return 0u;
    struct tm tm_buf;
    if (!localtime_r(&now, &tm_buf)) return 0u;
    char tmp[128];
    size_t n = strftime(tmp, sizeof(tmp), "%H:%M \xC2\xB7 %a %d %b", &tm_buf);
    if (n == 0u) return 0u;
    if ((uint64_t)n > out_cap) n = (size_t)out_cap;
    memcpy(out, tmp, n);
    return (uint64_t)n;
}

int64_t bs_sys_self_pid(void) {
    return (int64_t)getpid();
}

int64_t bs_sys_kill_term(int64_t pid) {
    if (pid <= 1) return -1;
    return (int64_t)kill((pid_t)pid, SIGTERM);
}
