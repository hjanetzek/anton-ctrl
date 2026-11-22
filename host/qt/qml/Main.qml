// Main.qml - the Qt Quick front end (docs/qt-frontend-plan.md, Q1): the
// panel at its logical 1304 x 870 - the screen, 12 knobs in two rows under
// it, 6 buttons at its sides - scaled with its aspect kept into a resizable
// window, as the SDL window (host/linux/window.cpp) lays it out. Input in
// the panel's logical pixels, whatever the window's size and pixel ratio.
import QtQuick
import QtQuick.Window
import Electra

Window {
    id: root
    // the panel at --scale (set from C++ as an initial property)
    property real uiScale: 1.0
    width: 1304 * uiScale
    height: 870 * uiScale
    minimumWidth: 326
    minimumHeight: 218
    visible: true
    color: "#000000"
    title: "Electra One mk1"

    Item {
        id: panel
        objectName: "panel"
        width: 1304
        height: 870
        // the largest scale the window holds, centred
        readonly property real fit: Math.min(root.width / width, root.height / height)
        transformOrigin: Item.TopLeft
        scale: fit
        x: (root.width - width * fit) / 2
        y: (root.height - height * fit) / 2
        focus: true

        Keys.onPressed: (event) => {
            event.accepted = PanelBackend.key(event.key, event.modifiers, true, event.isAutoRepeat)
        }
        Keys.onReleased: (event) => {
            event.accepted = PanelBackend.key(event.key, event.modifiers, false, event.isAutoRepeat)
        }

        Rectangle {
            anchors.fill: parent
            color: "#1c1c1e"
        }

        // the wheel anywhere else turns the selected knob
        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            onWheel: (event) => wheelClicks.add(-1, event)
        }

        QtObject {
            id: wheelClicks
            // eighths of a click left over (touchpads send fractions)
            property real rest: 0
            function add(knob, event) {
                const delta = event.angleDelta.y !== 0 ? event.angleDelta.y : event.angleDelta.x
                const fine = (event.modifiers & Qt.ShiftModifier) !== 0
                rest += delta / 120
                const clicks = rest > 0 ? Math.floor(rest) : Math.ceil(rest)
                rest -= clicks
                if (clicks !== 0)
                    PanelBackend.wheel(knob, clicks, fine)
            }
        }

        // the screen, with a bezel
        Rectangle {
            x: 136; y: 36; width: 1032; height: 608
            color: "#050505"
        }
        ScreenItem {
            id: screen
            objectName: "screen"
            x: 140; y: 40; width: 1024; height: 600
        }
        // where the finger is
        Rectangle {
            visible: PanelBackend.touching
            x: 140 + PanelBackend.touchX - 12
            y: 40 + PanelBackend.touchY - 12
            width: 24; height: 24; radius: 12
            color: "transparent"
            border.color: "#ffd000"
            border.width: 2
        }

        Repeater {
            model: 12
            Knob {
                required property int index
                knob: index
                // as window.cpp's knobCentre()
                centreX: 140 + (index % 6 + 0.5) * 1024 / 6
                centreY: 40 + 600 + 60 + Math.floor(index / 6) * 100
                wheelTarget: wheelClicks
            }
        }

        Repeater {
            model: 6
            HwButton {
                required property int index
                button: index
                // as window.cpp's buttonRect(): 0-2 left, 3-5 right, top to bottom
                x: index < 3 ? (140 - 80) / 2 : 140 + 1024 + (140 - 80) / 2
                y: 40 + 60 + (index % 3) * Math.floor((600 - 120 - 56) / 2)
            }
        }
    }
}
