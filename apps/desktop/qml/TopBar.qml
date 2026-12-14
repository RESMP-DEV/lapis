import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The category navigation as a bar across the top of the window: what the
// sidebar lists down the window's left edge, laid out along one row, each
// category's name then its agents, groups in the sidebar's order. The row
// scrolls along its length when it is longer than the window. The window
// owns the geometry around it and the workspace state; this component
// receives every value it shows and the window it calls, as the sidebar does.
Rectangle {
    id: root
    objectName: "topBar"

    required property var windowController
    required property var workspaceModel
    required property var appController
    // The window's menus for an agent and for a category, under a right click.
    required property var agentMenu
    required property var categoryMenu
    required property var chrome
    required property int chromeRadius
    required property bool colorMotion
    required property int colorDuration
    required property string monoFamily
    required property int tabHeight
    required property int sidebarFont
    required property int sidebarReadout
    required property int sidebarInset
    required property int statusMarkSize
    required property real sidebarReveal
    required property bool interactionArmed
    // The groups the bar shows: every category with its agents, or, with the
    // needs-you filter on, only the agents waiting on you.
    required property var shownGroups
    required property var emptyGroup
    // The pending requests across every agent, counted by the model.
    required property int needsYouCount
    required property bool waitingOnly
    required property var draggedAgents
    required property string dragSource
    required property string draggedCategory
    required property string activeCategoryId
    required property var focusedAgent

    // The room above and below the row's controls, inside the bar.
    readonly property int pad: Math.round(sidebarInset * 0.6)
    // The widest an agent's title gets before it gives way with an ellipsis:
    // about thirty characters, growing with the text.
    readonly property int titleRoom: Math.round(sidebarFont * 15)

    function revealActive() { row.revealActive() }
    // The agent on the stage is in view from the start, and stays in view as
    // the window narrows or widens.
    Component.onCompleted: revealActive()
    onWidthChanged: revealActive()

    component PlainText: Text { textFormat: Text.PlainText }
    component ColorEase: Behavior {
        enabled: root.colorMotion
        ColorAnimation { duration: root.colorDuration; easing.type: Easing.OutCubic }
    }

    // A quiet action button: its name, and the shortcut that does it, as a readout.
    component ActionButton: Button {
        id: control

        property string hint: ""

        focusPolicy: Qt.NoFocus
        hoverEnabled: true
        padding: 0
        implicitHeight: root.tabHeight

        background: Rectangle {
            radius: root.chromeRadius
            color: control.down ? root.chrome.press :
                   control.hovered ? root.chrome.hover : root.chrome.card
            border.width: 1
            border.color: root.chrome.border
            ColorEase on color {}
        }
        contentItem: Item {
            implicitWidth: controlRow.implicitWidth + 2 * root.pad
            implicitHeight: root.tabHeight
            RowLayout {
                id: controlRow
                anchors.fill: parent
                anchors.leftMargin: root.pad
                anchors.rightMargin: root.pad
                spacing: 8
                PlainText {
                    text: control.text
                    color: control.enabled ? root.chrome.text : root.chrome.muted
                    font.pixelSize: root.sidebarFont
                    Layout.alignment: Qt.AlignVCenter
                }
                PlainText {
                    visible: control.hint.length > 0
                    text: control.hint
                    color: root.chrome.muted
                    font.family: root.monoFamily
                    font.pixelSize: root.sidebarReadout
                    Layout.alignment: Qt.AlignVCenter
                }
            }
        }
    }

    // Beside a thread the bar is the thread theme's recessed tone, as the
    // sidebar is.
    color: root.chrome.panel
    border.color: root.chrome.panelEdge
    border.width: 1
    radius: root.chromeRadius
    clip: true
    opacity: root.sidebarReveal

    Flickable {
        id: row
        objectName: "topBarRow"
        // The row of controls between the bar's edge and its padding.
        anchors.fill: parent
        anchors.leftMargin: 1
        anchors.rightMargin: 1
        anchors.topMargin: root.pad
        anchors.bottomMargin: root.pad
        contentWidth: content.implicitWidth + 2 * root.pad
        contentHeight: height
        flickableDirection: Flickable.HorizontalFlick
        boundsBehavior: Flickable.StopAtBounds

        // Scroll just enough to show `item`; never animated.
        function reveal(item) {
            if (!item || width <= 0)
                return
            const left = item.mapToItem(content, 0, 0).x + root.pad
            const limit = Math.max(0, contentWidth - width)
            if (left < contentX)
                contentX = Math.max(0, left - 8)
            else if (left + item.width > contentX + width)
                contentX = Math.min(limit, left + item.width - width + 8)
        }
        function revealActive() {
            Qt.callLater(() => {
                const index = root.windowController.shownCategoryIndex(root.workspaceModel.activeCategoryId)
                const group = groups.itemAt(index)
                if (group)
                    row.reveal(group.focusedChip() || group)
            })
        }

        // A mouse wheel scrolls the row along its length, as a trackpad's
        // sideways swipe does.
        WheelHandler {
            target: null
            enabled: row.contentWidth > row.width
            onWheel: function(event) {
                const delta = Math.abs(event.angleDelta.x) > Math.abs(event.angleDelta.y)
                            ? event.angleDelta.x : event.angleDelta.y
                row.contentX = Math.max(0, Math.min(row.contentWidth - row.width,
                                                    row.contentX - delta * 0.5))
            }
        }

        Row {
            id: content
            x: root.pad
            height: row.height
            spacing: 8

            // The needs-you badge: the pending requests across every agent,
            // counted by the model. It narrows the bar to the agents waiting
            // on you; it never answers a request.
            Button {
                id: needsYouButton
                objectName: "topBarNeedsYou"
                height: root.tabHeight
                padding: 0
                focusPolicy: Qt.NoFocus
                hoverEnabled: true
                enabled: root.interactionArmed && root.needsYouCount > 0
                onClicked: root.windowController.toggleWaitingOnly()
                Accessible.name: root.needsYouCount > 0
                    ? qsTr("%1 pending requests. Show only the agents waiting on you.").arg(root.needsYouCount)
                    : qsTr("Nothing needs you")
                ToolTip.visible: hovered
                ToolTip.delay: 600
                ToolTip.text: root.waitingOnly ? qsTr("Show every agent")
                                               : qsTr("Show only the agents waiting on you")
                background: Rectangle {
                    radius: root.chromeRadius
                    color: root.waitingOnly ? Qt.alpha(root.chrome.attention, 0.16) :
                           needsYouButton.hovered ? root.chrome.hover : "transparent"
                    border.width: root.waitingOnly ? 1 : 0
                    border.color: root.chrome.attention
                    ColorEase on color {}
                }
                contentItem: Item {
                    implicitWidth: badge.implicitWidth + 2 * root.pad
                    implicitHeight: root.tabHeight
                    RowLayout {
                        id: badge
                        anchors.fill: parent
                        anchors.leftMargin: root.pad - 2
                        anchors.rightMargin: root.pad - 2
                        spacing: 8
                        // The request diamond, in the attention colour.
                        Rectangle {
                            objectName: "topBarNeedsYouMark"
                            visible: root.needsYouCount > 0
                            width: Math.max(7, Math.round(root.sidebarFont * 0.5))
                            height: width
                            rotation: 45
                            color: root.chrome.attention
                            Layout.alignment: Qt.AlignVCenter
                        }
                        PlainText {
                            objectName: "topBarNeedsYouCount"
                            visible: root.needsYouCount > 0
                            text: root.needsYouCount
                            color: root.chrome.attention
                            font.family: root.monoFamily
                            font.pixelSize: root.sidebarReadout
                            Layout.alignment: Qt.AlignVCenter
                        }
                        PlainText {
                            objectName: "topBarNeedsYouLabel"
                            text: root.needsYouCount > 0 ? qsTr("Needs you") : qsTr("Nothing needs you")
                            color: root.needsYouCount > 0 ? root.chrome.text : root.chrome.muted
                            font.pixelSize: root.sidebarFont
                            Layout.alignment: Qt.AlignVCenter
                        }
                    }
                }
            }

            // The two actions the palette would otherwise hold: a new agent
            // and the command palette itself.
            ActionButton {
                objectName: "topBarNewAgentButton"
                text: qsTr("New agent")
                hint: root.windowController.shortcutText("newAgent")
                enabled: root.interactionArmed
                onClicked: root.windowController.openNewAgentDialog()
            }
            ActionButton {
                objectName: "topBarCommandsButton"
                text: qsTr("Commands")
                hint: root.windowController.shortcutText("openCommands")
                enabled: root.interactionArmed
                onClicked: root.windowController.openCommandsDialog()
            }

            // Every category as a colour-coded group: its name, then its
            // agents in order.
            Repeater {
                id: groups
                model: root.shownGroups.length
                delegate: Item {
                    id: group

                    required property int index
                    readonly property var modelData: root.shownGroups[group.index] ?? root.emptyGroup
                    readonly property var agents: modelData.agents
                    readonly property var titleAgents: modelData.allAgents ?? modelData.agents
                    readonly property bool active: modelData.id === root.workspaceModel.activeCategoryId
                    readonly property color hue: root.windowController.categoryTone(modelData.color, root.chrome)
                    readonly property color quietHue: root.windowController.categoryQuietTone(modelData.color, root.chrome)
                    width: run.implicitWidth
                    height: root.tabHeight

                    function focusedChip() {
                        for (let i = 0; i < chips.count; ++i) {
                            const chip = chips.itemAt(i)
                            if (chip && chip.marked)
                                return chip
                        }
                        return null
                    }

                    // A thin line in the group's colour runs under its agents;
                    // the agent on the stage lights its own stretch of it.
                    Rectangle {
                        objectName: "topGroupLine"
                        anchors.bottom: parent.bottom
                        x: categoryButton.width + run.spacing
                        width: Math.max(0, run.implicitWidth - x)
                        height: 2
                        color: Qt.alpha(group.hue, group.active ? 0.55 : 0.38)
                        ColorEase on color {}
                    }

                    Row {
                        id: run
                        anchors.left: parent.left
                        height: parent.height
                        spacing: 2

                        // Categories are group labels: the name in the group's
                        // colour, the shown group's in full strength and bold with
                        // a leading edge in that colour. No resting fill. The
                        // tooltip gives the Command-1 to 9 shortcut that recalls it.
                        Button {
                            id: categoryButton
                            objectName: "topCategory_" + group.modelData.id
                            readonly property bool marked: group.active
                            readonly property string recall: root.windowController.categoryRecall(group.index)
                            height: root.tabHeight
                            padding: 0
                            focusPolicy: Qt.NoFocus
                            hoverEnabled: true
                            enabled: root.interactionArmed
                            onClicked: root.workspaceModel.selectCategory(group.modelData.id)
                            Accessible.name: group.modelData.name
                            ToolTip.visible: hovered && recall.length > 0
                            ToolTip.delay: 600
                            ToolTip.text: root.windowController.shortcutText("category" + (group.index + 1))

                            background: Rectangle {
                                radius: root.chromeRadius
                                color: categoryDrop.containsDrag && categoryDrop.acceptsAgents ?
                                           Qt.alpha(root.chrome.accent, 0.18) :
                                       categoryButton.hovered && !categoryButton.marked ? root.chrome.hover :
                                                                                       root.chrome.panel
                                border.width: categoryDrop.containsDrag && categoryDrop.acceptsAgents ? 1 : 0
                                border.color: root.chrome.accent
                                ColorEase on color {}
                                Rectangle {
                                    objectName: "topCategoryMarker"
                                    x: 0
                                    width: 2
                                    height: parent.height - 10
                                    anchors.verticalCenter: parent.verticalCenter
                                    // Transparent in the hue's own colour, so the
                                    // fade never passes through black.
                                    color: categoryButton.marked ? group.hue : Qt.alpha(group.hue, 0)
                                    ColorEase on color {}
                                }
                            }
                            contentItem: Item {
                                implicitWidth: categoryName.implicitWidth + 2 * root.pad
                                implicitHeight: root.tabHeight
                                PlainText {
                                    id: categoryName
                                    objectName: "topCategoryName_" + group.modelData.id
                                    anchors.fill: parent
                                    anchors.leftMargin: root.pad
                                    anchors.rightMargin: root.pad
                                    text: group.modelData.name
                                    color: categoryButton.marked || categoryButton.hovered ? group.hue : group.quietHue
                                    font.pixelSize: root.sidebarFont
                                    font.weight: categoryButton.marked ? Font.DemiBold : Font.Medium
                                    elide: Text.ElideRight
                                    verticalAlignment: Text.AlignVCenter
                                    ColorEase on color {}
                                }
                            }

                            TapHandler {
                                acceptedButtons: Qt.RightButton
                                enabled: root.interactionArmed
                                onTapped: {
                                    root.workspaceModel.selectCategory(group.modelData.id)
                                    root.windowController.popupAt(root.categoryMenu, categoryButton)
                                }
                            }
                            // Drag a category along the bar to reorder it.
                            DragHandler {
                                target: null
                                enabled: root.interactionArmed
                                yAxis.enabled: false
                                onActiveChanged: active ?
                                    root.windowController.beginCategoryDrag(group.modelData.id, group.modelData.name,
                                                                             centroid.scenePosition) :
                                    root.windowController.endDrag()
                                onCentroidChanged: if (active)
                                                       root.windowController.moveDragGhost(centroid.scenePosition)
                            }
                            // Agents dropped here move to this category; a category
                            // dropped here goes before or after this one.
                            DropArea {
                                id: categoryDrop
                                anchors.fill: parent
                                keys: ["lapis-agents", "lapis-category"]
                                readonly property bool acceptsAgents: root.draggedAgents.some(
                                    id => root.windowController.agentCategory(id) !== group.modelData.id)
                                property bool after: false
                                onPositionChanged: function(drag) { after = drag.x > width / 2 }
                                onDropped: function(drop) {
                                    const category = group.modelData.id
                                    if (root.draggedCategory.length > 0) {
                                        const at = group.index + (after ? 1 : 0)
                                        root.windowController.queueDrop(() => root.windowController.dropCategory(at))
                                    } else {
                                        root.windowController.queueDrop(() => root.windowController.dropOnCategory(category))
                                    }
                                    drop.accept()
                                }
                            }
                            Rectangle {
                                objectName: "topCategoryDropMarker"
                                visible: categoryDrop.containsDrag && !categoryDrop.acceptsAgents
                                         && root.draggedCategory !== group.modelData.id
                                y: 4
                                height: parent.height - 8
                                width: 2
                                x: categoryDrop.after ? parent.width - 1 : -1
                                color: root.chrome.accent
                            }
                        }

                        // The category's agents in order. The agent on the stage
                        // lights its line and takes a faint fill of the group's colour.
                        Repeater {
                            id: chips
                            model: group.agents.length
                            delegate: Item {
                                id: chip

                                required property int index
                                readonly property var agent: group.agents[chip.index] ?? null
                                readonly property string agentId: agent ? agent.agentId : ""
                                readonly property bool marked: agent !== null && root.focusedAgent !== null
                                                                       && root.focusedAgent.agentId === agentId
                                readonly property bool picked: agentId.length > 0 && root.windowController.isAgentSelected(agentId)
                                readonly property string title: agent ? root.windowController.agentTabTitle(agent, group.titleAgents) : ""
                                objectName: "topAgent_" + agentId
                                // As wide as its title, up to the room a title gets.
                                width: Math.min(chipRow.implicitWidth + 2 * root.sidebarInset,
                                                root.titleRoom + 2 * root.sidebarInset + 2 * root.statusMarkSize + 16)
                                height: root.tabHeight
                                opacity: root.dragSource === "topbar" && root.draggedAgents.indexOf(chip.agentId) >= 0 ? 0.45 : 1
                                Accessible.role: Accessible.Button
                                Accessible.name: agent ? chip.title + ", " + agent.statusLabel : ""
                                Accessible.onPressAction: {
                                    if (root.interactionArmed && root.workspaceModel.selectAgent(chip.agentId))
                                        root.appController.deferTerminalFocus()
                                }

                                Rectangle {
                                    objectName: "topAgentFill_" + chip.agentId
                                    anchors.fill: parent
                                    radius: root.chromeRadius
                                    // At rest, the hover tone at no strength, so an
                                    // eased change never dips through black.
                                    color: chip.marked ? Qt.alpha(group.hue, 0.16) :
                                           chipPress.pressed ? root.chrome.press :
                                           chipHover.hovered ? root.chrome.hover :
                                           chip.picked ? Qt.alpha(root.chrome.accent, 0.08) :
                                                         Qt.alpha(root.chrome.hover, 0)
                                    ColorEase on color {}
                                }
                                Rectangle {
                                    objectName: "topAgentEdge_" + chip.agentId
                                    anchors.bottom: parent.bottom
                                    width: parent.width
                                    height: 2
                                    color: chip.marked ? group.hue : Qt.alpha(group.hue, 0)
                                    ColorEase on color {}
                                }
                                RowLayout {
                                    id: chipRow
                                    anchors.fill: parent
                                    anchors.leftMargin: root.sidebarInset
                                    anchors.rightMargin: root.sidebarInset
                                    spacing: 10
                                    // The title, then the marks: what the agent is doing
                                    // (a working dot, an idle ring, an opening box, a diamond
                                    // waiting on an answer, a lost connection, an ended agent),
                                    // then whether its turn is unseen.
                                    PlainText {
                                        id: chipTitle
                                        objectName: "topAgentTitle_" + chip.agentId
                                        text: chip.title
                                        color: chip.marked || chipHover.hovered || group.active ? root.chrome.text : root.chrome.muted
                                        font.pixelSize: root.sidebarFont
                                        font.weight: chip.marked ? Font.DemiBold : Font.Normal
                                        elide: Text.ElideRight
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        verticalAlignment: Text.AlignVCenter
                                        ColorEase on color {}
                                    }
                                    StatusMark {
                                        objectName: "topAgentStatus_" + chip.agentId
                                        windowController: root.windowController
                                        kind: chip.agent ? chip.agent.statusKind : "unknown"
                                        size: root.statusMarkSize
                                        Layout.preferredWidth: size
                                        Layout.preferredHeight: size
                                        Layout.alignment: Qt.AlignVCenter
                                    }
                                    // A confirmed finished turn not yet looked at (never
                                    // quiet output). It says the turn is unseen; the mark
                                    // beside it says what the agent is doing.
                                    Rectangle {
                                        objectName: "topAgentDot_" + chip.agentId
                                        visible: chip.agent !== null && chip.agent.dotVisible
                                        width: 7
                                        height: 7
                                        radius: width / 2
                                        color: root.chrome.accent
                                        Layout.preferredWidth: width
                                        Layout.preferredHeight: height
                                        Layout.alignment: Qt.AlignVCenter
                                    }
                                }
                                HoverHandler { id: chipHover }
                                ToolTip.visible: chipHover.hovered && chipTitle.truncated && !chipPress.dragging
                                ToolTip.delay: 600
                                ToolTip.text: chip.title
                                // A click shows the agent (Command- and Shift-click pick
                                // several, as on the sidebar and the strip); a drag carries
                                // it to a category, the + or the strip.
                                DragOrClick {
                                    id: chipPress
                                    objectName: "topAgentPress_" + chip.agentId
                                    anchors.fill: parent
                                    enabled: root.interactionArmed && chip.agent !== null
                                    onTapped: function(modifiers) {
                                        root.windowController.clickAgent(chip.agentId, modifiers)
                                    }
                                    onDragStarted: function(scene) {
                                        root.windowController.beginAgentDrag(root.windowController.agentsToDrag(chip.agentId),
                                                                              "topbar", scene)
                                    }
                                    onDragMoved: function(scene) { root.windowController.moveDragGhost(scene) }
                                    onDragEnded: root.windowController.endDrag()
                                }
                                TapHandler {
                                    acceptedButtons: Qt.RightButton
                                    enabled: root.interactionArmed && chip.agent !== null
                                    onTapped: {
                                        if (root.workspaceModel.selectAgent(chip.agentId))
                                            root.windowController.popupAt(root.agentMenu, chip)
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // A quiet plus right after the last category, with its shortcut
            // as a readout.
            Button {
                id: newCategoryButton
                objectName: "topBarNewCategoryButton"
                height: root.tabHeight
                padding: 0
                focusPolicy: Qt.NoFocus
                hoverEnabled: true
                enabled: root.interactionArmed
                onClicked: root.windowController.openCategoryDialog("add")
                Accessible.name: qsTr("New category")
                ToolTip.visible: hovered
                ToolTip.delay: 600
                ToolTip.text: qsTr("New category")

                // Agents dropped on the + start a category of their own.
                DropArea {
                    id: newCategoryDrop
                    anchors.fill: parent
                    keys: ["lapis-agents"]
                    onDropped: function(drop) {
                        root.windowController.queueDrop(() => root.windowController.dropOnNewCategory())
                        drop.accept()
                    }
                }
                background: Rectangle {
                    radius: root.chromeRadius
                    border.width: newCategoryDrop.containsDrag ? 1 : 0
                    border.color: root.chrome.accent
                    color: newCategoryDrop.containsDrag ? Qt.alpha(root.chrome.accent, 0.18) :
                           newCategoryButton.hovered ? root.chrome.hover : root.chrome.panel
                    ColorEase on color {}
                }
                contentItem: Item {
                    implicitWidth: plusRow.implicitWidth + root.pad + 6
                    implicitHeight: root.tabHeight
                    RowLayout {
                        id: plusRow
                        anchors.fill: parent
                        anchors.leftMargin: root.pad
                        anchors.rightMargin: 6
                        spacing: 8
                        PlainText {
                            text: "+"
                            color: newCategoryButton.hovered ? root.chrome.text : root.chrome.muted
                            font.pixelSize: root.sidebarFont
                            Layout.alignment: Qt.AlignVCenter
                        }
                        PlainText {
                            objectName: "topBarNewCategoryHint"
                            text: root.windowController.shortcutText("newCategory")
                            color: root.chrome.muted
                            font.family: root.monoFamily
                            font.pixelSize: root.sidebarReadout
                            Layout.alignment: Qt.AlignVCenter
                        }
                    }
                }
            }
        }
    }
}
