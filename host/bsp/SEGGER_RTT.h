/*
 * SEGGER_RTT.h - host replacement of lib/SEGGER_RTT for the trace build
 * (cmake -DTRACE=ON, PLAN.md 6, phase 7): the firmware's behavioural trace
 * (src/System/Trace.cpp) writes its records to an up-buffer that a J-Link
 * reads on the unit; here the records go to a file (--trace FILE), in the
 * same line format, for tools/compat_replay.py and the firmware's own
 * compatibility harness (firmware-mk1/tools/compat).
 */
#pragma once

#define SEGGER_RTT_MODE_NO_BLOCK_SKIP 0
#define SEGGER_RTT_MODE_NO_BLOCK_TRIM 1
#define SEGGER_RTT_MODE_BLOCK_IF_FIFO_FULL 2

#ifdef __cplusplus
extern "C" {
#endif

void SEGGER_RTT_Init(void);
int SEGGER_RTT_ConfigUpBuffer(unsigned bufferIndex,
                              const char *name,
                              void *buffer,
                              unsigned bufferSize,
                              unsigned flags);
unsigned SEGGER_RTT_Write(unsigned bufferIndex, const void *buffer, unsigned numBytes);

#ifdef __cplusplus
}
#endif
