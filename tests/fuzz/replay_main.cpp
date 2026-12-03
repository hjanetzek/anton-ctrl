/*
 * replay_main.cpp - build/fuzz_replay (FUZZ_REPLAY): the fuzz harnesses
 * linked into one program for the normal builds, running inputs once each
 * without libFuzzer (tests/fuzz_replay.sh: every regression input under the
 * sanitizers of the build).
 *
 *   build/fuzz_replay TARGET FILE|DIR ...
 *   build/fuzz_replay --list
 */
#include "fuzz.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <algorithm>
#include <map>
#include <vector>

static std::map<std::string, FuzzEntry> &targets(void)
{
    static std::map<std::string, FuzzEntry> table;
    return table;
}

FuzzRegistration::FuzzRegistration(const char *name, FuzzEntry entry)
{
    targets()[name] = entry;
}

static bool readAll(const std::string &path, std::vector<uint8_t> *data)
{
    FILE *in = fopen(path.c_str(), "rb");
    if (!in) {
        return false;
    }
    data->clear();
    uint8_t buffer[65536];
    size_t got;
    while ((got = fread(buffer, 1, sizeof buffer, in)) > 0) {
        data->insert(data->end(), buffer, buffer + got);
    }
    fclose(in);
    return true;
}

static void collect(const std::string &path, std::vector<std::string> *files)
{
    struct stat info;
    if (stat(path.c_str(), &info) != 0) {
        fprintf(stderr, "fuzz_replay: %s: not there\n", path.c_str());
        return;
    }
    if (!S_ISDIR(info.st_mode)) {
        files->push_back(path);
        return;
    }
    DIR *dir = opendir(path.c_str());
    std::vector<std::string> names;
    while (dirent *entry = dir ? readdir(dir) : nullptr) {
        if (entry->d_name[0] != '.') {
            names.push_back(entry->d_name);
        }
    }
    if (dir) {
        closedir(dir);
    }
    std::sort(names.begin(), names.end());
    for (const std::string &name : names) {
        collect(path + "/" + name, files);
    }
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "--list") == 0) {
        for (const auto &entry : targets()) {
            printf("%s\n", entry.first.c_str());
        }
        return 0;
    }
    if (argc < 3) {
        fprintf(stderr, "usage: fuzz_replay TARGET FILE|DIR ...\n       fuzz_replay --list\n");
        return 2;
    }
    auto found = targets().find(argv[1]);
    if (found == targets().end()) {
        fprintf(stderr, "fuzz_replay: no target %s (--list)\n", argv[1]);
        return 2;
    }
    std::vector<std::string> files;
    for (int i = 2; i < argc; i++) {
        collect(argv[i], &files);
    }
    int ran = 0;
    for (const std::string &file : files) {
        std::vector<uint8_t> data;
        if (!readAll(file, &data)) {
            fprintf(stderr, "fuzz_replay: %s: cannot read\n", file.c_str());
            return 1;
        }
        fprintf(stderr, "fuzz_replay: %s %s (%zu bytes)\n", argv[1], file.c_str(), data.size());
        found->second(data.data(), data.size());
        ran++;
    }
    printf("fuzz_replay: %s: %d inputs\n", argv[1], ran);
    return 0;
}
