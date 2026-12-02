/**
 * @file ValueEvents.cpp
 *
 * @brief See ValueEvents.h.
 */

#include "ValueEvents.h"
#include "Control.h"
#include "ControlValue.h"
#include "MidiOutput.h"
#include "ParameterMap.h"
#include "Preset.h"
#include "App.h"
#include "SysexBlock.h"
#include "ValueText.h"
#include "PresetContexts.h"

#include <stdio.h>
#include <string.h>

ValueEvents valueEvents;

void ValueEvents::setPort(uint8_t newPort)
{
    port = newPort;
}

void ValueEvents::setEnabled(bool shouldBeEnabled)
{
    enabled = shouldBeEnabled;
    if (!enabled) {
        clear();
    }
}

bool ValueEvents::isEnabled(void) const
{
    return (enabled);
}

void ValueEvents::setAllContexts(bool shouldBeAll)
{
    allContexts = shouldBeAll;
}

bool ValueEvents::isAllContexts(void) const
{
    return (allContexts);
}

void ValueEvents::clear(const PresetContext &context)
{
    const uint8_t tag = contextTag(context);

    for (auto &slot : slots) {
        if (slot.context == tag) {
            slot = Slot();
        }
    }
}

void ValueEvents::clear(void)
{
    for (auto &slot : slots) {
        slot = Slot();
    }
}

/* the slot of a value, a free one, or the one longest idle; null when every
 * slot is waiting to send (the change then goes out at once) */
ValueEvents::Slot *ValueEvents::slotFor(uint8_t context,
                                        uint16_t controlId,
                                        uint8_t valueIndex,
                                        uint32_t nowMs)
{
    Slot *free = nullptr;
    Slot *oldest = nullptr;

    for (auto &slot : slots) {
        if (slot.used && slot.context == context && slot.controlId == controlId
            && slot.valueIndex == valueIndex) {
            return (&slot);
        }
        if (!slot.used) {
            if (!free) {
                free = &slot;
            }
        } else if (!slot.pending
                   && (!oldest || (nowMs - slot.lastSent)
                                      > (nowMs - oldest->lastSent))) {
            oldest = &slot;
        }
    }

    Slot *slot = free ? free : oldest;

    if (slot) {
        *slot = Slot();
        slot->used = true;
        slot->context = context;
        slot->controlId = controlId;
        slot->valueIndex = valueIndex;
        /* new: the first change goes out at once */
        slot->lastSent = nowMs - intervalMs;
    }
    return (slot);
}

void ValueEvents::note(PresetContext &owner, LookupEntry *entry, Origin origin, uint32_t nowMs)
{
    if (!enabled || !entry || !owner.preset) {
        return;
    }
    const uint8_t context = contextTag(owner);

    for (ControlValue *value : entry->getDestinations()) {
        const Control *control = value->getControl();

        if (!control) {
            continue;
        }

        /* the value's place in its control, to find it again at send time:
         * a pointer kept until then could outlive its preset */
        uint8_t index = 0;
        bool found = false;

        for (auto &candidate : control->values) {
            if (&candidate == value) {
                found = true;
                break;
            }
            index++;
        }
        if (!found) {
            continue;
        }

        Slot *slot = slotFor(context, control->getId(), index, nowMs);

        if (!slot) {
            send(context, control->getId(), index, origin);
            continue;
        }
        slot->origin = origin;
        if ((nowMs - slot->lastSent) >= intervalMs) {
            slot->lastSent = nowMs;
            slot->pending = false;
            send(context, control->getId(), index, origin);
        } else {
            slot->pending = true;
        }
    }
}

void ValueEvents::flush(uint32_t nowMs)
{
    if (!enabled) {
        return;
    }
    for (auto &slot : slots) {
        if (slot.used && slot.pending && ((nowMs - slot.lastSent) >= intervalMs)) {
            slot.pending = false;
            slot.lastSent = nowMs;
            send(slot.context, slot.controlId, slot.valueIndex, slot.origin);
        }
    }
}

static const char *originName(Origin origin)
{
    switch (origin) {
        case Origin::internal:
            return ("internal");
        case Origin::midi:
            return ("midi");
        case Origin::lua:
            return ("lua");
        case Origin::mods:
            return ("modulation");
        case Origin::file:
            return ("file");
    }
    return ("internal");
}

/* 7E 63 and a JSON document:
 * {"controlId":1,"valueId":"value","value":23,"midiValue":23,"origin":"midi",
 *  "text":"23"} */
void ValueEvents::send(uint8_t context, uint16_t controlId, uint8_t valueIndex, Origin origin)
{
    /* the context as it is now: one that ended has nothing to tell */
    const PresetContext *owner =
        (context > 0) ? presetContexts().find((context - 1) / 12, (context - 1) % 12) : nullptr;

    if (!owner || !owner->preset || !owner->map) {
        return;
    }

    const Preset *preset = owner->preset;
    const Control &control = preset->getControl(controlId);

    if (!control.isValid() || valueIndex >= control.values.size()) {
        return;
    }

    const ControlValue &value = control.values[valueIndex];
    const Message &message = value.message;
    const uint16_t midiValue = owner->map->getValue(message.getDeviceId(),
                                                     message.getType(),
                                                     message.getParameterNumber());
    const bool set = (midiValue != MIDI_VALUE_DO_NOT_SEND);
    char json[256];
    char text[ControlValue::MaxLabelLength + 1];
    char midiText[8] = "null";

    if (set) {
        snprintf(midiText, sizeof(midiText), "%u", midiValue);
    }
    formatValueText(value, midiValue, text, sizeof(text));

    int length = snprintf(json,
                          sizeof(json),
                          "{\"controlId\":%u,\"valueId\":\"%s\",\"value\":%d,"
                          "\"midiValue\":%s,\"origin\":\"%s\",\"text\":",
                          controlId,
                          value.getId(),
                          set ? value.translateMidiValue(midiValue)
                              : value.getDefault(),
                          midiText,
                          originName(origin));

    if (length <= 0 || length >= (int)sizeof(json)
        || !appendJsonString(json, sizeof(json) - 1, text)) {
        return;
    }
    length = strlen(json);
    json[length++] = '}';
    json[length] = '\0';

    uint8_t data[sizeof(json) + 7];

    data[0] = 0xF0;
    data[1] = 0x00;
    data[2] = 0x21;
    data[3] = 0x45;
    data[4] = EVENT_MESSAGE;
    data[5] = VALUE_CHANGE;
    memcpy(&data[6], json, length);
    data[6 + length] = 0xF7;

    /* through a sysex block, as the other events go (sendPotTouchEvent) */
    SysexBlock sysexBlock = SysexBlock(App::get()->sysexPool.openMemoryBlock());
    sysexBlock.writeBytes(data, 7 + length);
    sysexBlock.close();
    /* sent for its context (MidiOwner.h): the host tells them apart */
    MidiOwnerScope sender(context);
    MidiOutput::sendSysEx(MidiInterface::Type::MidiUsbDev, port, sysexBlock);
}
