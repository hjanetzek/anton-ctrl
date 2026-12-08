/*
 * USBHost_t36.h - host replacement of lib/USBHost_t36 (Teensy USB host
 * library, Paul Stoffregen, PJRC, MIT licence; see the original's header).
 *
 * The parts the firmware uses: USBHost, USBDriver, USBHub and MIDIDevice.
 * MIDIDevice's public interface is the library's, verbatim (its part of
 * firmware-mk1/lib/USBHost_t36/USBHost_t36.h); the EHCI transport under it
 * is replaced by packet rings (host/usbhost/midi.cpp) that the host's MIDI
 * layer fills and drains: an ALSA client or a virtual device appears as a
 * connected USB MIDI device (PLAN.md 3.5). The pattern is from
 * cynthian/port addon/arduino/include/USBHost_t36.h, at 11dc641.
 */
#ifndef USBHost_t36_h_
#define USBHost_t36_h_

#include <stdint.h>
#include <stddef.h>
#include <mutex>
#include "Arduino.h"

class USBHost
{
public:
    static void begin(void)
    {
    }
    static void Task(void)
    {
    }
    static void stop(void)
    {
    }
};

class USBDriver
{
public:
    /* connected: a device is attached */
    operator bool()
    {
        return connected;
    }
    uint16_t idVendor()
    {
        return connected ? vid : 0;
    }
    uint16_t idProduct()
    {
        return connected ? pid : 0;
    }
    const uint8_t *manufacturer()
    {
        return connected ? (const uint8_t *)strManufacturer : nullptr;
    }
    const uint8_t *product()
    {
        return connected ? (const uint8_t *)strProduct : nullptr;
    }
    const uint8_t *serialNumber()
    {
        return connected ? (const uint8_t *)strSerial : nullptr;
    }

    /* host side: attach (true) or detach a device */
    void hostSetConnected(bool on,
                          const char *manufacturer = "",
                          const char *product = "",
                          const char *serial = "",
                          uint16_t vendorId = 0,
                          uint16_t productId = 0);

protected:
    USBDriver()
    {
    }
    volatile bool connected = false;

private:
    char strManufacturer[64] = {};
    char strProduct[64] = {};
    char strSerial[64] = {};
    uint16_t vid = 0;
    uint16_t pid = 0;
};

class USBHub : public USBDriver
{
public:
    USBHub(USBHost &host)
    {
    }
    USBHub(USBHost *host)
    {
    }
};

class MIDIDevice : public USBDriver
{
public:
    enum { SYSEX_MAX_LEN = 128 };

    // Message type names for compatibility with Arduino MIDI library 4.3.1
    enum MidiType {
        InvalidType = 0x00, // For notifying errors
        NoteOff = 0x80, // Note Off
        NoteOn = 0x90, // Note On
        AfterTouchPoly = 0xA0, // Polyphonic AfterTouch
        ControlChange = 0xB0, // Control Change / Channel Mode
        ProgramChange = 0xC0, // Program Change
        AfterTouchChannel = 0xD0, // Channel (monophonic) AfterTouch
        PitchBend = 0xE0, // Pitch Bend
        SystemExclusive = 0xF0, // System Exclusive
        TimeCodeQuarterFrame =
            0xF1, // System Common - MIDI Time Code Quarter Frame
        SongPosition = 0xF2, // System Common - Song Position Pointer
        SongSelect = 0xF3, // System Common - Song Select
        TuneRequest = 0xF6, // System Common - Tune Request
        Clock = 0xF8, // System Real Time - Timing Clock
        Start = 0xFA, // System Real Time - Start
        Continue = 0xFB, // System Real Time - Continue
        Stop = 0xFC, // System Real Time - Stop
        ActiveSensing = 0xFE, // System Real Time - Active Sensing
        SystemReset = 0xFF, // System Real Time - System Reset
    };
    MIDIDevice(USBHost &host)
    {
        init();
    }
    MIDIDevice(USBHost *host)
    {
        init();
    }

