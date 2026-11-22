// Main.qml - the Qt Quick front end, Q0 (docs/qt-frontend-plan.md): the
// screen alone, scaled with its aspect kept in a resizable window.
import QtQuick
import QtQuick.Window
import Electra

Window {
    id: root
    // the screen at --scale (set from C++ as an initial property)
    property real uiScale: 1.0
    width: 1024 * uiScale
    height: 600 * uiScale
    minimumWidth: 256
    minimumHeight: 150
    visible: true
    color: "#141414"
    title: "Electra One"

    ScreenItem {
        id: screen
        objectName: "screen"
        // the largest 1024:600 rectangle the window holds, centred
        readonly property real fit: Math.min(root.width / 1024, root.height / 600)
        width: 1024 * fit
        height: 600 * fit
        anchors.centerIn: parent
    }
}
