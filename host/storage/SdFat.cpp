/*
 * SdFat.cpp - the host SdFat subset (see SdFat.h): POSIX files and
 * directories under the card directory.
 *
 * Copies of an FsFile share the open descriptor and have positions of
 * their own, as SdFat's copies do. A directory lists its entries sorted by
 * name (FAT lists them in creation order, which a host directory does not
 * keep), without "." and "..".
 */
#include "SdFat.h"
#include "StdioStream.h"

#include <algorithm>
#include <dirent.h>
#include <errno.h>
#include <set>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

static std::string cardRoot = "card";

void hostCardSetRoot(const char *directory)
{
    cardRoot = directory ? directory : "card";
    while (cardRoot.size() > 1 && cardRoot.back() == '/') {
        cardRoot.pop_back();
    }
}

const char *hostCardRoot(void)
{
    return cardRoot.c_str();
}

/* the components of a card path, without empty ones and "." */
static std::vector<std::string> components(const char *path)
{
    std::vector<std::string> parts;
    std::string part;
    for (const char *p = path ? path : "";; p++) {
        if (*p == '/' || *p == '\0') {
            if (part == "..") {
                if (!parts.empty()) {
                    parts.pop_back();
                }
            } else if (!part.empty() && part != ".") {
                parts.push_back(part);
            }
            part.clear();
            if (*p == '\0') {
                break;
            }
        } else {
            part += *p;
        }
    }
    return parts;
}

static void logFold(const std::string &asked, const std::string &found)
{
    static std::set<std::string> logged;
    if (logged.insert(asked).second) {
        fprintf(stderr, "host: card: case folded: %s -> %s\n", asked.c_str(), found.c_str());
    }
}

std::string hostCardPath(const char *path)
{
    std::string host = cardRoot;
    for (const std::string &part : components(path)) {
        std::string candidate = host + "/" + part;
        struct stat st;
        if (lstat(candidate.c_str(), &st) != 0) {
            /* FAT is case-insensitive: find the entry under another case */
            if (DIR *dir = opendir(host.c_str())) {
                while (struct dirent *entry = readdir(dir)) {
                    if (strcasecmp(entry->d_name, part.c_str()) == 0) {
                        std::string found = host + "/" + entry->d_name;
                        logFold(candidate, found);
                        candidate = found;
                        break;
                    }
                }
                closedir(dir);
            }
        }
        host = candidate;
    }
    return host;
}

static std::string cardJoin(const std::string &dir, const std::string &name)
{
    if (dir.empty() || dir == "/") {
        return "/" + name;
    }
    return dir + "/" + name;
}

/* --- the open file --- */

struct HostFileState {
    int fd = -1;
    bool directory = false;
    std::vector<std::string> entries; /* a directory's, sorted */

    ~HostFileState()
    {
        if (fd >= 0) {
            ::close(fd);
        }
    }
};

FsBaseFile::FsBaseFile(const FsBaseFile &from)
{
    *this = from;
}

FsBaseFile &FsBaseFile::operator=(const FsBaseFile &from)
{
    if (this != &from) {
        cardPath = from.cardPath;
        state = from.state;
        pos = from.pos;
        flags = from.flags;
        writeError = from.writeError;
        dirIndex = from.dirIndex;
        cacheLength = 0;
    }
    return *this;
}

bool FsBaseFile::close()
{
    bool wasOpen = isOpen();
    state.reset();
    cardPath.clear();
    pos = 0;
    dirIndex = 0;
    cacheLength = 0;
    return wasOpen;
}

