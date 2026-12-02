/*
 * load.cpp - see load.h. Runs tools/load_preset.py (and the other tools,
 * runTool: tools/state_tool.py) beside the binary's build directory
 * (../tools, or $ELECTRA_TOOLS) with python3 and hands back its complaint;
 * the child's end and its stderr go to the log (the library's ring).
 */
#include "load.h"
#include "hostapi.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <limits.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <vector>

extern char **environ;

static std::string toolsDirectory;

void runToolSetDirectory(const std::string &directory)
{
    toolsDirectory = directory;
}

static std::string toolPath(const char *script)
{
    if (!toolsDirectory.empty()) {
        return toolsDirectory + "/" + script;
    }
    if (const char *tools = getenv("ELECTRA_TOOLS")) {
        return std::string(tools) + "/" + script;
    }
    char self[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0) {
        return std::string("tools/") + script;
    }
    self[n] = '\0';
    std::string dir(self);
    dir = dir.substr(0, dir.rfind('/'));          /* build/ */
    return dir.substr(0, dir.rfind('/')) + "/tools/" + script;
}

/* The children (python3 with a tool) are spawned, never forked: the library
 * runs inside a process with real-time JACK threads, Qt and PySide, where
 * a fork copies locks held by other threads. posix_spawn (glibc: clone with
 * CLONE_VM | CLONE_VFORK, then exec) runs nothing of ours in the child.
 *
 * No descriptor of the parent but the child's stdin, stdout and stderr
 * reaches it: POSIX_SPAWN_CLOEXEC_DEFAULT where the C library has it; else
 * glibc's posix_spawn_file_actions_addclosefrom_np (2.34 on) closes every
 * one from 3 in the child before the exec; else (musl) our own are
 * close-on-exec (the pipes here, the files the library writes) and the
 * child closes the rest before the tool runs (the prelude below). */
#if !defined(POSIX_SPAWN_CLOEXEC_DEFAULT) && defined(__GLIBC__) \
    && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34))
#define HOST_SPAWN_CLOSEFROM 1
#endif

static double secondsSince(const timespec &start)
{
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)(now.tv_sec - start.tv_sec) + (now.tv_nsec - start.tv_nsec) / 1e9;
}

std::string runTool(const char *script, const std::vector<std::string> &arguments,
                    std::string *output)
{
    std::string tool = toolPath(script);
    if (access(tool.c_str(), R_OK) != 0) {
        hostLogf("host: no %s (set ELECTRA_TOOLS to the repository's tools/)", tool.c_str());
        return "no " + tool + " (set ELECTRA_TOOLS to the repository's tools/)";
    }
    std::vector<std::string> args = { "python3", "-I" };
#if !defined(POSIX_SPAWN_CLOEXEC_DEFAULT) && !defined(HOST_SPAWN_CLOSEFROM)
    /* what the parent did not mark close-on-exec closed before the tool */
    args.push_back("-c");
    args.push_back("import os, runpy, sys\n"
                   "os.closerange(3, os.sysconf('SC_OPEN_MAX'))\n"
                   "sys.argv = sys.argv[1:]\n"
                   "runpy.run_path(sys.argv[0], run_name='__main__')\n");
#endif
    args.push_back(tool);
    args.insert(args.end(), arguments.begin(), arguments.end());
    std::vector<char *> argv;
    for (std::string &a : args) {
        argv.push_back(&a[0]);
    }
    argv.push_back(nullptr);

    int errors[2], out[2];
    if (pipe2(errors, O_CLOEXEC) != 0) {
        return "pipe failed";
    }
    if (pipe2(out, O_CLOEXEC) != 0) {
        close(errors[0]);
        close(errors[1]);
        return "pipe failed";
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, errors[1], 2);
    if (output) {
        posix_spawn_file_actions_adddup2(&actions, out[1], 1);
    } else {
        posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
    }
#ifdef HOST_SPAWN_CLOSEFROM
    posix_spawn_file_actions_addclosefrom_np(&actions, 3);
#endif
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    short flags = 0;
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
#ifdef POSIX_SPAWN_SETSIGMASK
    /* the child starts with no signal blocked (the caller's threads may
     * block some) */
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&attributes, &none);
    flags |= POSIX_SPAWN_SETSIGMASK;
#endif
    posix_spawnattr_setflags(&attributes, flags);
    timespec started;
    clock_gettime(CLOCK_MONOTONIC, &started);
    pid_t pid;
    int spawned = posix_spawnp(&pid, "python3", &actions, &attributes, argv.data(), environ);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    close(errors[1]);
    close(out[1]);
    if (spawned != 0) {
        close(errors[0]);
        close(out[0]);
        hostLogf("host: %s: cannot run python3: %s", script, strerror(spawned));
        return std::string("cannot run python3: ") + strerror(spawned);
    }
    /* both pipes at once: a full one would stop the tool */
    std::string message, text;
    pollfd fds[2] = { { errors[0], POLLIN, 0 }, { out[0], POLLIN, 0 } };
    int open = 2;
    while (open > 0) {
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        for (int i = 0; i < 2; i++) {
            if (fds[i].fd >= 0 && (fds[i].revents & (POLLIN | POLLHUP | POLLERR))) {
                char buffer[4096];
                ssize_t got = read(fds[i].fd, buffer, sizeof buffer);
                if (got > 0) {
                    (i == 0 ? message : text).append(buffer, (size_t)got);
                } else {
                    close(fds[i].fd);
                    fds[i].fd = -1;
                    open--;
                }
            }
        }
    }
    for (int i = 0; i < 2; i++) {
        if (fds[i].fd >= 0) {
            close(fds[i].fd);
        }
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (output) {
        *output = text;
    }
    /* the child's end and what it said on stderr, into the log */
    char how[64];
    if (WIFEXITED(status)) {
        snprintf(how, sizeof how, "exited with %d", WEXITSTATUS(status));
    } else if (WIFSIGNALED(status)) {
        snprintf(how, sizeof how, "killed by signal %d", WTERMSIG(status));
    } else {
        snprintf(how, sizeof how, "ended (status 0x%x)", (unsigned)status);
    }
    hostLogf("host: %s (pid %d) %s after %.2f s%s", script, (int)pid, how, secondsSince(started),
             message.empty() ? "" : ", its stderr:");
    size_t lineStart = 0;
    int lines = 0;
    while (lineStart < message.size() && lines < 40) {
        size_t lineEnd = message.find('\n', lineStart);
        if (lineEnd == std::string::npos) {
            lineEnd = message.size();
        }
        if (lineEnd > lineStart) {
            hostLogf("host: %s: %s", script, message.substr(lineStart, lineEnd - lineStart).c_str());
            lines++;
        }
        lineStart = lineEnd + 1;
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        return "";
    }
    while (!message.empty() && (message.back() == '\n' || message.back() == '\r')) {
        message.pop_back();
    }
    return message.empty() ? std::string(script) + " " + how : message;
}

std::string loadPreset(const std::string &file, int slot, const std::string &lua,
                       const std::string &card, const std::string &eeprom)
{
    std::vector<std::string> args = { file, "--card", card, "--slot", std::to_string(slot) };
    if (!lua.empty()) {
        args.push_back("--lua");
        args.push_back(lua);
    }
    if (!eeprom.empty()) {
        args.push_back("--eeprom");
        args.push_back(eeprom);
    }
    return runTool("load_preset.py", args, nullptr);
}
