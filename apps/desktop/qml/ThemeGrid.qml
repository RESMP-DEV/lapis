import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Window or thread themes as small swatches. It takes the Settings page it
// sits in for its text size, radius and focus tones.
GridLayout {
    id: grid

    required property var settings

    component PlainLabel: Label { textFormat: Text.PlainText }

    property var choices: []
    property string selected: ""
    property string prefix: "theme-"
    // Thread themes carry background/raised/text/accent; window themes
    // surface/card/text/focusedBorder.
    property bool thread: false
    signal picked(string name)
    columns: Math.max(2, Math.floor(width / 120))
    columnSpacing: 6
    rowSpacing: 6
    Layout.fillWidth: true
    Repeater {
        model: grid.choices
        delegate: Button {
            id: swatch
            required property var modelData
            readonly property bool marked: modelData.name === grid.selected
            objectName: grid.prefix + modelData.name
            Layout.fillWidth: true
            Layout.maximumWidth: 180
            implicitHeight: Math.max(54, settings.uiFont * 4)
            focusPolicy: Qt.TabFocus
            padding: 0
            hoverEnabled: true
            Accessible.name: modelData.label
            onClicked: grid.picked(modelData.name)
            background: Rectangle {
                radius: grid.thread ? 8 : settings.chromeRadius
                color: grid.thread ? swatch.modelData.background
                                   : swatch.hovered ? swatch.modelData.hoveredCard : swatch.modelData.card
                border.width: swatch.marked || swatch.visualFocus ? 2 : 1
                border.color: swatch.marked || swatch.visualFocus ? settings.paletteAccent
                              : swatch.hovered ? settings.paletteMuted
                              : grid.thread ? swatch.modelData.border : swatch.modelData.border
                Rectangle {
                    x: parent.width - width - 8; y: 8
                    width: parent.width * 0.4; height: 8; radius: 4
                    color: grid.thread ? swatch.modelData.raised : swatch.modelData.surface
                }
                Rectangle {
                    x: 8; y: 20
                    width: parent.width * 0.55; height: 3; radius: 1.5
                    color: swatch.modelData.text
                    opacity: 0.85
                }
                Rectangle {
                    x: 8; y: 27
                    width: parent.width * 0.3; height: 3; radius: 1.5
                    color: grid.thread ? swatch.modelData.accent : swatch.modelData.focusedBorder
                }
                PlainLabel {
                    x: 8
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 5
                    width: parent.width - 16
                    text: swatch.modelData.label
                    color: swatch.modelData.text
                    font.pixelSize: Math.max(11, settings.uiFont - 2)
                    elide: Text.ElideRight
                }
            }
        }
    }
}
