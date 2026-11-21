/*
 * load.cpp - see load.h. Runs tools/load_preset.py (beside the binary's
 * build directory: ../tools, or $ELECTRA_TOOLS) with python3 and hands back
 * its complaint.
 */
#include "load.h"

#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern char **environ;

static std::string toolPath(void)
{
    if (const char *tools = getenv("ELECTRA_TOOLS")) {
        return std::string(tools) + "/load_preset.py";
    }
    char self[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0) {
        return "tools/load_preset.py";
    }
    self[n] = '\0';
    std::string dir(self);
    dir = dir.substr(0, dir.rfind('/'));          /* build/ */
    return dir.substr(0, dir.rfind('/')) + "/tools/load_preset.py";
}

std::string loadPreset(const std::string &file, int slot, const std::string &lua,
                       const std::string &card, const std::string &eeprom)
{
    std::string tool = toolPath();
    if (access(tool.c_str(), R_OK) != 0) {
        return "no " + tool + " (set ELECTRA_TOOLS to the repository's tools/)";
    }
    std::vector<std::string> args = { "python3", "-I", tool, file, "--card", card, "--slot",
                                      std::to_string(slot) };
    if (!lua.empty()) {
        args.push_back("--lua");
        args.push_back(lua);
    }
    if (!eeprom.empty()) {
        args.push_back("--eeprom");
        args.push_back(eeprom);
    }
    std::vector<char *> argv;
    for (std::string &a : args) {
        argv.push_back(&a[0]);
    }
    argv.push_back(nullptr);

    int errors[2];
    if (pipe(errors) != 0) {
        return "pipe failed";
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, errors[1], 2);
    posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&actions, errors[0]);
    pid_t pid;
    int spawned = posix_spawnp(&pid, "python3", &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(errors[1]);
    if (spawned != 0) {
        close(errors[0]);
        return std::string("cannot run python3: ") + strerror(spawned);
    }
    std::string message;
    char buffer[512];
    ssize_t got;
    while ((got = read(errors[0], buffer, sizeof buffer)) > 0) {
        message.append(buffer, (size_t)got);
    }
    close(errors[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        return "";
    }
    while (!message.empty() && (message.back() == '\n' || message.back() == '\r')) {
        message.pop_back();
    }
    return message.empty() ? "load_preset.py failed" : message;
}
