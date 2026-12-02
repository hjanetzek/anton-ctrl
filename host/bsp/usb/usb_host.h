/*
 * usb_host.h - the USB device transport on the host (usb_host.c): what
 * firmware-mk1/bsp/usb/usb_dev.h and usb_mem*.h declare, on packet rings.
 * The firmware's own USB MIDI code (bsp/usb/usb_midi.c) runs on it
 * unchanged. (usb_dev.h itself is included by usb_midi.c as well; its
 * declarations agree with these. Defining its include guard instead does not
 * work: its #else branch then declares a usb_init(void).) usb_malloc_tx()
 * is declared here because usb_midi.c uses it without a declaration.
 */
#ifndef usb_host_h_
#define usb_host_h_

#include <stdint.h>
#include <stddef.h>
#include "usb/usb_desc.h"
#include "usb/usb_mem.h"

#ifdef __cplusplus
extern "C" {
#endif

extern volatile int rxIsrDisabled;
extern volatile uint8_t usb_configuration;
extern uint16_t usb_rx_byte_count_data;

void usb_init(uint8_t keyboardEnabled, uint8_t mouseEnabled, uint8_t keymediaEnabled);
void usb_stop(void);
void usb_init_serialnumber(void);
usb_packet_t *usb_rx(uint32_t endpoint);
uint32_t usb_tx_byte_count(uint32_t endpoint);
uint32_t usb_tx_packet_count(uint32_t endpoint);
void usb_tx(uint32_t endpoint, usb_packet_t *packet);
usb_packet_t *usb_malloc_tx(void);
void usb_midi_flush_output(void);

/* host side (any thread): USB MIDI event packets from the computer, and the
 * packets the firmware sent. Without a consumer, sent packets are taken
 * and dropped, as by a computer that reads its MIDI port and ignores it. */
int usb_host_receive(const uint32_t *packets, size_t count);
/* owners (may be NULL): each packet's tag (MidiOwner.h: the preset context
 * it was sent for, hostMidiOwnerTag() when the firmware stored it) */
size_t usb_host_take_transmitted(uint32_t *packets, uint8_t *owners, size_t maxPackets);
/* the firmware's current MIDI owner (host/bsp/hostmidi.cpp) */
uint8_t hostMidiOwnerTag(void);
void usb_host_set_consumer(int attached);
uint64_t usb_host_packets_sent(void);

#ifdef __cplusplus
}
#endif

#endif
