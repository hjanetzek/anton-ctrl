/*
 * hosttrace.cpp - the trace build's RTT up-buffer as a file (see
 * SEGGER_RTT.h). Without --trace FILE the records are dropped, as on a unit
 * no probe reads.
 */
#include "SEGGER_RTT.h"
#include "hostapi.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static FILE *traceFile = nullptr;

void hostTraceSetFile(const char *path)
{
    if (traceFile) {
        fclose(traceFile);
    }
    traceFile = path ? fopen(path, "w") : nullptr;
    if (path && !traceFile) {
        hostLogf("%s: %s", path, strerror(errno));
    }
}

extern "C" {
void SEGGER_RTT_Init(void)
{
}

int SEGGER_RTT_ConfigUpBuffer(unsigned bufferIndex,
                              const char *name,
                              void *buffer,
                              unsigned bufferSize,
                              unsigned flags)
{
    return 0;
}

unsigned SEGGER_RTT_Write(unsigned bufferIndex, const void *buffer, unsigned numBytes)
{
    if (traceFile) {
        fwrite(buffer, 1, numBytes, traceFile);
        fflush(traceFile);
    }
    return numBytes;
}
}