    void sendNoteOff(uint8_t note,
                     uint8_t velocity,
                     uint8_t channel,
                     uint8_t cable = 0)
    {
        send(0x80, note, velocity, channel, cable);
    }
    void sendNoteOn(uint8_t note,
                    uint8_t velocity,
                    uint8_t channel,
                    uint8_t cable = 0)
    {
        send(0x90, note, velocity, channel, cable);
    }
    void sendPolyPressure(uint8_t note,
                          uint8_t pressure,
                          uint8_t channel,
                          uint8_t cable = 0)
    {
        send(0xA0, note, pressure, channel, cable);
    }
    void sendAfterTouchPoly(uint8_t note,
                            uint8_t pressure,
                            uint8_t channel,
                            uint8_t cable = 0)
    {
        send(0xA0, note, pressure, channel, cable);
    }
    void sendControlChange(uint8_t control,
                           uint8_t value,
                           uint8_t channel,
                           uint8_t cable = 0)
    {
        send(0xB0, control, value, channel, cable);
    }
    void sendProgramChange(uint8_t program, uint8_t channel, uint8_t cable = 0)
    {
        send(0xC0, program, 0, channel, cable);
    }
    void sendAfterTouch(uint8_t pressure, uint8_t channel, uint8_t cable = 0)
    {
        send(0xD0, pressure, 0, channel, cable);
    }
    void sendPitchBend(int value, uint8_t channel, uint8_t cable = 0)
    {
        if (value < -8192) {
            value = -8192;
        } else if (value > 8191) {
            value = 8191;
        }
        value += 8192;
        send(0xE0, value, value >> 7, channel, cable);
    }
    void sendSysEx(uint32_t length,
                   const uint8_t *data,
                   bool hasTerm = false,
                   uint8_t cable = 0)
    {
        //if (cable >= MIDI_NUM_CABLES) return;
        if (hasTerm) {
            send_sysex_buffer_has_term(data, length, cable);
        } else {
            send_sysex_add_term_bytes(data, length, cable);
        }
    }
    void sendSysExPartial(uint32_t length,
                   const uint8_t *data,
                   bool complete,
                   uint8_t cable = 0)
    {
        //if (cable >= MIDI_NUM_CABLES) return;
        if (complete) {
            send_sysex_buffer_has_term(data, length, cable);
        } else {
            send_sysex_buffer_partial(data, length, cable);
        }
    }
    void sendRealTime(uint8_t type, uint8_t cable = 0)
    {
        switch (type) {
            case 0xF8: // Clock
            case 0xFA: // Start
            case 0xFB: // Continue
            case 0xFC: // Stop
            case 0xFE: // ActiveSensing
            case 0xFF: // SystemReset
                send(type, 0, 0, 0, cable);
                break;
            default: // Invalid Real Time marker
                break;
        }
    }
    void
        sendTimeCodeQuarterFrame(uint8_t type, uint8_t value, uint8_t cable = 0)
    {
        send(0xF1, ((type & 0x07) << 4) | (value & 0x0F), 0, 0, cable);
    }
    void sendSongPosition(uint16_t beats, uint8_t cable = 0)
    {
        send(0xF2, beats, beats >> 7, 0, cable);
    }
    void sendSongSelect(uint8_t song, uint8_t cable = 0)
    {
        send(0xF3, song, 0, 0, cable);
    }
    void sendTuneRequest(uint8_t cable = 0)
    {
        send(0xF6, 0, 0, 0, cable);
    }
    void beginRpn(uint16_t number, uint8_t channel, uint8_t cable = 0)
    {
        sendControlChange(101, number >> 7, channel, cable);
        sendControlChange(100, number, channel, cable);
    }
    void sendRpnValue(uint16_t value, uint8_t channel, uint8_t cable = 0)
    {
        sendControlChange(6, value >> 7, channel, cable);
        sendControlChange(38, value, channel, cable);
    }
    void sendRpnIncrement(uint8_t amount, uint8_t channel, uint8_t cable = 0)
    {
        sendControlChange(96, amount, channel, cable);
    }
    void sendRpnDecrement(uint8_t amount, uint8_t channel, uint8_t cable = 0)
    {
        sendControlChange(97, amount, channel, cable);
    }
    void endRpn(uint8_t channel, uint8_t cable = 0)
    {
        sendControlChange(101, 0x7F, channel, cable);
        sendControlChange(100, 0x7F, channel, cable);
    }
    void beginNrpn(uint16_t number, uint8_t channel, uint8_t cable = 0)
    {
        sendControlChange(99, number >> 7, channel, cable);
        sendControlChange(98, number, channel, cable);
    }
    void sendNrpnValue(uint16_t value, uint8_t channel, uint8_t cable = 0)
    {
        sendControlChange(6, value >> 7, channel, cable);
        sendControlChange(38, value, channel, cable);
    }
    void sendNrpnIncrement(uint8_t amount, uint8_t channel, uint8_t cable = 0)
    {
        sendControlChange(96, amount, channel, cable);
    }
    void sendNrpnDecrement(uint8_t amount, uint8_t channel, uint8_t cable = 0)
    {
        sendControlChange(97, amount, channel, cable);
    }
    void endNrpn(uint8_t channel, uint8_t cable = 0)
    {
        sendControlChange(99, 0x7F, channel, cable);
        sendControlChange(98, 0x7F, channel, cable);
    }
    void send(uint8_t type,
              uint8_t data1,
              uint8_t data2,
              uint8_t channel,
              uint8_t cable = 0)
    {
        //if (cable >= MIDI_NUM_CABLES) return;
        if (type < 0xF0) {
            if (type < 0x80)
                return;
            type &= 0xF0;
            write_packed((type << 8) | (type >> 4) | ((cable & 0x0F) << 4)
                         | (((channel - 1) & 0x0F) << 8)
                         | ((data1 & 0x7F) << 16) | ((data2 & 0x7F) << 24));
        } else if (type >= 0xF8 || type == 0xF6) {
            write_packed((type << 8) | 0x0F | ((cable & 0x0F) << 4));
        } else if (type == 0xF1 || type == 0xF3) {
            write_packed((type << 8) | 0x02 | ((cable & 0x0F) << 4)
                         | ((data1 & 0x7F) << 16));
        } else if (type == 0xF2) {
            write_packed((type << 8) | 0x03 | ((cable & 0x0F) << 4)
                         | ((data1 & 0x7F) << 16) | ((data2 & 0x7F) << 24));
        }
    }
    void send_now(void) __attribute__((always_inline))
    {
    }
    void readNoAction(uint8_t channel = 0);
    bool read(uint8_t channel = 0);
    uint8_t getType(void)
    {
        return msg_type;
    };
    uint8_t getCable(void)
    {
        return msg_cable;
    }
    uint8_t getChannel(void)
    {
        return msg_channel;
    };
    uint8_t getData1(void)
    {
        return msg_data1;
    };
    uint8_t getData2(void)
    {
        return msg_data2;
    };
    uint8_t *getSysExArray(void)
    {
        return msg_sysex;
    }
    uint16_t getSysExArrayLength(void)
    {
        return msg_data2 << 8 | msg_data1;
    }
    void setHandleNoteOff(void (*fptr)(uint8_t channel,
                                       uint8_t note,
                                       uint8_t velocity))
    {
        // type: 0x80  NoteOff
        handleNoteOff = fptr;
    }
    void setHandleNoteOn(void (*fptr)(uint8_t channel,
                                      uint8_t note,
                                      uint8_t velocity))
    {
        // type: 0x90  NoteOn
        handleNoteOn = fptr;
    }
    void setHandleVelocityChange(void (*fptr)(uint8_t channel,
                                              uint8_t note,
                                              uint8_t velocity))
    {
        // type: 0xA0  AfterTouchPoly
        handleVelocityChange = fptr;
    }
    void setHandleAfterTouchPoly(void (*fptr)(uint8_t channel,
                                              uint8_t note,
                                              uint8_t pressure))
    {
        // type: 0xA0  AfterTouchPoly
        handleVelocityChange = fptr;
    }
    void setHandleControlChange(void (*fptr)(uint8_t channel,
                                             uint8_t control,
                                             uint8_t value))
    {
        // type: 0xB0  ControlChange
        handleControlChange = fptr;
    }
    void setHandleProgramChange(void (*fptr)(uint8_t channel, uint8_t program))
    {
        // type: 0xC0  ProgramChange
        handleProgramChange = fptr;
    }
    void setHandleAfterTouch(void (*fptr)(uint8_t channel, uint8_t pressure))
    {
        // type: 0xD0  AfterTouchChannel
        handleAfterTouch = fptr;
    }
    void setHandleAfterTouchChannel(void (*fptr)(uint8_t channel,
                                                 uint8_t pressure))
    {
        // type: 0xD0  AfterTouchChannel
        handleAfterTouch = fptr;
    }
    void setHandlePitchChange(void (*fptr)(uint8_t channel, int pitch))
    {
        // type: 0xE0  PitchBend
        handlePitchChange = fptr;
    }
    void setHandleSysEx(void (*fptr)(uint8_t cable, const uint8_t *data,
                                     uint16_t length,
                                     bool complete))
    {
        // type: 0xF0  SystemExclusive - multiple calls for message bigger than buffer
        handleSysExPartial = (void (*)(uint8_t, const uint8_t *, uint16_t, uint8_t))fptr;
    }
    void setHandleSystemExclusive(void (*fptr)(uint8_t cable, const uint8_t *data,
                                               uint16_t length,
                                               bool complete))
    {
        // type: 0xF0  SystemExclusive - multiple calls for message bigger than buffer
        handleSysExPartial = (void (*)(uint8_t, const uint8_t *, uint16_t, uint8_t))fptr;
    }
    void setHandleSystemExclusive(void (*fptr)(uint8_t *data,
                                               unsigned int size))
    {
        // type: 0xF0  SystemExclusive - single call, message larger than buffer is truncated
        handleSysExComplete = fptr;
    }
    void setHandleTimeCodeQuarterFrame(void (*fptr)(uint8_t data))
    {
        // type: 0xF1  TimeCodeQuarterFrame
        handleTimeCodeQuarterFrame = fptr;
    }
    void setHandleSongPosition(void (*fptr)(uint16_t beats))
    {
        // type: 0xF2  SongPosition
        handleSongPosition = fptr;
    }
    void setHandleSongSelect(void (*fptr)(uint8_t songnumber))
    {
        // type: 0xF3  SongSelect
        handleSongSelect = fptr;
    }
    void setHandleTuneRequest(void (*fptr)(void))
    {
        // type: 0xF6  TuneRequest
        handleTuneRequest = fptr;
    }
    void setHandleClock(void (*fptr)(void))
    {
        // type: 0xF8  Clock
        handleClock = fptr;
    }
    void setHandleStart(void (*fptr)(void))
    {
        // type: 0xFA  Start
        handleStart = fptr;
    }
    void setHandleContinue(void (*fptr)(void))
    {
        // type: 0xFB  Continue
        handleContinue = fptr;
    }
    void setHandleStop(void (*fptr)(void))
    {
        // type: 0xFC  Stop
        handleStop = fptr;
    }
    void setHandleActiveSensing(void (*fptr)(void))
    {
        // type: 0xFE  ActiveSensing
        handleActiveSensing = fptr;
    }
    void setHandleSystemReset(void (*fptr)(void))
    {
        // type: 0xFF  SystemReset
        handleSystemReset = fptr;
    }
    void setHandleRealTimeSystem(void (*fptr)(uint8_t realtimebyte))
    {
        // type: 0xF8-0xFF - if more specific handler not configured
        handleRealTimeSystem = fptr;
    }

