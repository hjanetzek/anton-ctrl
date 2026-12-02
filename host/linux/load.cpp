/*
 * load.cpp - see load.h. Runs tools/load_preset.py (and the other tools,
 * runTool: tools/state_tool.py) beside the binary's build directory
 * (../tools, or $ELECTRA_TOOLS) with python3 and hands back its complaint.
 */
#include "load.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <limits.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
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

std::string runTool(const char *script, const std::vector<std::string> &arguments,
                    std::string *output)
{
    std::string tool = toolPath(script);
    if (access(tool.c_str(), R_OK) != 0) {
        return "no " + tool + " (set ELECTRA_TOOLS to the repository's tools/)";
    }
    std::vector<std::string> args = { "python3", "-I", tool };
    args.insert(args.end(), arguments.begin(), arguments.end());
    std::vector<char *> argv;
    for (std::string &a : args) {
        argv.push_back(&a[0]);
    }
    argv.push_back(nullptr);

    int errors[2], out[2];
    if (pipe(errors) != 0) {
        return "pipe failed";
    }
    if (pipe(out) != 0) {
        close(errors[0]);
        close(errors[1]);
        return "pipe failed";
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, errors[1], 2);
    if (output) {
        posix_spawn_file_actions_adddup2(&actions, out[1], 1);
    } else {
        posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
    }
    posix_spawn_file_actions_addclose(&actions, errors[0]);
    posix_spawn_file_actions_addclose(&actions, out[0]);
    pid_t pid;
    int spawned = posix_spawnp(&pid, "python3", &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(errors[1]);
    close(out[1]);
    if (spawned != 0) {
        close(errors[0]);
        close(out[0]);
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
    int status = 0;
    waitpid(pid, &status, 0);
    if (output) {
        *output = text;
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        return "";
    }
    while (!message.empty() && (message.back() == '\n' || message.back() == '\r')) {
        message.pop_back();
    }
    return message.empty() ? std::string(script) + " failed" : message;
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
