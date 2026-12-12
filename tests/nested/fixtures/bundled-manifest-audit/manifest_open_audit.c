/* Disposable LD_PRELOAD open-audit shim: counts exact-path open attempts
 * in the gated Hyprland process only. Built by bundled_manifest_audit.py
 * into the caller's scratch workdir; never installed.
 *
 * Scope is deliberately narrow: shader::load_package reads manifests via
 * std::ifstream, and earlier audit logs identified fopen/fopen64 as the
 * entry points actually reached. Only those two wrappers are interposed.
 * Paths are matched by exact string comparison against absolute canonical
 * paths supplied by the caller; no relative/dirfd resolution is attempted.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

typedef FILE *(*fopen_fn)(const char *, const char *);

static fopen_fn real_fopen, real_fopen64;
static int audit_fd = -1;
static bool audit_active;
static char audit_paths[8][1024];
static size_t audit_count;
static pthread_once_t audit_once = PTHREAD_ONCE_INIT;

static bool exe_matches(const char *want) {
    char exe[1024];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n < 0) return false;
    exe[n] = '\0';
    const char *base = strrchr(exe, '/');
    return strcmp(base ? base + 1 : exe, want) == 0;
}

static void init_audit(void) {
    int saved_errno = errno;
    real_fopen = (fopen_fn)dlsym(RTLD_NEXT, "fopen");
    real_fopen64 = (fopen_fn)dlsym(RTLD_NEXT, "fopen64");
    const char *log = getenv("HYPRIMATE_MANIFEST_AUDIT_LOG");
    const char *paths = getenv("HYPRIMATE_MANIFEST_AUDIT_PATHS");
    const char *exe = getenv("HYPRIMATE_MANIFEST_AUDIT_EXE");
    if (!log || !*log || !paths || !*paths) { errno = saved_errno; return; }
    if (exe && *exe && !exe_matches(exe)) { errno = saved_errno; return; }
    const char *p = paths;
    while (*p && audit_count < sizeof(audit_paths) / sizeof(audit_paths[0])) {
        const char *sep = strchr(p, ':');
        size_t len = sep ? (size_t)(sep - p) : strlen(p);
        if (len && len < sizeof(audit_paths[0])) {
            memcpy(audit_paths[audit_count], p, len);
            audit_paths[audit_count][len] = '\0';
            audit_count++;
        }
        if (!sep) break;
        p = sep + 1;
    }
    if (!audit_count) { errno = saved_errno; return; }
    long fd = syscall(SYS_openat, AT_FDCWD, log,
                      O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) { errno = saved_errno; return; }
    audit_fd = (int)fd;
    audit_active = true;
    errno = saved_errno;
}

static void record_attempt(const char *path, const char *func, bool ok) {
    if (!audit_active || !path) return;
    bool match = false;
    for (size_t i = 0; i < audit_count; i++)
        if (strcmp(path, audit_paths[i]) == 0) { match = true; break; }
    if (!match) return;
    int saved_errno = errno;
    char line[2200];
    int len = snprintf(line, sizeof(line), "%s\t%s\t%s\n", path, func,
                       ok ? "ok" : "fail");
    if (len >= (int)sizeof(line)) len = (int)sizeof(line) - 1;
    if (len > 0) {
        ssize_t ignored = write(audit_fd, line, (size_t)len);
        (void)ignored;
    }
    errno = saved_errno;
}

FILE *fopen(const char *path, const char *mode) {
    pthread_once(&audit_once, init_audit);
    FILE *result = real_fopen ? real_fopen(path, mode) : NULL;
    int saved_errno = errno;
    record_attempt(path, "fopen", result != NULL);
    errno = saved_errno;
    return result;
}

FILE *fopen64(const char *path, const char *mode) {
    pthread_once(&audit_once, init_audit);
    fopen_fn real = real_fopen64 ? real_fopen64 : real_fopen;
    FILE *result = real ? real(path, mode) : NULL;
    int saved_errno = errno;
    record_attempt(path, "fopen64", result != NULL);
    errno = saved_errno;
    return result;
}
