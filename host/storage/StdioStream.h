/*
 * StdioStream.h - host replacement of SdFat's StdioStream (the minimal stdio
 * stream the firmware's Lua bridge loads scripts with): a stdio FILE on the
 * card directory.
 */
#pragma once

#include <stdio.h>
#include <stdint.h>
#include <stddef.h>

class StdioStream
{
public:
    StdioStream()
    {
    }
    ~StdioStream()
    {
        fclose();
    }
    StdioStream(const StdioStream &) = delete;
    StdioStream &operator=(const StdioStream &) = delete;

    void clearerr()
    {
        if (file) {
            ::clearerr(file);
        }
    }
    int fclose();
    int feof()
    {
        return file ? ::feof(file) : 1;
    }
    int ferror()
    {
        return file ? ::ferror(file) : 1;
    }
    int fflush()
    {
        return file ? ::fflush(file) : EOF;
    }
    int fgetc()
    {
        return file ? ::fgetc(file) : EOF;
    }
    char *fgets(char *str, size_t num, size_t *len = 0);
    bool fopen(const char *path, const char *mode);
    int fputc(int c)
    {
        return file ? ::fputc(c, file) : EOF;
    }
    int fputs(const char *str)
    {
        return file ? ::fputs(str, file) : EOF;
    }
    size_t fread(void *ptr, size_t size, size_t count)
    {
        return file ? ::fread(ptr, size, count, file) : 0;
    }
    int fseek(int32_t offset, int origin)
    {
        return file ? ::fseek(file, offset, origin) : -1;
    }
    int32_t ftell()
    {
        return file ? (int32_t)::ftell(file) : -1;
    }
    size_t fwrite(const void *ptr, size_t size, size_t count)
    {
        return file ? ::fwrite(ptr, size, count, file) : 0;
    }
    int getc()
    {
        return fgetc();
    }
    int putc(int c)
    {
        return fputc(c);
    }
    bool rewind()
    {
        if (!file) {
            return false;
        }
        ::rewind(file);
        return true;
    }
    int ungetc(int c)
    {
        return file ? ::ungetc(c, file) : EOF;
    }

private:
    FILE *file = nullptr;
};
