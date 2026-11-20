/*
 * SdFat.h - host replacement of lib/SdFat (SdFat v2, Bill Greiman, MIT
 * licence): the subset the firmware uses, on POSIX files under the card
 * directory (--card DIR).
 *
 * The class and method names and signatures are SdFat's, as configured for
 * the Teensy (SDFAT_FILE_TYPE 3: SdFs, FsFile, File = FsFile), so that
 * overload resolution in the firmware is the same as on the unit.
 *
 * Paths are taken relative to the card directory, with or without a leading
 * '/'. A path that does not exist as given is looked up case-insensitively,
 * component by component, as on the FAT card (which is case-insensitive);
 * every such fold is logged once to stderr.
 */
#pragma once

#include <fcntl.h>
#include <stdint.h>
#include <stddef.h>
#include <memory>
#include <string>

#include "Arduino.h"
#include "Stream.h"

/* SdFat's flags with USE_FCNTL_H (common/FsApiConstants.h) */
#ifndef O_AT_END
#define O_AT_END O_NONBLOCK
#endif
#define O_READ O_RDONLY
#define O_WRITE O_WRONLY
typedef int oflag_t;

#define FILE_READ O_RDONLY
#define FILE_WRITE (O_RDWR | O_CREAT | O_AT_END)

/* card configurations: accepted and ignored */
#define FIFO_SDIO 0
#define DMA_SDIO 1
#define DEDICATED_SPI 0x80
#define SHARED_SPI 0
class SdioConfig
{
public:
    SdioConfig()
    {
    }
    explicit SdioConfig(uint8_t opt)
    {
    }
};
class SdSpiConfig
{
public:
    SdSpiConfig(uint8_t cs, uint8_t opt = 0, uint32_t maxSpeed = 0)
    {
    }
};

/* the host card: the directory the card's root is mapped to */
void hostCardSetRoot(const char *directory);
const char *hostCardRoot(void);
/* the host path of a card path; folds the case of existing components */
std::string hostCardPath(const char *path);

struct HostFileState;

class FsBaseFile
{
public:
    FsBaseFile()
    {
    }
    ~FsBaseFile()
    {
        close();
    }
    FsBaseFile(const FsBaseFile &from);
    FsBaseFile &operator=(const FsBaseFile &from);

    operator bool() const
    {
        return isOpen();
    }
    int available();
    void clearWriteError()
    {
        writeError = false;
    }
    bool close();
    uint64_t curPosition() const
    {
        return pos;
    }
    bool exists(const char *path);
    int fgets(char *str, int num, char *delim = nullptr);
    uint64_t fileSize() const;
    void flush()
    {
        sync();
    }
    size_t getName(char *name, size_t len);
    bool getWriteError() const
    {
        return writeError;
    }
    uint8_t getError() const
    {
        return writeError ? 1 : 0;
    }
    bool isBusy()
    {
        return false;
    }
    bool isDir() const;
    bool isDirectory() const
    {
        return isDir();
    }
    bool isFile() const
    {
        return isOpen() && !isDir();
    }
    bool isHidden() const
    {
        return false;
    }
    bool isOpen() const
    {
        return state != nullptr;
    }
    bool isReadOnly() const;
    bool isSubDir() const
    {
        return isDir();
    }
    bool mkdir(FsBaseFile *dir, const char *path, bool pFlag = true);
    bool open(FsBaseFile *dir, const char *path, oflag_t oflag = O_RDONLY);
    bool open(const char *path, oflag_t oflag = O_RDONLY);
    bool openNext(FsBaseFile *dir, oflag_t oflag = O_RDONLY);
    int peek();
    uint64_t position() const
    {
        return curPosition();
    }
    bool preAllocate(uint64_t length)
    {
        return isOpen();
    }
    int read();
    int read(void *buf, size_t count);
    bool remove();
    bool remove(const char *path);
    bool rename(const char *newPath);
    void rewind()
    {
        seekSet(0);
        dirIndex = 0;
    }
    void rewindDirectory()
    {
        if (isDir()) {
            rewind();
        }
    }
    bool rmdir();
    bool seek(uint64_t pos)
    {
        return seekSet(pos);
    }
    bool seekCur(int64_t offset)
    {
        return seekSet(pos + offset);
    }
    bool seekEnd(int64_t offset = 0)
    {
        return seekSet(fileSize() + offset);
    }
    bool seekSet(uint64_t position);
    uint64_t size() const
    {
        return fileSize();
    }
    bool sync();
    bool truncate();
    bool truncate(uint64_t length);
    size_t write(uint8_t b)
    {
        return write(&b, 1);
    }
    size_t write(const void *buf, size_t count);

protected:
    /* the card path of this file (for getName, remove, rename) */
    std::string cardPath;

private:
    bool openHost(const std::string &card, oflag_t oflag);
    bool fillCache(void);