    /* host side: the transport. The MIDI layer pushes received USB MIDI
     * packets with hostReceive() (from any thread) and takes the packets
     * the firmware sent with hostTakeTransmitted(). */
    bool hostReceive(uint32_t packet);
    /* owners (when not null): each packet's preset context (MidiOwner.h
     * midiOwnerTag when it was written) */
    size_t hostTakeTransmitted(uint32_t *packets, size_t maxPackets, uint8_t *owners = nullptr);

protected:
    void init();
    void write_packed(uint32_t data);
    void send_sysex_buffer_partial(const uint8_t *data,
                                   uint32_t length,
                                   uint8_t cable);
    void send_sysex_buffer_has_term(const uint8_t *data,
                                    uint32_t length,
                                    uint8_t cable);
    void send_sysex_add_term_bytes(const uint8_t *data,
                                   uint32_t length,
                                   uint8_t cable);
    void sysex_byte(uint8_t b);

private:
    enum { RX_QUEUE_SIZE = 1024 };
    enum { TX_QUEUE_SIZE = 1024 };
    std::mutex queueLock;
    uint32_t rx_queue[RX_QUEUE_SIZE];
    uint16_t rx_head;
    uint16_t rx_tail;
    uint32_t tx_queue[TX_QUEUE_SIZE];
    uint8_t tx_owner[TX_QUEUE_SIZE];
    /* a partial SysEx's bytes not yet a packet (send_sysex_buffer_partial) */
    uint8_t sysex_out[3];
    uint8_t sysex_out_len;
    uint16_t tx_head;
    uint16_t tx_tail;
    uint8_t msg_cable;
    uint8_t msg_channel;
    uint8_t msg_type;
    uint8_t msg_data1;
    uint8_t msg_data2;
    uint8_t msg_sysex[SYSEX_MAX_LEN];
    uint16_t msg_sysex_len;
    void (*handleNoteOff)(uint8_t ch, uint8_t note, uint8_t vel);
    void (*handleNoteOn)(uint8_t ch, uint8_t note, uint8_t vel);
    void (*handleVelocityChange)(uint8_t ch, uint8_t note, uint8_t vel);
    void (*handleControlChange)(uint8_t ch, uint8_t control, uint8_t value);
    void (*handleProgramChange)(uint8_t ch, uint8_t program);
    void (*handleAfterTouch)(uint8_t ch, uint8_t pressure);
    void (*handlePitchChange)(uint8_t ch, int pitch);
    void (*handleSysExPartial)(uint8_t cable,
                               const uint8_t *data,
                               uint16_t length,
                               uint8_t complete);
    void (*handleSysExComplete)(uint8_t *data, unsigned int size);
    void (*handleTimeCodeQuarterFrame)(uint8_t data);
    void (*handleSongPosition)(uint16_t beats);
    void (*handleSongSelect)(uint8_t songnumber);
    void (*handleTuneRequest)(void);
    void (*handleClock)(void);
    void (*handleStart)(void);
    void (*handleContinue)(void);
    void (*handleStop)(void);
    void (*handleActiveSensing)(void);
    void (*handleSystemReset)(void);
    void (*handleRealTimeSystem)(uint8_t rtb);
};

#endif
