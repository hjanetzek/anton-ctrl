// HwButton.qml - one of the 6 buttons beside the screen: pressed while the
// mouse holds it; drawn pressed while the firmware sees it down.
import QtQuick
import Electra

Item {
    id: buttonItem
    // a hardware button (0-5), or a compact panel's row button (row 0-5)
    property int button: -1
    property int row: -1
    // the active row's (set's) button, with --rows button
    property bool lit: false
    property bool held: false
    readonly property bool down: button >= 0 ? (PanelBackend.buttons & (1 << button)) !== 0
                                             : held
    width: 80
    height: 56

    Rectangle {
        anchors.fill: parent
        color: buttonItem.down ? "#d0d0d0" : buttonItem.lit ? "#30a0ff" : "#3a3a3e"
    }
    Rectangle {
        anchors.fill: parent
        anchors.margins: 3
        color: buttonItem.down ? "#f0f0f0" : buttonItem.lit ? "#1d4f7a" : "#2a2a2e"
    }
    // a row button's number
    Text {
        visible: buttonItem.row >= 0
        anchors.centerIn: parent
        text: buttonItem.row + 1
        color: buttonItem.lit ? "#ffffff" : "#8a8a90"
        font.pixelSize: 18
        font.bold: true
    }
    MouseArea {
        anchors.fill: parent
        function press(down) {
            if (buttonItem.row >= 0) {
                buttonItem.held = down
                PanelBackend.rowPress(buttonItem.row, down)
            } else {
                PanelBackend.buttonPress(buttonItem.button, down)
            }
        }
        onPressed: press(true)
        onReleased: press(false)
        onCanceled: press(false)
    }
}
