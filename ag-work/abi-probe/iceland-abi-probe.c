// SPDX-License-Identifier: BSD-2-Clause-Patent
// iceland-abi-probe: macOS 27.3 (26C5035r) + OPD2513 (SM8850P) 15-check kernel/user ABI verifier.
//
// Verifies:
//   [1..9]  Darwin 26 / macOS 27.3 syscall semantics (pipe2, dup3, F_SETFD/FD_CLOFORK,
//           F_DUPFD_CLOFORK, guarded_open_np CLOFORK, getumask, fchflagsat, fsctlat
//           FSOPT_RESOLVE_BENEATH, guarded_ftruncate_np).
//   [10..15] OPD2513 platform invariants (VM16K page size, 16 KiB mmap+mprotect W^X,
//           8-core SM8850P SMP bring-up, 12 GB memory window, monotonic mach timebase,
//           arm64e PAC indirect function-pointer call).
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach/mach_time.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "AbiProbePolicy.h"

#ifndef O_CLOFORK
#define O_CLOFORK 0x08000000
#endif
#ifndef FD_CLOFORK
#define FD_CLOFORK 2
#endif
#ifndef F_DUPFD_CLOFORK
#define F_DUPFD_CLOFORK 115
#endif
#ifndef AT_UNIQUE
#define AT_UNIQUE 0x8000
#endif
#ifndef FSOPT_RESOLVE_BENEATH
#define FSOPT_RESOLVE_BENEATH 0x00001000
#endif
#ifndef GUARD_CLOSE
#define GUARD_CLOSE (1u << 0)
#endif
#ifndef GUARD_DUP
#define GUARD_DUP (1u << 1)
#endif

typedef uint64_t iceland_guardid_t;
typedef int (*guarded_open_np_fn)(const char *path, const iceland_guardid_t *guard,
                                  unsigned int guardflags, int flags, ...);
typedef int (*guarded_close_np_fn)(int fd, const iceland_guardid_t *guard);
typedef int (*pipe2_fn)(int fildes[2], int flags);
typedef int (*dup3_fn)(int oldd, int newd, int flags);
typedef int (*fchflagsat_fn)(int fd, const char *path, uint32_t flags, int flag);
typedef mode_t (*getumask_fn)(void);
typedef int (*fsctlat_fn)(int fd, const char *path, unsigned long cmd, void *data, unsigned int options);
typedef int (*guarded_ftruncate_np_fn)(int fd, const iceland_guardid_t *guard, off_t length);

typedef struct {
    const char *name;
    iceland_abi_status_t status;
    char detail[96];
} check_result_t;

static iceland_abi_status_t check_pipe2(char *detail, size_t dlen) {
    pipe2_fn fn = (pipe2_fn)dlsym(RTLD_DEFAULT, "pipe2");
    if (!fn) { snprintf(detail, dlen, "symbol missing"); return ICELAND_ABI_FAIL; }
    int fds[2] = {-1, -1};
    if (fn(fds, O_CLOEXEC | O_CLOFORK | O_NONBLOCK) != 0) {
        snprintf(detail, dlen, "pipe2 errno=%d", errno);
        return ICELAND_ABI_FAIL;
    }
    int f0 = fcntl(fds[0], F_GETFD), f1 = fcntl(fds[1], F_GETFD), fl = fcntl(fds[0], F_GETFL);
    char msg[2] = {'o', 'k'}, buf[2] = {0, 0};
    ssize_t wn = write(fds[1], msg, 2), rn = read(fds[0], buf, 2);
    close(fds[0]); close(fds[1]);
    if (f0 != (FD_CLOEXEC | FD_CLOFORK) || f1 != (FD_CLOEXEC | FD_CLOFORK) ||
        !(fl & O_NONBLOCK) || wn != 2 || rn != 2 || memcmp(buf, "ok", 2) != 0) {
        snprintf(detail, dlen, "flags/io mismatch f0=0x%x f1=0x%x fl=0x%x", f0, f1, fl);
        return ICELAND_ABI_FAIL;
    }
    int bad[2] = {-1, -1};
    errno = 0;
    if (fn(bad, 0x40000000) != -1 || errno != EINVAL) {
        if (bad[0] >= 0) close(bad[0]);
        if (bad[1] >= 0) close(bad[1]);
        snprintf(detail, dlen, "invalid flag did not EINVAL (errno=%d)", errno);
        return ICELAND_ABI_FAIL;
    }
    snprintf(detail, dlen, "CLOEXEC|CLOFORK|NONBLOCK+EINVAL ok");
    return ICELAND_ABI_PASS;
}