bool FsBaseFile::openHost(const std::string &card, oflag_t oflag)
{
    close();
    std::string host = hostCardPath(card.c_str());
    struct stat st;
    bool exists = stat(host.c_str(), &st) == 0;

    auto s = std::make_shared<HostFileState>();
    if (exists && S_ISDIR(st.st_mode)) {
        if ((oflag & O_ACCMODE) != O_RDONLY) {
            return false;
        }
        s->directory = true;
        if (DIR *dir = opendir(host.c_str())) {
            while (struct dirent *entry = readdir(dir)) {
                if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) {
                    s->entries.push_back(entry->d_name);
                }
            }
            closedir(dir);
        }
        std::sort(s->entries.begin(), s->entries.end());
    } else {
        if (exists && (oflag & O_CREAT) && (oflag & O_EXCL)) {
            return false;
        }
        int posixFlags = oflag & (O_ACCMODE | O_CREAT | O_TRUNC | O_EXCL);
        s->fd = ::open(host.c_str(), posixFlags | O_CLOEXEC, 0644);
        if (s->fd < 0) {
            return false;
        }
    }
    state = s;
    cardPath = card.empty() ? "/" : card;
    flags = oflag;
    pos = 0;
    writeError = false;
    if (oflag & O_AT_END) {
        pos = fileSize();
    }
    return true;
}

bool FsBaseFile::open(const char *path, oflag_t oflag)
{
    std::string card;
    for (const std::string &part : components(path)) {
        card += "/" + part;
    }
    return openHost(card, oflag);
}

bool FsBaseFile::open(FsBaseFile *dir, const char *path, oflag_t oflag)
{
    if (!dir || !dir->isDir()) {
        return false;
    }
    if (path && path[0] == '/') {
        return open(path, oflag);
    }
    return open(cardJoin(dir->cardPath, path ? path : "").c_str(), oflag);
}

bool FsBaseFile::openNext(FsBaseFile *dir, oflag_t oflag)
{
    if (!dir || !dir->isDir()) {
        return false;
    }
    while (dir->dirIndex < dir->state->entries.size()) {
        const std::string &name = dir->state->entries[dir->dirIndex++];
        if (openHost(cardJoin(dir->cardPath, name), oflag)) {
            return true;
        }
    }
    close();
    return false;
}

bool FsBaseFile::isDir() const
{
    return state && state->directory;
}

bool FsBaseFile::isReadOnly() const
{
    return (flags & O_ACCMODE) == O_RDONLY;
}

uint64_t FsBaseFile::fileSize() const
{
    if (!state || state->directory) {
        return 0;
    }
    struct stat st;
    return fstat(state->fd, &st) == 0 ? (uint64_t)st.st_size : 0;
}

int FsBaseFile::available()
{
    uint64_t size = fileSize();
    uint64_t n = size > pos ? size - pos : 0;
    return n > 0x7FFFFFFF ? 0x7FFFFFFF : (int)n;
}

bool FsBaseFile::fillCache(void)
{
    if (pos >= cacheStart && pos < cacheStart + cacheLength) {
        return true;
    }
    if (!state || state->directory || (flags & O_ACCMODE) == O_WRONLY) {
        return false;
    }
    ssize_t n = pread(state->fd, cache, sizeof(cache), (off_t)pos);
    if (n <= 0) {
        cacheLength = 0;
        return false;
    }
    cacheStart = pos;
    cacheLength = (size_t)n;
    return true;
}

int FsBaseFile::read()
{
    if (!fillCache()) {
        return -1;
    }
    return cache[pos++ - cacheStart];
}

int FsBaseFile::peek()
{
    if (!fillCache()) {
        return -1;
    }
    return cache[pos - cacheStart];
}

int FsBaseFile::read(void *buf, size_t count)
{
    if (!state || state->directory || (flags & O_ACCMODE) == O_WRONLY) {
        return -1;
    }
    uint8_t *dst = (uint8_t *)buf;
    size_t done = 0;
    while (done < count) {
        if (!fillCache()) {
            break;
        }
        size_t offset = pos - cacheStart;
        size_t n = std::min(count - done, cacheLength - offset);
        memcpy(dst + done, cache + offset, n);
        done += n;
        pos += n;
    }
    return (int)done;
}

size_t FsBaseFile::write(const void *buf, size_t count)
{
    if (!state || state->directory || (flags & O_ACCMODE) == O_RDONLY) {
        writeError = true;
        return 0;
    }
    if (flags & O_APPEND) {
        pos = fileSize();
    }
    ssize_t n = pwrite(state->fd, buf, count, (off_t)pos);
    cacheLength = 0;
    if (n < 0 || (size_t)n != count) {
        writeError = true;
        /* SdFat returns -1 as size_t */
        return (size_t)-1;
    }
    pos += n;
    return (size_t)n;
}

