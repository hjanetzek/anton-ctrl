// Main.qml - the Qt Quick front end (docs/qt-frontend-plan.md, Q1): the
// panel at its logical size - the screen, 12 knobs in two rows under it, 6
// buttons at its sides (1304 x 870, as the SDL window, host/linux/window.cpp,
// lays it out), or the compact panel (--panel compact, 1304 x 790): one row
// of 6 encoders, 6 row buttons on the left beside the screen rows of the
// mk2's 6 x 6 grid, the 3 right buttons. Scaled with its aspect kept into
// a resizable window; input in the panel's logical pixels, whatever the
// window's size and pixel ratio. The active row may be marked beside the
// screen and its button lit (--rows marker|button).
import QtQuick
import QtQuick.Window
import Electra

Window {
    id: root
    // the panel at --scale (set from C++ as an initial property)
    property real uiScale: 1.0
    width: 1304 * uiScale
    height: panel.height * uiScale
    minimumWidth: 326
    minimumHeight: 218
    visible: true
    color: "#000000"
    title: "Electra One mk1"

    Item {
        id: panel
        objectName: "panel"
        width: 1304
        height: PanelBackend.compact ? 790 : 870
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

        // the active row: a bar on the bezel beside it, and a thin frame
        // over the screen (the normal panel: the set's two rows). The mk2
        // grid's rows are 90 high from 6 below the 25 pixels of the status
        // line.
        Item {
            id: rowMark
            visible: PanelBackend.rowMarker
            readonly property int firstRow: PanelBackend.compact ? PanelBackend.activeRow
                                                                 : PanelBackend.activeSet * 2
            readonly property int rowCount: PanelBackend.compact ? 1 : 2
            readonly property real bandTop: 40 + 25 + 6 + 90 * firstRow
            Rectangle {
                objectName: "rowMarker"
                x: 118; y: rowMark.bandTop + 3
                width: 12; height: 90 * rowMark.rowCount - 10
                radius: 3
                color: "#30a0ff"
            }
            Rectangle {
                x: 140; y: rowMark.bandTop
                width: 1024; height: 90 * rowMark.rowCount - 4
                color: "transparent"
                border.color: "#30a0ff"
                border.width: 1
                opacity: 0.55
            }
        }

        Repeater {
            model: PanelBackend.compact ? 6 : 12
            Knob {
                required property int index
                knob: index
                // as window.cpp's knobCentre(); the compact panel's single
                // row shows the pots of the active row
                pot: PanelBackend.compact ? (PanelBackend.activeRow % 2) * 6 + index : index
                centreX: 140 + (index % 6 + 0.5) * 1024 / 6
                centreY: 40 + 600 + 60 + Math.floor(index / 6) * 100
                wheelTarget: wheelClicks
            }
        }

        // the buttons: the normal panel's 6 (0-2 left, 3-5 right, top to
        // bottom, as window.cpp's buttonRect()); the compact panel's 3 right
        // ones and 6 row buttons beside the screen rows
        Repeater {
            model: 6
            HwButton {
                required property int index
                button: index
                visible: !PanelBackend.compact || index >= 3
                lit: PanelBackend.rowButton && !PanelBackend.compact
                     && index === PanelBackend.activeSet
                x: index < 3 ? (140 - 80) / 2 : 140 + 1024 + (140 - 80) / 2
                y: 40 + 60 + (index % 3) * Math.floor((600 - 120 - 56) / 2)
            }
        }
        Repeater {
            model: PanelBackend.compact ? 6 : 0
            HwButton {
                required property int index
                row: index
                lit: PanelBackend.rowButton && index === PanelBackend.activeRow
                x: (140 - 80) / 2 - 8
                y: 40 + 25 + 6 + 90 * index + (90 - 56) / 2
            }
        }
    }
}
