// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2513 Emergency macOS USB Rescue Shell (iceland-usb-shell).
// Ported from onepluspad-2pro-macos userland/usb-shell/sm8750-usb-shell.c:
//   - Exits cleanly (status 0) with zero polling unless kern.bootargs sets iceland-usb-shell=1 or sm8750-usb-shell=1.
//   - Uses select() (never poll(), avoiding XNU cdevsw POLLNVAL spin) and O_NONBLOCK on PTY master only
//     (preventing TTYHOG AB-BA deadlock while keeping USB char-device writes blocking and lossless).
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <util.h>

#include "UsbShellGate.h"

static bool bootArgEnabled(void) {
    char args[2048];
    size_t sz = sizeof(args) - 1;
    if (sysctlbyname("kern.bootargs", args, &sz, NULL, 0) != 0) return false;
    args[sz] = '\0';
    return iceland_usb_shell_enabled_in_bootargs(args);
}

static const char *pickDefaultDevice(void) {
    if (access("/dev/iceland_usb", R_OK | W_OK) == 0) return "/dev/iceland_usb";
    return "/dev/sm8750usb";
}

int main(int argc, char **argv) {
    const bool explicitDev = (argc > 1);
    const char *device = explicitDev ? argv[1] : pickDefaultDevice();
    const char *shell  = (argc > 2) ? argv[2] : "/bin/zsh";

    if (!explicitDev && !bootArgEnabled()) {
        fprintf(stderr, "iceland-usb-shell: disabled (pass iceland-usb-shell=1 in boot-args to enable)\n");
        return 0;
    }

    signal(SIGPIPE, SIG_IGN);
    for (;;) {
        if (!explicitDev) device = pickDefaultDevice();
        const int fd = open(device, O_RDWR | O_NOCTTY);
        if (fd < 0) {
            sleep(2);
            continue;
        }
        fprintf(stderr, "iceland-usb-shell: %s open\n", device);
        for (;;) {
            struct winsize ws = { .ws_row = 50, .ws_col = 160 };
            int master = -1;
            const pid_t pid = forkpty(&master, NULL, NULL, &ws);
            if (pid < 0) { sleep(1); break; }
            if (pid == 0) {
                setenv("TERM", "xterm-256color", 1);
                setenv("HOME", "/var/root", 0);
                if (chdir("/var/root") != 0) (void)chdir("/");
                execl(shell, shell, "-l", (char *)NULL);
                execl("/bin/sh", "sh", "-l", (char *)NULL);
                _exit(127);
            }

            int deviceGone = 0, shellGone = 0;
            const int mflags = fcntl(master, F_GETFL, 0);
            if (mflags < 0 || fcntl(master, F_SETFL, mflags | O_NONBLOCK) < 0) deviceGone = 1;

            static const char banner[] = "\r\nICELAND_USB_SHELL_READY\r\nOPD2513 macOS rescue shell (exit respawns)\r\n";
            char toMaster[4096], toDev[4096];
            size_t toMasterOff = 0, toMasterLen = 0;
            size_t toDevOff = 0, toDevLen = sizeof(banner) - 1;
            memcpy(toDev, banner, toDevLen);
            if (fd >= FD_SETSIZE || master >= FD_SETSIZE) deviceGone = 1;

            while (!deviceGone && (!shellGone || toDevOff < toDevLen)) {
                fd_set r, w;
                FD_ZERO(&r);
                FD_ZERO(&w);
                if (!shellGone && toMasterOff == toMasterLen) FD_SET(fd, &r);
                if (!shellGone && toDevOff == toDevLen) FD_SET(master, &r);
                if (!shellGone && toMasterOff < toMasterLen) FD_SET(master, &w);
                if (toDevOff < toDevLen) FD_SET(fd, &w);
                const int n = select((fd > master ? fd : master) + 1, &r, &w, NULL, NULL);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    deviceGone = 1;
                    break;
                }
                if (FD_ISSET(fd, &w)) {
                    const ssize_t k = write(fd, toDev + toDevOff, toDevLen - toDevOff);
                    if (k > 0) {
                        toDevOff += (size_t)k;
                        if (toDevOff == toDevLen) toDevOff = toDevLen = 0;
                    } else if (k == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
                        deviceGone = 1;
                        break;
                    }
                }
                if (!shellGone && FD_ISSET(master, &r)) {
                    const ssize_t k = read(master, toDev, sizeof(toDev));
                    if (k > 0) { toDevOff = 0; toDevLen = (size_t)k; }
                    else if (k == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) shellGone = 1;
                }
                if (!shellGone && FD_ISSET(master, &w)) {
                    const ssize_t k = write(master, toMaster + toMasterOff, toMasterLen - toMasterOff);
                    if (k > 0) {
                        toMasterOff += (size_t)k;
                        if (toMasterOff == toMasterLen) toMasterOff = toMasterLen = 0;
                    } else if (k == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) shellGone = 1;
                }
                if (!shellGone && FD_ISSET(fd, &r)) {
                    const ssize_t k = read(fd, toMaster, sizeof(toMaster));
                    if (k > 0) { toMasterOff = 0; toMasterLen = (size_t)k; }
                    else if (k == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
                        deviceGone = 1;
                        break;
                    }
                }
            }
            close(master);
            if (deviceGone) kill(pid, SIGHUP);
            int st = 0;
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
            if (deviceGone) break;
        }
        close(fd);
    }
}