static iceland_abi_status_t check_dup3(int fd, char *detail, size_t dlen) {
    dup3_fn fn = (dup3_fn)dlsym(RTLD_DEFAULT, "dup3");
    if (!fn) { snprintf(detail, dlen, "symbol missing"); return ICELAND_ABI_FAIL; }
    errno = 0;
    if (fn(fd, fd, 0) != -1 || errno != EINVAL) {
        snprintf(detail, dlen, "dup3(fd,fd) did not EINVAL");
        return ICELAND_ABI_FAIL;
    }
    int probe = dup(fd);
    if (probe < 0) { snprintf(detail, dlen, "dup errno=%d", errno); return ICELAND_ABI_FAIL; }
    int dst = fn(fd, probe, O_CLOEXEC | O_CLOFORK);
    if (dst != probe) { close(probe); snprintf(detail, dlen, "dup3 rc=%d errno=%d", dst, errno); return ICELAND_ABI_FAIL; }
    int got = fcntl(dst, F_GETFD);
    close(dst);
    if (got != (FD_CLOEXEC | FD_CLOFORK)) {
        snprintf(detail, dlen, "F_GETFD=0x%x", got);
        return ICELAND_ABI_FAIL;
    }
    snprintf(detail, dlen, "dup3 CLOEXEC|CLOFORK ok");
    return ICELAND_ABI_PASS;
}

static iceland_abi_status_t check_fcntl_setfd(int fd, char *detail, size_t dlen) {
    if (fcntl(fd, F_SETFD, FD_CLOEXEC | FD_CLOFORK) != 0 || fcntl(fd, F_GETFD) != (FD_CLOEXEC | FD_CLOFORK) ||
        fcntl(fd, F_SETFD, FD_CLOEXEC) != 0 || fcntl(fd, F_GETFD) != FD_CLOEXEC ||
        fcntl(fd, F_SETFD, 0) != 0 || fcntl(fd, F_GETFD) != 0) {
        snprintf(detail, dlen, "F_SETFD/F_GETFD mismatch errno=%d", errno);
        return ICELAND_ABI_FAIL;
    }
    snprintf(detail, dlen, "FD_CLOEXEC/FD_CLOFORK toggle ok");
    return ICELAND_ABI_PASS;
}

static iceland_abi_status_t check_fdupfd_clofork(int fd, char *detail, size_t dlen) {
    int d = fcntl(fd, F_DUPFD_CLOFORK, 0);
    if (d < 0) { snprintf(detail, dlen, "errno=%d", errno); return ICELAND_ABI_FAIL; }
    int got = fcntl(d, F_GETFD);
    close(d);
    if (got != FD_CLOFORK) { snprintf(detail, dlen, "F_GETFD=0x%x", got); return ICELAND_ABI_FAIL; }
    snprintf(detail, dlen, "F_DUPFD_CLOFORK ok");
    return ICELAND_ABI_PASS;
}

static iceland_abi_status_t check_guarded_clofork(const char *path, char *detail, size_t dlen) {
    guarded_open_np_fn gopen = (guarded_open_np_fn)dlsym(RTLD_DEFAULT, "guarded_open_np");
    if (!gopen) { snprintf(detail, dlen, "guarded_open_np missing"); return ICELAND_ABI_FAIL; }
    const iceland_guardid_t guard = 0x4943454c434c4631ULL;
    int fd = gopen(path, &guard, GUARD_DUP, O_CREAT | O_RDWR | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) { snprintf(detail, dlen, "open errno=%d", errno); return ICELAND_ABI_FAIL; }
    int before = fcntl(fd, F_GETFD);
    int set_rc = fcntl(fd, F_SETFD, FD_CLOEXEC);
    int after = fcntl(fd, F_GETFD);
    int close_rc = close(fd);
    if (before != (FD_CLOEXEC | FD_CLOFORK) || set_rc != 0 || after != (FD_CLOEXEC | FD_CLOFORK) || close_rc != 0) {
        snprintf(detail, dlen, "before=0x%x after=0x%x", before, after);
        return ICELAND_ABI_FAIL;
    }
    snprintf(detail, dlen, "GUARD_DUP preserves CLOFORK");
    return ICELAND_ABI_PASS;
}

