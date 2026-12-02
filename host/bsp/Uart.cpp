/*
 * Uart.cpp - the DIN MIDI ports (Serial1, Serial2) on byte rings. The
 * firmware side reads and writes on its thread; the host side
 * (hostReceive, hostTakeTransmitted) may be another thread.
 */
#include "Arduino.h"
#include "Uart.h"

#include <mutex>

extern "C" uint8_t hostMidiOwnerTag(void);

static std::mutex uartLock;

Uart Serial1(1);
Uart Serial2(2);

Uart::Uart(uint8_t newSerialId) : serialId(newSerialId)
{
}

void Uart::begin(uint32_t baud)
{
}

int Uart::available(void)
{
    std::lock_guard<std::mutex> guard(uartLock);
    int n = rx_buffer_head - rx_buffer_tail;
    return n < 0 ? n + SERIAL_RX_BUFFER_SIZE : n;
}

int Uart::peek(void)
{
    std::lock_guard<std::mutex> guard(uartLock);
    if (rx_buffer_head == rx_buffer_tail) {
        return -1;
    }
    return rx_buffer[rx_buffer_tail];
}

int Uart::read(void)
{
    std::lock_guard<std::mutex> guard(uartLock);
    if (rx_buffer_head == rx_buffer_tail) {
        return -1;
    }
    int c = rx_buffer[rx_buffer_tail];
    rx_buffer_tail = (rx_buffer_tail + 1) % SERIAL_RX_BUFFER_SIZE;
    return c;
}

void Uart::flush(void)
{
}

void Uart::clear(void)
{
    std::lock_guard<std::mutex> guard(uartLock);
    rx_buffer_head = rx_buffer_tail = 0;
}

/* the 256-byte transmit buffer, as on the unit: MidiOutput::canSend()
 * depends on it */
int Uart::availableForWrite(void)
{
    std::lock_guard<std::mutex> guard(uartLock);
    int used = tx_buffer_head - tx_buffer_tail;
    if (used < 0) {
        used += SERIAL_TX_BUFFER_SIZE;
    }
    return SERIAL_TX_BUFFER_SIZE - 1 - used;
}

size_t Uart::write(uint8_t c)
{
    std::lock_guard<std::mutex> guard(uartLock);
    uint16_t head = (tx_buffer_head + 1) % SERIAL_TX_BUFFER_SIZE;
    if (head == tx_buffer_tail) {
        /* full: the unit waits for the line; with no line connected
         * (phase 2) the oldest byte goes */
        tx_buffer_tail = (tx_buffer_tail + 1) % SERIAL_TX_BUFFER_SIZE;
    }
    tx_buffer[tx_buffer_head] = c;
    tx_owner[tx_buffer_head] = hostMidiOwnerTag();
    tx_buffer_head = head;
    return 1;
}

void Uart::hostReceive(const uint8_t *data, size_t length)
{
    std::lock_guard<std::mutex> guard(uartLock);
    for (size_t i = 0; i < length; i++) {
        uint16_t head = (rx_buffer_head + 1) % SERIAL_RX_BUFFER_SIZE;
        if (head == rx_buffer_tail) {
            break; /* overrun */
        }
        rx_buffer[rx_buffer_head] = data[i];
        rx_buffer_head = head;
    }
}

size_t Uart::hostTakeTransmitted(uint8_t *data, size_t maxLength, uint8_t *owners)
{
    std::lock_guard<std::mutex> guard(uartLock);
    size_t n = 0;
    while (n < maxLength && tx_buffer_tail != tx_buffer_head) {
        if (owners) {
            owners[n] = tx_owner[tx_buffer_tail];
        }
        data[n++] = tx_buffer[tx_buffer_tail];
        tx_buffer_tail = (tx_buffer_tail + 1) % SERIAL_TX_BUFFER_SIZE;
    }
    return n;
}