bool FsBaseFile::seekSet(uint64_t position)
{
    if (!state) {
        return false;
    }
    if (state->directory) {
        /* a directory position is an entry index times 32, as on FAT */
        dirIndex = position / 32;
        return true;
    }
    /* SdFat refuses a seek past the end of a file opened for reading */
    if (position > fileSize() && (flags & O_ACCMODE) == O_RDONLY) {
        return false;
    }
    pos = position;
    return true;
}

bool FsBaseFile::sync()
{
    if (!state) {
        return false;
    }
    return state->directory || fsync(state->fd) == 0 || errno == EINVAL;
}

bool FsBaseFile::truncate()
{
    return truncate(pos);
}

bool FsBaseFile::truncate(uint64_t length)
{
    if (!state || state->directory || (flags & O_ACCMODE) == O_RDONLY) {
        return false;
    }
    cacheLength = 0;
    if (ftruncate(state->fd, (off_t)length) != 0) {
        return false;
    }
    if (pos > length) {
        pos = length;
    }
    return true;
}

size_t FsBaseFile::getName(char *name, size_t len)
{
    if (!name || len == 0) {
        return 0;
    }
    if (!isOpen()) {
        name[0] = '\0';
        return 0;
    }
    std::string base = cardPath == "/" ? "/" : cardPath.substr(cardPath.rfind('/') + 1);
    /* the name as it is on the card, after a case fold */
    std::string host = hostCardPath(cardPath.c_str());
    if (cardPath != "/") {
        base = host.substr(host.rfind('/') + 1);
    }
    if (base.size() + 1 > len) {
        name[0] = '\0';
        return 0;
    }
    memcpy(name, base.c_str(), base.size() + 1);
    return base.size();
}

int FsBaseFile::fgets(char *str, int num, char *delim)
{
    int n = 0;
    while (n < num - 1) {
        int c = read();
        if (c < 0) {
            break;
        }
        str[n++] = (char)c;
        if (delim ? strchr(delim, c) != nullptr : c == '\n') {
            break;
        }
    }
    str[n] = '\0';
    return n;
}

bool FsBaseFile::exists(const char *path)
{
    if (!isDir()) {
        return false;
    }
    FsBaseFile file;
    return file.open(this, path, O_RDONLY);
}

bool FsBaseFile::mkdir(FsBaseFile *dir, const char *path, bool pFlag)
{
    if (!dir || !dir->isDir()) {
        return false;
    }
    std::string card = (path && path[0] == '/') ? path : cardJoin(dir->cardPath, path ? path : "");
    FsVolume volume;
    if (!volume.mkdir(card.c_str(), pFlag)) {
        return false;
    }
    return open(card.c_str(), O_RDONLY);
}

bool FsBaseFile::remove()
{
    if (!isOpen() || isDir() || isReadOnly()) {
        return false;
    }
    std::string host = hostCardPath(cardPath.c_str());
    close();
    return ::unlink(host.c_str()) == 0;
}

bool FsBaseFile::remove(const char *path)
{
    FsBaseFile file;
    if (!file.open(this, path, O_WRONLY)) {
        return false;
    }
    return file.remove();
}

bool FsBaseFile::rename(const char *newPath)
{
    if (!isOpen()) {
        return false;
    }
    FsVolume volume;
    if (!volume.rename(cardPath.c_str(), newPath)) {
        return false;
    }
    std::string card;
    for (const std::string &part : components(newPath)) {
        card += "/" + part;
    }
    cardPath = card;
    return true;
}

bool FsBaseFile::rmdir()
{
    if (!isDir()) {
        return false;
    }
    std::string host = hostCardPath(cardPath.c_str());
    close();
    return ::rmdir(host.c_str()) == 0;
}

/* --- the volume --- */

bool FsVolume::exists(const char *path)
{
    struct stat st;
    return stat(hostCardPath(path).c_str(), &st) == 0;
}

