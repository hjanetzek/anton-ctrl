// Knob.qml - one of the 12 knobs: a dark cap with a pointer at the
// decoder's angle, a blue ring while touched, a dot under the selected one.
// Pressed = knob touch; dragging up turns it clockwise, a step per 4 pixels
// (Shift: fine); the wheel turns it.
import QtQuick
import Electra

Item {
    id: knobItem
    property int knob: 0
    // the firmware pot it shows (the compact panel: of the active row)
    property int pot: knob
    property real centreX: 0
    property real centreY: 0
    property var wheelTarget
    readonly property int radius: 34
    readonly property bool touched: (PanelBackend.knobTouched & (1 << pot)) !== 0

    x: centreX - radius - 6
    y: centreY - radius - 6
    width: (radius + 6) * 2
    height: (radius + 6) * 2

    Rectangle {
        anchors.centerIn: parent
        width: knobItem.radius * 2; height: width; radius: width / 2
        color: "#3a3a3e"
    }
    Rectangle {
        anchors.centerIn: parent
        width: (knobItem.radius - 6) * 2; height: width; radius: width / 2
        color: "#2a2a2e"
    }
    // the pointer, from the centre outwards
    Item {
        anchors.centerIn: parent
        width: 0; height: 0
        rotation: PanelBackend.knobAngles[knobItem.pot]
        Rectangle {
            x: -2; y: -(knobItem.radius - 8)
            width: 4; height: knobItem.radius - 8; radius: 2
            color: "#e8e8e8"
        }
    }
    Rectangle {
        visible: knobItem.touched
        anchors.centerIn: parent
        width: (knobItem.radius + 5) * 2; height: width; radius: width / 2
        color: "transparent"
        border.color: "#30a0ff"
        border.width: 3
    }
    Rectangle {
        visible: PanelBackend.selectedKnob === knobItem.knob
        x: parent.width / 2 - 3
        y: parent.height / 2 + knobItem.radius + 12 - 3
        width: 6; height: 6; radius: 3
        color: "#e8e8e8"
    }

    MouseArea {
        anchors.fill: parent
        property real lastY: 0
        onPressed: (mouse) => {
            lastY = mouse.y
            PanelBackend.knobPress(knobItem.knob)
        }
        onPositionChanged: (mouse) => {
            const steps = Math.trunc((lastY - mouse.y) / 4)
            if (steps !== 0) {
                const fine = (mouse.modifiers & Qt.ShiftModifier) !== 0
                PanelBackend.knobTurn(knobItem.knob, steps * PanelBackend.step(fine) / 4, false)
                lastY -= steps * 4
            }
        }
        onReleased: PanelBackend.knobRelease(knobItem.knob)
        onCanceled: PanelBackend.knobRelease(knobItem.knob)
        onWheel: (wheel) => knobItem.wheelTarget.add(knobItem.knob, wheel)
    }
}