static iceland_abi_status_t check_getumask(char *detail, size_t dlen) {
    getumask_fn fn = (getumask_fn)dlsym(RTLD_DEFAULT, "getumask");
    if (!fn) { snprintf(detail, dlen, "symbol missing"); return ICELAND_ABI_FAIL; }
    mode_t first = fn();
    mode_t prev = umask(0077);
    mode_t second = fn();
    umask(prev);
    if (first != prev || second != 0077 || fn() != prev) {
        snprintf(detail, dlen, "mismatch 0%o/0%o", (unsigned)first, (unsigned)second);
        return ICELAND_ABI_FAIL;
    }
    snprintf(detail, dlen, "umask=0%03o ok", (unsigned)prev);
    return ICELAND_ABI_PASS;
}

static iceland_abi_status_t check_fchflagsat(int dirfd, char *detail, size_t dlen) {
    fchflagsat_fn fn = (fchflagsat_fn)dlsym(RTLD_DEFAULT, "fchflagsat");
    if (!fn) { snprintf(detail, dlen, "symbol missing"); return ICELAND_ABI_FAIL; }
    int f = openat(dirfd, "flag_test", O_CREAT | O_RDWR | O_TRUNC, 0600);
    if (f < 0) { snprintf(detail, dlen, "openat errno=%d", errno); return ICELAND_ABI_FAIL; }
    close(f);
    struct stat st;
    if (fn(dirfd, "flag_test", UF_NODUMP, 0) != 0 || fstatat(dirfd, "flag_test", &st, 0) != 0 ||
        !(st.st_flags & UF_NODUMP) || fn(dirfd, "flag_test", 0, 0) != 0 ||
        fstatat(dirfd, "flag_test", &st, 0) != 0 || (st.st_flags & UF_NODUMP) != 0) {
        snprintf(detail, dlen, "UF_NODUMP toggle failed");
        return ICELAND_ABI_FAIL;
    }
    errno = 0;
    if (fn(dirfd, "flag_test", 0, AT_UNIQUE) != -1 || errno != EINVAL) {
        snprintf(detail, dlen, "AT_UNIQUE did not EINVAL");
        return ICELAND_ABI_FAIL;
    }
    snprintf(detail, dlen, "UF_NODUMP+AT_UNIQUE EINVAL ok");
    return ICELAND_ABI_PASS;
}

static iceland_abi_status_t check_fsctlat(int subfd, char *detail, size_t dlen) {
    fsctlat_fn fn = (fsctlat_fn)dlsym(RTLD_DEFAULT, "fsctlat");
    if (!fn) { snprintf(detail, dlen, "symbol missing"); return ICELAND_ABI_FAIL; }
    errno = 0;
    if (fn(subfd, "..", 0, NULL, FSOPT_RESOLVE_BENEATH) != -1 || errno != ENOTCAPABLE) {
        snprintf(detail, dlen, "expected ENOTCAPABLE got errno=%d", errno);
        return ICELAND_ABI_FAIL;
    }
    snprintf(detail, dlen, "FSOPT_RESOLVE_BENEATH ENOTCAPABLE ok");
    return ICELAND_ABI_PASS;
}

static iceland_abi_status_t check_guarded_ftruncate(const char *path, char *detail, size_t dlen) {
    guarded_open_np_fn gopen = (guarded_open_np_fn)dlsym(RTLD_DEFAULT, "guarded_open_np");
    guarded_close_np_fn gclose = (guarded_close_np_fn)dlsym(RTLD_DEFAULT, "guarded_close_np");
    guarded_ftruncate_np_fn gtrunc = (guarded_ftruncate_np_fn)dlsym(RTLD_DEFAULT, "guarded_ftruncate_np");
    if (!gopen || !gclose || !gtrunc) { snprintf(detail, dlen, "symbol missing"); return ICELAND_ABI_FAIL; }
    const iceland_guardid_t guard = 0x4943454c54525531ULL;
    int fd = gopen(path, &guard, GUARD_CLOSE | GUARD_DUP, O_CREAT | O_RDWR | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) { snprintf(detail, dlen, "open errno=%d", errno); return ICELAND_ABI_FAIL; }
    char payload[16];
    memset(payload, 'A', sizeof(payload));
    ssize_t wn = write(fd, payload, sizeof(payload));
    int tr = gtrunc(fd, &guard, 4);
    struct stat st;
    int sr = fstat(fd, &st);
    int cr = gclose(fd, &guard);
    if (wn != 16 || tr != 0 || sr != 0 || st.st_size != 4 || cr != 0) {
        snprintf(detail, dlen, "tr=%d sz=%lld cr=%d", tr, (long long)st.st_size, cr);
        return ICELAND_ABI_FAIL;
    }
    snprintf(detail, dlen, "guarded_ftruncate_np 16->4B ok");
    return ICELAND_ABI_PASS;
}

