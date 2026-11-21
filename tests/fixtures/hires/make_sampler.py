#!/usr/bin/env python3
"""make_sampler.py - writes sampler.epr next to it: one page with one of each
control type and variant the mk1 firmware draws, with values away from zero,
and a group. For the hi-res display's checks (PLAN.md 3.12, phase 9):
the compat presets have only faders, lists and ADSRs.

    tests/fixtures/hires/make_sampler.py
"""
import json
from pathlib import Path

COLOURS = ["F45C51", "529DEC", "03A598", "C44795", "F49500", "FFFFFF"]


def value(id_, default, maximum=127, number=1):
    return {"id": id_, "min": 0, "max": maximum, "defaultValue": default,
            "message": {"deviceId": 1, "type": "cc7", "parameterNumber": number,
                        "min": 0, "max": maximum}}


def main():
    controls = []
    cc = [1]

    def add(kind, name, ids, defaults, slot, **extra):
        row, column = divmod(slot, 6)
        values = []
        for id_, default in zip(ids, defaults):
            values.append(value(id_, default, number=cc[0]))
            cc[0] += 1
        control = {"id": len(controls) + 1, "type": kind, "name": name,
                   "color": COLOURS[len(controls) % len(COLOURS)],
                   "bounds": [20 + 167 * column, 28 + 88 * row, 146, 56],
                   "pageId": 1, "controlSetId": row // 2 + 1, "visible": True,
                   "inputs": [{"potId": 6 * (row % 2) + column + 1, "valueId": ids[0]}],
                   "values": values}
        control.update(extra)
        controls.append(control)

    add("fader", "FADER", ["value"], [90], 0)
    add("fader", "THIN", ["value"], [40], 1, variant="thin")
    add("fader", "DIAL", ["value"], [100], 2, variant="dial")
    add("fader", "VALUE ONLY", ["value"], [64], 3, variant="valueOnly")
    add("fader", "BIPOLAR", ["value"], [30], 4, mode="bipolar")
    add("list", "LIST", ["value"], [1], 5)
    controls[-1]["values"][0]["overlayId"] = 1
    controls[-1]["values"][0]["max"] = 2
    controls[-1]["values"][0]["message"]["max"] = 2
    add("pad", "MOMENTARY", ["value"], [0], 6, mode="momentary")
    add("pad", "TOGGLE ON", ["value"], [0], 7, mode="toggle")
    for k in controls[-2:]:
        v = k["values"][0]
        v["message"].update({"offValue": 0, "onValue": 127})
        v["defaultValue"] = "on" if k["name"] == "TOGGLE ON" else "off"
    add("adsr", "ADSR", ["attack", "decay", "sustain", "release"], [20, 50, 90, 60], 8)
    add("ahdsr", "AHDSR", ["attack", "hold", "decay", "sustain", "release"],
        [20, 30, 50, 80, 60], 9)
    add("adr", "ADR", ["attack", "decay", "release"], [30, 60, 40], 10)
    add("dx7envelope", "DX7 ENV", ["l1", "r1", "l2", "r2", "l3", "r3", "l4", "r4"],
        [99, 80, 70, 60, 50, 40, 0, 50], 11)
    add("vfader", "VFADER", ["value"], [80], 12)
    controls[-1]["bounds"][3] = 140
    add("xypad", "XY PAD", ["x", "y"], [40, 90], 13)
    controls[-1]["bounds"][3] = 140
    add("fader", "DIAL 2", ["value"], [20], 14, variant="dial")
    add("pad", "CHECKBOX", ["value"], [0], 15, mode="toggle", variant="checkbox")
    v = controls[-1]["values"][0]
    v["message"].update({"offValue": 0, "onValue": 127})
    v["defaultValue"] = "on"

    preset = {
        "version": 2, "name": "HIRES SAMPLER", "projectId": "hires-sampler",
        "pages": [{"id": 1, "name": "SAMPLER", "defaultControlSetId": 1}],
        "devices": [{"id": 1, "name": "GENERIC", "port": 1, "channel": 1}],
        "overlays": [{"id": 1, "items": [{"value": 0, "label": "SINE"},
                                         {"value": 1, "label": "SQUARE"},
                                         {"value": 2, "label": "SAW"}]}],
        "groups": [{"id": 1, "pageId": 1, "bounds": [14, 362, 993, 180], "name": "A GROUP",
                    "color": "FFFFFF"}],
        "controls": controls,
    }
    out = Path(__file__).with_name("sampler.epr")
    out.write_text(json.dumps(preset, indent=1) + "\n")
    print(out)


if __name__ == "__main__":
    main()
