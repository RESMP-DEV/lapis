import QtQuick

// A press that clicks, or once it moves a few pixels, drags. One mouse area
// rather than a TapHandler and DragHandler pair, which inside the strip's
// list lost clicks. The agent strip, the sidebar and the bar across the top
// of the window all carry agents with it.
MouseArea {
    id: area

    signal tapped(int modifiers)
    signal dragStarted(point scenePosition)
    signal dragMoved(point scenePosition)
    signal dragEnded()
    property point pressedAt
    property bool dragging: false
    acceptedButtons: Qt.LeftButton
    preventStealing: true
    onPressed: function(mouse) {
        pressedAt = Qt.point(mouse.x, mouse.y)
        dragging = false
    }
    onPositionChanged: function(mouse) {
        const scene = area.mapToItem(null, mouse.x, mouse.y)
        if (!dragging && Math.hypot(mouse.x - pressedAt.x, mouse.y - pressedAt.y) >= 8) {
            dragging = true
            dragStarted(scene)
        }
        if (dragging)
            dragMoved(scene)
    }
    onReleased: function(mouse) {
        if (dragging) {
            dragging = false
            dragEnded()
        } else {
            tapped(mouse.modifiers)
        }
    }
    onCanceled: if (dragging) {
                    dragging = false
                    dragEnded()
                }
}