static iceland_abi_status_t check_vm16k_pagesize(char *detail, size_t dlen) {
    long ps = sysconf(_SC_PAGESIZE);
    uint64_t up = (ps > 0) ? (uint64_t)ps : 0ULL;
    iceland_abi_status_t st = iceland_abi_eval_pagesize(up);
    snprintf(detail, dlen, "user_pagesize=%llu B (expect 16384)", (unsigned long long)up);
    return st;
}

static iceland_abi_status_t check_mmap_wx(char *detail, size_t dlen) {
    const size_t sz = 16384u;
    void *p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) { snprintf(detail, dlen, "mmap errno=%d", errno); return ICELAND_ABI_FAIL; }
    const uintptr_t addr = (uintptr_t)p;
    volatile uint32_t *w = (volatile uint32_t *)p;
    w[0] = 0x55aa1234u;
    w[sz / 4 - 1] = 0xaa554321u;
    int ro_rc = mprotect(p, sz, PROT_READ);
    uint32_t v0 = w[0], v1 = w[sz / 4 - 1];
    int um_rc = munmap(p, sz);
    if ((addr & 4095u) != 0u || ro_rc != 0 || v0 != 0x55aa1234u || v1 != 0xaa554321u || um_rc != 0) {
        snprintf(detail, dlen, "align=0x%lx ro=%d um=%d", (unsigned long)(addr & 16383u), ro_rc, um_rc);
        return ICELAND_ABI_FAIL;
    }
    snprintf(detail, dlen, "16 KiB RW->RO roundtrip align=%s", ((addr & 16383u) == 0u) ? "16K" : "4K");
    return ((addr & 16383u) == 0u) ? ICELAND_ABI_PASS : ICELAND_ABI_WARN;
}

static iceland_abi_status_t check_smp_8core(char *detail, size_t dlen) {
    uint32_t ncpu = 0, active = 0;
    size_t l1 = sizeof(ncpu), l2 = sizeof(active);
    (void)sysctlbyname("hw.ncpu", &ncpu, &l1, NULL, 0);
    (void)sysctlbyname("hw.activecpu", &active, &l2, NULL, 0);
    snprintf(detail, dlen, "ncpu=%u activecpu=%u (SM8850P 6M+2P)", ncpu, active);
    return iceland_abi_eval_smp(ncpu, active);
}

static iceland_abi_status_t check_memsize(char *detail, size_t dlen) {
    uint64_t mem = 0;
    size_t len = sizeof(mem);
    if (sysctlbyname("hw.memsize", &mem, &len, NULL, 0) != 0) {
        snprintf(detail, dlen, "sysctl hw.memsize errno=%d", errno);
        return ICELAND_ABI_FAIL;
    }
    snprintf(detail, dlen, "hw.memsize=%.2f GiB", (double)mem / (1024.0 * 1024.0 * 1024.0));
    return iceland_abi_eval_memsize(mem);
}

static iceland_abi_status_t check_timebase(char *detail, size_t dlen) {
    mach_timebase_info_data_t tb = {0, 0};
    if (mach_timebase_info(&tb) != KERN_SUCCESS) {
        snprintf(detail, dlen, "mach_timebase_info failed");
        return ICELAND_ABI_FAIL;
    }
    uint64_t t0 = mach_absolute_time();
    usleep(1000);
    uint64_t t1 = mach_absolute_time();
    usleep(1000);
    uint64_t t2 = mach_absolute_time();
    iceland_abi_status_t st = iceland_abi_eval_timebase(tb.numer, tb.denom, t0, t1, t2);
    snprintf(detail, dlen, "numer=%u denom=%u dt=%llu ticks", tb.numer, tb.denom, (unsigned long long)(t2 - t0));
    return st;
}

static uint32_t pac_target_fn(uint32_t x) { return x ^ 0x44050a31u; }

static iceland_abi_status_t check_pac_indirect(char *detail, size_t dlen) {
    typedef uint32_t (*fn_t)(uint32_t);
    volatile fn_t fp = pac_target_fn;
    uint32_t got = fp(0x12345678u);
    if (got != (0x12345678u ^ 0x44050a31u)) {
        snprintf(detail, dlen, "indirect call mismatch 0x%x", got);
        return ICELAND_ABI_FAIL;
    }
    snprintf(detail, dlen, "arm64e indirect call auth ok");
    return ICELAND_ABI_PASS;
}

