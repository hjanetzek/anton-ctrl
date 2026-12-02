/**
 * @file ReplyWriter.h
 *
 * @brief A SysEx reply written a piece at a time.
 *
 * For a reply too large to build in one buffer - the parameter map (01 41),
 * the page view (01 52): bytes are appended to a small buffer and sent with
 * sendSysExPartial() whenever it fills, and once more at the end. The caller
 * writes the F0 header and the F7 itself, and calls flush() last.
 */
#pragma once

#include "MidiOutput.h"
#include "Arduino.h"

#include <stdio.h>
#include <string.h>

#ifdef ELECTRA_HOST
/* the host's capture of a reply (host/bsp/hostsurface.cpp: the zynelectra
 * library's page view): true when it took the bytes, which then do not go
 * out */
bool hostReplyCapture(const uint8_t *data, size_t length);
#endif

/* a piece of the reply, appended to and sent when it fills */
class ReplyWriter
{
public:
    explicit ReplyWriter(uint8_t newPort) : port(newPort), length(0)
    {
    }

    void bytes(const uint8_t *data, size_t count)
    {
        for (size_t i = 0; i < count; i++) {
            if (length == sizeof(buffer)) {
                flush();
            }
            buffer[length++] = data[i];
        }
    }

    void text(const char *t)
    {
        bytes((const uint8_t *)t, strlen(t));
    }

    /* a JSON string: the 7-bit printable characters, quotes and
     * backslashes escaped, anything else dropped */
    void string(const char *t)
    {
        text("\"");
        for (const char *c = t ? t : ""; *c; c++) {
            if (*c == '"' || *c == '\\') {
                text("\\");
            }
            if ((uint8_t)*c >= 0x20 && (uint8_t)*c < 0x7F) {
                bytes((const uint8_t *)c, 1);
            }
        }
        text("\"");
    }

    void number(long n)
    {
        char t[16];
        snprintf(t, sizeof(t), "%ld", n);
        text(t);
    }

    void flush(void)
    {
        if (length > 0) {
#ifdef ELECTRA_HOST
            if (hostReplyCapture(buffer, length)) {
                length = 0;
                return;
            }
#endif
            MidiOutput::sendSysExPartial(
                MidiInterface::Type::MidiUsbDev, port, buffer, length, false);
            length = 0;
            /* The USB device's buffers are small and a large map is tens
             * of kilobytes: a breather for them to drain, as the file
             * transfers take (sendSysExFile). */
            delay(0);
        }
    }

private:
    uint8_t port;
    uint8_t buffer[192];
    size_t length;
};