    std::shared_ptr<HostFileState> state;
    uint64_t pos = 0;
    oflag_t flags = 0;
    bool writeError = false;
    /* the next entry openNext() returns, for a directory */
    uint32_t dirIndex = 0;
    /* a read cache: the firmware's parsers read byte by byte */
    uint8_t cache[512];
    uint64_t cacheStart = 0;
    size_t cacheLength = 0;
};

class FsFile : public Stream, public FsBaseFile
{
public:
    using FsBaseFile::clearWriteError;
    using FsBaseFile::getWriteError;
    using FsBaseFile::read;
    using FsBaseFile::write;

    FsFile()
    {
    }

    int available()
    {
        return FsBaseFile::available();
    }
    void flush()
    {
        FsBaseFile::sync();
    }
    bool isDirectory()
    {
        return FsBaseFile::isDir();
    }
    const char *name() const
    {
        return "use getName()";
    }
    int peek()
    {
        return FsBaseFile::peek();
    }
    uint64_t position()
    {
        return FsBaseFile::curPosition();
    }
    int read()
    {
        return FsBaseFile::read();
    }
    void rewindDirectory()
    {
        if (FsBaseFile::isDir()) {
            FsBaseFile::rewind();
        }
    }
    bool seek(uint64_t pos)
    {
        return FsBaseFile::seekSet(pos);
    }
    uint64_t size()
    {
        return FsBaseFile::fileSize();
    }
    size_t write(uint8_t b)
    {
        return FsBaseFile::write(b);
    }
    size_t write(const uint8_t *buffer, size_t size)
    {
        return FsBaseFile::write(buffer, size);
    }

    FsFile openNextFile(oflag_t oflag = O_RDONLY)
    {
        FsFile tmpFile;
        tmpFile.openNext(this, oflag);
        return tmpFile;
    }
};

typedef FsBaseFile SdBaseFile;

class FsVolume
{
public:
    bool exists(const char *path);
    bool mkdir(const char *path, bool pFlag = true);
    FsFile open(const char *path, oflag_t oflag = O_RDONLY);
    bool remove(const char *path);
    bool rename(const char *oldPath, const char *newPath);
    bool rmdir(const char *path);
    bool chdir(const char *path = "/")
    {
        return true;
    }
    uint32_t clusterCount() const
    {
        return 1u << 20;
    }
    uint32_t freeClusterCount() const
    {
        return 1u << 19;
    }
    uint32_t bytesPerCluster() const
    {
        return 32768;
    }
    uint32_t sectorsPerCluster() const
    {
        return 64;
    }
    uint8_t fatType() const
    {
        return 32;
    }
};

class SdFs : public FsVolume
{
public:
    bool begin(SdioConfig config);
    bool begin(SdSpiConfig config);
    bool begin(uint8_t csPin = 0);
    /* removes everything under the card directory */
    bool format(Print *pr = nullptr);
    void end(void)
    {
    }
    uint8_t sdErrorCode() const
    {
        return errorCode;
    }
    uint8_t sdErrorData() const
    {
        return 0;
    }

private:
    uint8_t errorCode = 0;
};

typedef SdFs SdFat;
typedef FsFile File;