bool FsVolume::mkdir(const char *path, bool pFlag)
{
    std::vector<std::string> parts = components(path);
    std::string card;
    for (size_t i = 0; i < parts.size(); i++) {
        card += "/" + parts[i];
        std::string host = hostCardPath(card.c_str());
        struct stat st;
        if (stat(host.c_str(), &st) == 0) {
            if (!S_ISDIR(st.st_mode)) {
                return false;
            }
            if (i + 1 == parts.size()) {
                /* SdFat fails on an existing directory */
                return false;
            }
            continue;
        }
        if (i + 1 < parts.size() && !pFlag) {
            return false;
        }
        if (::mkdir(host.c_str(), 0755) != 0) {
            return false;
        }
    }
    return !parts.empty();
}

FsFile FsVolume::open(const char *path, oflag_t oflag)
{
    FsFile file;
    file.open(path, oflag);
    return file;
}

bool FsVolume::remove(const char *path)
{
    std::string host = hostCardPath(path);
    struct stat st;
    if (stat(host.c_str(), &st) != 0 || S_ISDIR(st.st_mode)) {
        return false;
    }
    return ::unlink(host.c_str()) == 0;
}

bool FsVolume::rename(const char *oldPath, const char *newPath)
{
    std::string from = hostCardPath(oldPath);
    std::string to = hostCardPath(newPath);
    struct stat st;
    /* SdFat does not replace an existing file */
    if (stat(to.c_str(), &st) == 0) {
        return false;
    }
    return ::rename(from.c_str(), to.c_str()) == 0;
}

bool FsVolume::rmdir(const char *path)
{
    return ::rmdir(hostCardPath(path).c_str()) == 0;
}

/* --- the card --- */

bool SdFs::begin(SdioConfig config)
{
    return begin((uint8_t)0);
}

bool SdFs::begin(SdSpiConfig config)
{
    return begin((uint8_t)0);
}

/* the card is there when its directory is (it is created if absent) */
bool SdFs::begin(uint8_t csPin)
{
    struct stat st;
    if (stat(cardRoot.c_str(), &st) != 0) {
        if (::mkdir(cardRoot.c_str(), 0755) != 0) {
            errorCode = 0x01;
            return false;
        }
        fprintf(stderr, "host: card: created %s\n", cardRoot.c_str());
    } else if (!S_ISDIR(st.st_mode)) {
        errorCode = 0x01;
        return false;
    }
    errorCode = 0;
    return true;
}

static bool removeTree(const std::string &path)
{
    struct stat st;
    if (lstat(path.c_str(), &st) != 0) {
        return false;
    }
    if (S_ISDIR(st.st_mode)) {
        if (DIR *dir = opendir(path.c_str())) {
            while (struct dirent *entry = readdir(dir)) {
                if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) {
                    removeTree(path + "/" + entry->d_name);
                }
            }
            closedir(dir);
        }
        return ::rmdir(path.c_str()) == 0;
    }
    return ::unlink(path.c_str()) == 0;
}

bool SdFs::format(Print *pr)
{
    fprintf(stderr, "host: card: format: emptying %s\n", cardRoot.c_str());
    bool ok = true;
    if (DIR *dir = opendir(cardRoot.c_str())) {
        while (struct dirent *entry = readdir(dir)) {
            if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) {
                ok &= removeTree(cardRoot + "/" + entry->d_name);
            }
        }
        closedir(dir);
    }
    return ok;
}

/* --- StdioStream --- */

bool StdioStream::fopen(const char *path, const char *mode)
{
    fclose();
    file = ::fopen(hostCardPath(path).c_str(), mode);
    return file != nullptr;
}

int StdioStream::fclose()
{
    int rc = 0;
    if (file) {
        rc = ::fclose(file);
        file = nullptr;
    }
    return rc;
}

char *StdioStream::fgets(char *str, size_t num, size_t *len)
{
    char *s = file ? ::fgets(str, (int)num, file) : nullptr;
    if (len) {
        *len = s ? strlen(s) : 0;
    }
    return s;
}
