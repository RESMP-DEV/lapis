import QtQuick

// What the agent is doing, as a small shape in a colour. The window maps a
// status to its shape and tone (statusShape, statusTone), so no state
// depends on colour alone. The title line over the stage, the agent strip,
// the sidebar and the bar across the top of the window draw the same mark.
Item {
    id: mark

    // The window that maps a status to its shape and tone.
    required property var windowController

    required property string kind
    // Drawn this many pixels across; it grows with the text beside it.
    property int size: 8
    readonly property string shape: mark.windowController.statusShape(kind)
    // Status marks live in the chrome beside the stage (sidebar, strip).
    readonly property color tone: mark.windowController.statusTone(kind, mark.windowController.chrome)
    readonly property real stroke: Math.max(1.5, size / 6)

    implicitWidth: size
    implicitHeight: size
    Rectangle {
        anchors.centerIn: parent
        visible: mark.shape === "dot" || mark.shape === "ring" || mark.shape === "square"
                 || mark.shape === "box"
        width: mark.size
        height: mark.size
        radius: mark.shape === "dot" || mark.shape === "ring" ? mark.size / 2 : 0
        antialiasing: true
        color: mark.shape === "dot" || mark.shape === "square" ? mark.tone : "transparent"
        border.width: mark.shape === "ring" || mark.shape === "box" ? mark.stroke : 0
        border.color: mark.tone
        ColorEase on color {}
        ColorEase on border.color {}
    }
    Rectangle {
        anchors.centerIn: parent
        visible: mark.shape === "diamond"
        width: Math.round(mark.size * 0.82)
        height: width
        rotation: 45
        antialiasing: true
        color: mark.tone
        ColorEase on color {}
    }
    Rectangle {
        anchors.centerIn: parent
        visible: mark.shape === "dash"
        width: mark.size
        height: Math.max(2, Math.round(mark.stroke))
        color: mark.tone
        ColorEase on color {}
    }

    // The one eased colour change, as the window and the sidebar have it.
    component ColorEase: Behavior {
        enabled: mark.windowController.colorMotion
        ColorAnimation { duration: mark.windowController.colorDuration; easing.type: Easing.OutCubic }
    }
}
