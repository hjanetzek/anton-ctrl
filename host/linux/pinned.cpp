/*
 * pinned.cpp - see pinned.h.
 */
#include "pinned.h"
#include "control.h"

#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

bool hostWriteBootSlot(const std::string &eeprom, int slot)
{
    std::vector<unsigned char> data(4096, 0xFF);
    if (FILE *f = fopen(eeprom.c_str(), "rb")) {
        size_t n = fread(data.data(), 1, data.size(), f);
        (void)n;
        fclose(f);
    }
    if (data[0x200] != 1) {
        data[0x200] = 1; /* initialised (RuntimeInfo::setIfNotSet) */
        data[0x202] = 0; /* the logger off */
    }
    data[0x201] = (unsigned char)(slot - 1); /* the last active preset */
    FILE *f = fopen(eeprom.c_str(), "wb");
    if (!f) {
        return false;
    }
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    return fclose(f) == 0 && ok;
}

namespace
{
    struct Pinned {
        int slot;
        unsigned port;
        pid_t pid;
    };
    std::vector<Pinned> pinned;
} // namespace

bool pinnedAdd(const char *spec)
{
    int slot = 0;
    unsigned port = 0;
    int got = sscanf(spec, "%d:%u", &slot, &port);
    if (got < 1 || slot < 1 || slot > 72 || port > 65535) {
        return false;
    }
    pinned.push_back({ slot, port, -1 });
    return true;
}

bool pinnedAny(void)
{
    return !pinned.empty();
}

void pinnedStart(const std::string &card, const std::string &model, unsigned controlPort)
{
    char self[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0) {
        fprintf(stderr, "host: --pin: cannot find this program\n");
        return;
    }
    self[n] = '\0';
    for (Pinned &p : pinned) {
        const std::string slot = std::to_string(p.slot);
        const std::string eeprom = card + ".pin" + slot + ".eeprom";
        const std::string log = card + ".pin" + slot + ".log";
        if (!hostWriteBootSlot(eeprom, p.slot)) {
            fprintf(stderr, "host: --pin %d: cannot write %s\n", p.slot, eeprom.c_str());
            continue;
        }
        std::vector<std::string> args = { self, "--headless", "--no-alsa", "--card", card,
                                          "--eeprom", eeprom, "--port", std::to_string(p.port),
                                          "--pipe-peer", std::to_string(controlPort) };
        if (!model.empty()) {
            args.push_back("--model");
            args.push_back(model);
        }
        std::vector<char *> argv;
        for (std::string &a : args) {
            argv.push_back(&a[0]);
        }
        argv.push_back(nullptr);
        const pid_t parent = getpid();
        pid_t pid = fork();
        if (pid == 0) {
            /* ends with this instance, however it ends */
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            if (getppid() != parent) {
                _exit(1);
            }
            int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (fd >= 0) {
                dup2(fd, 1);
                dup2(fd, 2);
            }
            int null = open("/dev/null", O_RDONLY);
            if (null >= 0) {
                dup2(null, 0);
            }
            execv(self, argv.data());
            _exit(127);
        }
        if (pid < 0) {
            perror("host: --pin: fork");
            continue;
        }
        p.pid = pid;
        if (p.port != 0) {
            /* both ways: this instance's pipes reach the pinned preset */
            controlAddPipePeer(p.port);
        }
        fprintf(stderr, "host: slot %d pinned (pid %d, port %u, log %s)\n", p.slot, (int)pid,
                p.port, log.c_str());
    }
}

void pinnedStop(void)
{
    for (Pinned &p : pinned) {
        if (p.pid > 0) {
            kill(p.pid, SIGTERM);
        }
    }
    for (Pinned &p : pinned) {
        if (p.pid > 0) {
            int status;
            waitpid(p.pid, &status, 0);
            p.pid = -1;
        }
    }
}