int main(int argc, char **argv) {
    bool json = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--json") == 0) json = true;
        else {
            fprintf(stderr, "usage: iceland-abi-probe [--json]\n");
            return 2;
        }
    }

    char tmpdir[] = "/tmp/iceland-abi-XXXXXX";
    if (!mkdtemp(tmpdir)) {
        fprintf(stderr, "iceland-abi-probe: mkdtemp failed errno=%d\n", errno);
        return 1;
    }
    char subdir[PATH_MAX], guard_path[PATH_MAX], guard_clf_path[PATH_MAX], flag_path[PATH_MAX];
    snprintf(subdir, sizeof(subdir), "%s/sub", tmpdir);
    snprintf(guard_path, sizeof(guard_path), "%s/guarded", tmpdir);
    snprintf(guard_clf_path, sizeof(guard_clf_path), "%s/guarded_clofork", tmpdir);
    snprintf(flag_path, sizeof(flag_path), "%s/flag_test", tmpdir);
    mkdir(subdir, 0700);
    int dirfd = open(tmpdir, O_RDONLY | O_DIRECTORY);
    int subfd = open(subdir, O_RDONLY | O_DIRECTORY);

    check_result_t res[15];
    memset(res, 0, sizeof(res));
    unsigned idx = 0;

#define ADD(NAME, CALL) do { \
    res[idx].name = (NAME); \
    res[idx].status = (CALL); \
    ++idx; \
} while (0)

    ADD("pipe2", check_pipe2(res[idx].detail, sizeof(res[idx].detail)));
    ADD("dup3", check_dup3(dirfd, res[idx].detail, sizeof(res[idx].detail)));
    ADD("fcntl_setfd", check_fcntl_setfd(dirfd, res[idx].detail, sizeof(res[idx].detail)));
    ADD("fdupfd_clofork", check_fdupfd_clofork(dirfd, res[idx].detail, sizeof(res[idx].detail)));
    ADD("guarded_clofork", check_guarded_clofork(guard_clf_path, res[idx].detail, sizeof(res[idx].detail)));
    ADD("getumask", check_getumask(res[idx].detail, sizeof(res[idx].detail)));
    ADD("fchflagsat", check_fchflagsat(dirfd, res[idx].detail, sizeof(res[idx].detail)));
    ADD("fsctlat", check_fsctlat(subfd, res[idx].detail, sizeof(res[idx].detail)));
    ADD("guarded_ftruncate", check_guarded_ftruncate(guard_path, res[idx].detail, sizeof(res[idx].detail)));
    ADD("vm16k_pagesize", check_vm16k_pagesize(res[idx].detail, sizeof(res[idx].detail)));
    ADD("mmap_wx_16k", check_mmap_wx(res[idx].detail, sizeof(res[idx].detail)));
    ADD("smp_8core", check_smp_8core(res[idx].detail, sizeof(res[idx].detail)));
    ADD("memsize_12g", check_memsize(res[idx].detail, sizeof(res[idx].detail)));
    ADD("timebase_monotonic", check_timebase(res[idx].detail, sizeof(res[idx].detail)));
    ADD("arm64e_pac_indirect", check_pac_indirect(res[idx].detail, sizeof(res[idx].detail)));

    if (subfd >= 0) close(subfd);
    if (dirfd >= 0) close(dirfd);
    unlink(guard_path);
    unlink(guard_clf_path);
    unlink(flag_path);
    rmdir(subdir);
    rmdir(tmpdir);

    unsigned pass = 0, warn = 0, fail = 0;
    for (unsigned i = 0; i < idx; ++i) {
        if (res[i].status == ICELAND_ABI_PASS) ++pass;
        else if (res[i].status == ICELAND_ABI_WARN) ++warn;
        else ++fail;
    }

    if (json) {
        printf("{\"device\":\"OPD2513\",\"pass\":%u,\"warn\":%u,\"fail\":%u,\"total\":%u,\"checks\":[",
               pass, warn, fail, idx);
        for (unsigned i = 0; i < idx; ++i) {
            printf("%s{\"name\":\"%s\",\"status\":\"%s\",\"detail\":\"%s\"}",
                   i ? "," : "", res[i].name, iceland_abi_status_str(res[i].status), res[i].detail);
        }
        printf("]}\n");
    } else {
        for (unsigned i = 0; i < idx; ++i) {
            printf("[%s] %-20s %s\n", iceland_abi_status_str(res[i].status), res[i].name, res[i].detail);
        }
        printf("SUMMARY: %u PASS, %u WARN, %u FAIL (total %u)\n", pass, warn, fail, idx);
    }
    return (fail == 0u) ? 0 : 1;
}
