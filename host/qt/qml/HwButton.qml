// HwButton.qml - one of the 6 buttons beside the screen: pressed while the
// mouse holds it; drawn pressed while the firmware sees it down.
import QtQuick
import Electra

Item {
    id: buttonItem
    property int button: 0
    readonly property bool down: (PanelBackend.buttons & (1 << button)) !== 0
    width: 80
    height: 56

    Rectangle {
        anchors.fill: parent
        color: buttonItem.down ? "#d0d0d0" : "#3a3a3e"
    }
    Rectangle {
        anchors.fill: parent
        anchors.margins: 3
        color: buttonItem.down ? "#f0f0f0" : "#2a2a2e"
    }
    MouseArea {
        anchors.fill: parent
        onPressed: PanelBackend.buttonPress(buttonItem.button, true)
        onReleased: PanelBackend.buttonPress(buttonItem.button, false)
        onCanceled: PanelBackend.buttonPress(buttonItem.button, false)
    }
}
