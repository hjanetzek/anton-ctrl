/*
 * Uart.h - host Uart (Serial1, Serial2: the DIN MIDI ports), the interface of
 * firmware-mk1/bsp/Uart.h. A Stream on byte rings (host/bsp/Uart.cpp); the
 * other side is the host's MIDI layer.
 */
#pragma once

#include "mk66fx1m0.h"
#include "Stream.h"

#define SERIAL_TX_BUFFER_SIZE 256
#define SERIAL_RX_BUFFER_SIZE 1024

class Uart : public Stream
{
public:
    Uart(uint8_t newSerialId);
    ~Uart() = default;

    void begin(uint32_t baud);
    int available(void);
    int peek(void);
    int read(void);
    void flush(void);
    void clear(void);
    int availableForWrite(void);
    using Print::write;
    size_t write(uint8_t c);

    /* host side: bytes in from the wire, bytes out to the wire */
    void hostReceive(const uint8_t *data, size_t length);
    /* owners (may be null): each byte's tag (MidiOwner.h, the context it
     * was sent for; hostMidiOwnerTag() when it was written) */
    size_t hostTakeTransmitted(uint8_t *data, size_t maxLength, uint8_t *owners = nullptr);

    uint8_t serialId = 0;

private:
    uint8_t tx_buffer[SERIAL_TX_BUFFER_SIZE];
    uint8_t tx_owner[SERIAL_TX_BUFFER_SIZE];
    uint8_t rx_buffer[SERIAL_RX_BUFFER_SIZE];
    uint16_t tx_buffer_head = 0;
    uint16_t tx_buffer_tail = 0;
    uint16_t rx_buffer_head = 0;
    uint16_t rx_buffer_tail = 0;
};

extern Uart Serial1;
extern Uart Serial2;
