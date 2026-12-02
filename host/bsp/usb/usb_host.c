/*
 * usb_host.c - the USB device side on the host (see usb_host.h), and the
 * firmware's bsp/usb/usb_midi.c compiled on top of it.
 */
#include "usb/usb_host.h"
#include "mk66fx1m0.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

volatile int rxIsrDisabled = 0;
volatile uint8_t usb_configuration = 0;
uint16_t usb_rx_byte_count_data = 0;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

/* a singly linked FIFO of packets */
struct queue {
    usb_packet_t *first;
    usb_packet_t *last;
    uint32_t count;
};

static struct queue rxQueue, txQueue;
static int consumerAttached = 0;
static uint64_t packetsSent = 0;

static void push(struct queue *q, usb_packet_t *p)
{
    p->next = NULL;
    if (q->last) {
        q->last->next = p;
    } else {
        q->first = p;
    }
    q->last = p;
    q->count++;
}

static usb_packet_t *pop(struct queue *q)
{
    usb_packet_t *p = q->first;
    if (p) {
        q->first = p->next;
        if (!q->first) {
            q->last = NULL;
        }
        q->count--;
    }
    return p;
}

/* The Teensy's packets come from a static pool (usb_mem.c), not the heap,
 * so the RAM model must not count them: one is taken on one thread and
 * given back on another (a reply is queued by the firmware and drained by
 * the host's poll, a received one the other way round), and counted, every
 * packet of a large reply stayed in the model's heap for good - after a
 * 02 41 or 02 52 of a few kilobytes the next preset was "too large". */
void *__real_calloc(size_t n, size_t size);
void __real_free(void *p);

/* Each packet carries a tag per event packet behind the firmware's struct
 * (usb_mem.h is the firmware's): the preset context the event was sent for
 * (MidiOwner.h), stored as usb_midi.c stores the event (HOST_USB_MIDI_STORED
 * below), handed out by usb_host_take_transmitted. */
#define OWNER_ROOM (MIDI_TX_SIZE / 4 > MIDI_RX_SIZE / 4 ? MIDI_TX_SIZE / 4 : MIDI_RX_SIZE / 4)

static uint8_t *ownersOf(usb_packet_t *p)
{
    return (uint8_t *)(p + 1);
}

usb_packet_t *usb_malloc(void)
{
    usb_packet_t *p = (usb_packet_t *)__real_calloc(1, sizeof(usb_packet_t) + OWNER_ROOM);
    return p;
}

usb_packet_t *usb_malloc_tx(void)
{
    return usb_malloc();
}

void usb_free(usb_packet_t *p)
{
    __real_free(p);
}

void usb_init(uint8_t keyboardEnabled, uint8_t mouseEnabled, uint8_t keymediaEnabled)
{
    /* enumerated by the computer at once */
    usb_configuration = 1;
}

void usb_stop(void)
{
    usb_configuration = 0;
}

void usb_init_serialnumber(void)
{
}

usb_packet_t *usb_rx(uint32_t endpoint)
{
    if (endpoint != MIDI_RX_ENDPOINT) {
        return NULL;
    }
    pthread_mutex_lock(&lock);
    usb_packet_t *p = pop(&rxQueue);
    if (p) {
        usb_rx_byte_count_data = p->len;
    }
    pthread_mutex_unlock(&lock);
    return p;
}

uint32_t usb_tx_byte_count(uint32_t endpoint)
{
    return 0;
}

uint32_t usb_tx_packet_count(uint32_t endpoint)
{
    pthread_mutex_lock(&lock);
    uint32_t n = txQueue.count;
    pthread_mutex_unlock(&lock);
    return n;
}

void usb_tx(uint32_t endpoint, usb_packet_t *packet)
{
    pthread_mutex_lock(&lock);
    packetsSent += packet->len / 4;
    if (consumerAttached) {
        packet->index = 0;
        push(&txQueue, packet);
        packet = NULL;
    }
    pthread_mutex_unlock(&lock);
    if (packet) {
        usb_free(packet);
    }
}

int usb_host_receive(const uint32_t *packets, size_t count)
{
    /* 16 event packets to a USB packet, as a full-speed bulk transfer */
    while (count > 0) {
        usb_packet_t *p = usb_malloc();
        if (!p) {
            return -1;
        }
        size_t n = count < MIDI_RX_SIZE / 4 ? count : MIDI_RX_SIZE / 4;
        memcpy(p->buf, packets, n * 4);
        p->len = n * 4;
        p->index = 0;
        pthread_mutex_lock(&lock);
        push(&rxQueue, p);
        pthread_mutex_unlock(&lock);
        packets += n;
        count -= n;
    }
    return 0;
}

size_t usb_host_take_transmitted(uint32_t *packets, uint8_t *owners, size_t maxPackets)
{
    size_t n = 0;
    pthread_mutex_lock(&lock);
    while (n < maxPackets && txQueue.first) {
        usb_packet_t *p = txQueue.first;
        while (p->index < p->len && n < maxPackets) {
            if (owners) {
                owners[n] = p->index / 4 < OWNER_ROOM ? ownersOf(p)[p->index / 4] : 0;
            }
            memcpy(&packets[n++], p->buf + p->index, 4);
            p->index += 4;
        }
        if (p->index >= p->len) {
            usb_free(pop(&txQueue));
        }
    }
    pthread_mutex_unlock(&lock);
    return n;
}

void usb_host_set_consumer(int attached)
{
    pthread_mutex_lock(&lock);
    consumerAttached = attached;
    pthread_mutex_unlock(&lock);
}

uint64_t usb_host_packets_sent(void)
{
    pthread_mutex_lock(&lock);
    uint64_t n = packetsSent;
    pthread_mutex_unlock(&lock);
    return n;
}

/* the firmware's USB MIDI code, with the host's tag (above) */
#define HOST_USB_MIDI_STORED(packet, i) \
    do { \
        if ((i) < OWNER_ROOM) { \
            ownersOf(packet)[(i)] = hostMidiOwnerTag(); \
        } \
    } while (0)
#include "usb/usb_midi.c"
