import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The category navigation rail. Main owns the surrounding slide geometry and
// workspace state; this component receives every value and callback it uses.
Rectangle {
    id: root
    objectName: "categoryRail"

    required property var windowController
    required property var workspaceModel
    required property var appController
    required property var chrome
    required property int chromeRadius
    required property bool colorMotion
    required property int colorDuration
    required property string monoFamily
    required property int tabHeight
    required property int sidebarFont
    required property int sidebarReadout
    required property int sidebarHeaderHeight
    required property int sidebarRowHeight
    required property int sidebarInset
    required property int railWidth
    required property int statusMarkSize
    required property real sidebarReveal
    required property bool interactionArmed
    // The groups the sidebar shows: every category with its agents, or, with
    // the needs-you filter on, only the agents waiting on you.
    required property var shownGroups
    required property var emptyGroup
    // The pending requests across every agent, counted by the model.
    required property int needsYouCount
    // Whether the sidebar shows only the agents waiting on you.
    required property bool waitingOnly
    required property var draggedAgents
    required property string dragSource
    required property string draggedCategory
    required property string activeCategoryId
    required property var focusedAgent

    function revealActive() { categoryList.revealActive() }
    function categoryTone(name, palette) { return root.windowController.categoryTone(name, palette) }
    function categoryQuietTone(name, palette) { return root.windowController.categoryQuietTone(name, palette) }
    function categoryRecall(index) { return root.windowController.categoryRecall(index) }
    function categoryIndex(id) { return root.windowController.categoryIndex(id) }
    function shownCategoryIndex(id) { return root.windowController.shownCategoryIndex(id) }
    function toggleWaitingOnly() { root.windowController.toggleWaitingOnly() }
    function agentCategory(id) { return root.windowController.agentCategory(id) }
    function agentTabTitle(agent, agents) { return root.windowController.agentTabTitle(agent, agents) }
    function shortcutText(action) { return root.windowController.shortcutText(action) }
    function statusShape(kind) { return root.windowController.statusShape(kind) }
    function statusTone(kind, palette) { return root.windowController.statusTone(kind, palette) }
    function isAgentSelected(id) { return root.windowController.isAgentSelected(id) }
    function popupAt(menu, anchor) { return root.windowController.popupAt(menu, anchor) }
    function beginCategoryDrag(id, name, scene) { return root.windowController.beginCategoryDrag(id, name, scene) }
    function beginAgentDrag(ids, source, scene) { return root.windowController.beginAgentDrag(ids, source, scene) }
    function moveDragGhost(scene) { return root.windowController.moveDragGhost(scene) }
    function endDrag() { return root.windowController.endDrag() }
    function queueDrop(action) { return root.windowController.queueDrop(action) }
    function dropCategory(index) { return root.windowController.dropCategory(index) }
    function dropOnCategory(id) { return root.windowController.dropOnCategory(id) }
    function dropOnNewCategory() { return root.windowController.dropOnNewCategory() }
    function clickAgent(id, modifiers) { return root.windowController.clickAgent(id, modifiers) }
    function openCategoryDialog(mode) { return root.windowController.openCategoryDialog(mode) }
    function selectCategory(id) { return root.windowController.selectCategory(id) }
    function selectAgent(id) { return root.windowController.selectAgent(id) }
    function deferTerminalFocus() { return root.appController.deferTerminalFocus() }
    component PlainText: Text { textFormat: Text.PlainText }
    component DragOrClick: MouseArea {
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
    component ColorEase: Behavior {
        enabled: root.colorMotion
        ColorAnimation { duration: root.colorDuration; easing.type: Easing.OutCubic }
    }
    // A quiet action button: its name, and the shortcut that does it, as a
    // readout.
    component ActionButton: Button {
        id: control

        property string hint: ""
        property var tones: root.chrome

        focusPolicy: Qt.NoFocus
        hoverEnabled: true
        padding: 0
        implicitHeight: Math.max(root.tabHeight - 8, root.sidebarFont + 8)

        background: Rectangle {
            radius: root.chromeRadius
            color: control.down ? control.tones.press :
                   control.hovered ? control.tones.hover : control.tones.card
            border.width: 1
            border.color: control.tones.border
            ColorEase on color {}
        }
        contentItem: Item {
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                spacing: 6
                PlainText {
                    id: actionLabel
                    text: control.text
                    color: control.enabled ? control.tones.text : control.tones.muted
                    font.pixelSize: root.sidebarFont
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                }
                PlainText {
                    id: actionHint
                    text: control.hint
                    visible: control.hint.length > 0 &&
                             actionLabel.implicitWidth + actionHint.implicitWidth + 14 <= control.width
                    color: control.tones.muted
                    font.family: root.monoFamily
                    font.pixelSize: root.sidebarReadout
                    Layout.alignment: Qt.AlignVCenter
                }
            }
        }
    }
    component StatusMark: Item {
        id: mark

        required property string kind
        // Drawn this many pixels across; it grows with the text beside it.
        property int size: 8
        readonly property string shape: root.statusShape(kind)
        // Status marks live in the chrome beside the stage (sidebar, strip).
        readonly property color tone: root.statusTone(kind, root.chrome)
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
    }
            width: root.railWidth
            opacity: root.sidebarReveal
            // Beside a thread the panel is the thread theme's recessed tone,
            // flush with the gaps around the stage (no divider of its own).
            color: root.chrome.panel
            border.color: root.chrome.panelEdge
            border.width: 1
            radius: root.chromeRadius

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: Math.round(root.sidebarInset * 0.7)
                anchors.topMargin: 0
                spacing: 8

                // The header: what needs you, counted, and the two actions
                // that would otherwise live only in the palette. It stays in
                // view above the list.
                ColumnLayout {
                    id: headerColumn
                    objectName: "sidebarHeader"
                    Layout.fillWidth: true
                    spacing: 6
                    // The needs-you badge: the pending requests across every agent,
                    // counted by the model. It narrows the list to the agents waiting
                    // on you; it never answers a request.
                    Button {
                        id: needsYouButton
                        objectName: "sidebarNeedsYou"
                        Layout.fillWidth: true
                        height: Math.max(root.tabHeight - 8, root.sidebarFont + 12)
                        padding: 0
                        focusPolicy: Qt.NoFocus
                        hoverEnabled: true
                        enabled: root.interactionArmed && root.needsYouCount > 0
                        onClicked: root.toggleWaitingOnly()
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
                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: root.sidebarInset - 2
                                anchors.rightMargin: root.sidebarInset - 2
                                spacing: 8
                                // The request diamond, in the attention colour.
                                Rectangle {
                                    objectName: "sidebarNeedsYouMark"
                                    visible: root.needsYouCount > 0
                                    width: Math.max(7, Math.round(root.sidebarFont * 0.5))
                                    height: width
                                    rotation: 45
                                    color: root.chrome.attention
                                    Layout.alignment: Qt.AlignVCenter
                                }
                                PlainText {
                                    objectName: "sidebarNeedsYouCount"
                                    visible: root.needsYouCount > 0
                                    text: root.needsYouCount
                                    color: root.chrome.attention
                                    font.family: root.monoFamily
                                    font.pixelSize: root.sidebarReadout
                                    Layout.alignment: Qt.AlignVCenter
                                }
                                PlainText {
                                    objectName: "sidebarNeedsYouLabel"
                                    text: root.needsYouCount > 0 ? qsTr("Needs you") : qsTr("Nothing needs you")
                                    color: root.needsYouCount > 0 ? root.chrome.text : root.chrome.muted
                                    font.pixelSize: root.sidebarFont
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    verticalAlignment: Text.AlignVCenter
                                }
                            }
                        }
                    }

                    // The two actions the palette would otherwise hold: a new agent
                    // and the command palette itself.
                    Row {
                        id: actionRow
                        Layout.fillWidth: true
                        spacing: 6
                        ActionButton {
                            objectName: "sidebarNewAgentButton"
                            width: (actionRow.width - actionRow.spacing) / 2
                            text: qsTr("New agent")
                            hint: root.shortcutText("newAgent")
                            enabled: root.interactionArmed
                            onClicked: root.windowController.openNewAgentDialog()
                        }
                        ActionButton {
                            objectName: "sidebarCommandsButton"
                            width: (actionRow.width - actionRow.spacing) / 2
                            text: qsTr("Commands")
                            hint: root.shortcutText("openCommands")
                            enabled: root.interactionArmed
                            onClicked: root.windowController.openCommandsDialog()
                        }
                    }
                }

                // The sidebar is the navigation: every category as a colour-coded
                // group, its agents listed under it, scrolling as one list.
                Flickable {
                    id: categoryList
                    objectName: "sidebarList"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    contentWidth: width
                    contentHeight: sidebarColumn.implicitHeight
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                    // Scroll just enough to show `item`; never animated.
                    function reveal(item) {
                        if (!item || height <= 0)
                            return
                        const top = item.mapToItem(sidebarColumn, 0, 0).y
                        const limit = Math.max(0, contentHeight - height)
                        if (top < contentY)
                            contentY = Math.max(0, top)
                        else if (top + item.height > contentY + height)
                            contentY = Math.min(limit, top + item.height - height)
                    }
                    function revealActive() {
                        Qt.callLater(() => {
                            const group = sidebarRepeater.itemAt(root.shownCategoryIndex(root.workspaceModel.activeCategoryId))
                            if (group) {
                                categoryList.reveal(group.header)
                                categoryList.reveal(group.focusedRow())
                            }
                        })
                    }

                    Column {
                        id: sidebarColumn
                        width: categoryList.width
                        spacing: 8

                        Repeater {
                            id: sidebarRepeater
                            model: root.shownGroups.length
                            delegate: Column {
                                id: group
                                required property int index
                                readonly property var modelData: root.shownGroups[index] ?? root.emptyGroup
                                readonly property var agents: modelData.agents
                                readonly property var titleAgents: modelData.allAgents ?? modelData.agents
                                readonly property bool active: modelData.id === root.workspaceModel.activeCategoryId
                                readonly property color hue: root.categoryTone(modelData.color, root.chrome)
                                readonly property color quietHue: root.categoryQuietTone(modelData.color, root.chrome)
                                readonly property alias header: categoryButton
                                width: sidebarColumn.width
                                spacing: 0

                                function focusedRow() {
                                    for (let i = 0; i < agentRows.count; ++i) {
                                        const row = agentRows.itemAt(i)
                                        if (row && row.marked)
                                            return row
                                    }
                                    return null
                                }

                                // Categories are group labels: the name in the group's
                                // colour, the active group's in full strength and bold with a
                                // leading edge in that colour. No resting fill. The tooltip
                                // gives the Command-1 to 9 shortcut that recalls it.
                                Button {
                                    id: categoryButton
                                    readonly property var modelData: group.modelData
                                    readonly property int index: group.index
                                    objectName: "category_" + modelData.id
                                    readonly property bool marked: group.active
                                    readonly property string recall: root.categoryRecall(index)
                                    width: group.width
                                    height: root.sidebarHeaderHeight
                                    padding: 0
                                    focusPolicy: Qt.NoFocus
                                    hoverEnabled: true
                                    enabled: root.interactionArmed
                                    onClicked: root.workspaceModel.selectCategory(modelData.id)
                                    Accessible.name: modelData.name
                                    ToolTip.visible: hovered && recall.length > 0
                                    ToolTip.delay: 600
                                    ToolTip.text: root.shortcutText("category" + (index + 1))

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
                                            objectName: "categoryMarker"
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
                                        RowLayout {
                                            anchors.fill: parent
                                            // The name starts a little in from the
                                            // panel's edge, above its rows' titles.
                                            anchors.leftMargin: root.sidebarInset - 2
                                            anchors.rightMargin: root.sidebarInset - 2
                                            spacing: 8
                                            // The name carries the group's colour: full for the
                                            // shown group (and under the pointer), quieter for
                                            // the rest.
                                            PlainText {
                                                objectName: "categoryName_" + categoryButton.modelData.id
                                                text: categoryButton.modelData.name
                                                color: categoryButton.marked || categoryButton.hovered ? group.hue :
                                                                                                         group.quietHue
                                                ColorEase on color {}
                                                font.pixelSize: root.sidebarFont
                                                font.weight: categoryButton.marked ? Font.DemiBold : Font.Medium
                                                elide: Text.ElideRight
                                                Layout.fillWidth: true
                                                Layout.minimumWidth: 0
                                                verticalAlignment: Text.AlignVCenter
                                            }
                                        }
                                    }

                                    TapHandler {
                                        acceptedButtons: Qt.RightButton
                                        enabled: root.interactionArmed
                                        onTapped: {
                                            root.workspaceModel.selectCategory(categoryButton.modelData.id)
                                            root.popupAt(categoryMenu, categoryButton)
                                        }
                                    }
                                    // Drag a category up or down the rail to reorder it.
                                    DragHandler {
                                        target: null
                                        enabled: root.interactionArmed
                                        xAxis.enabled: false
                                        onActiveChanged: active ?
                                            root.beginCategoryDrag(categoryButton.modelData.id, categoryButton.modelData.name,
                                                                     centroid.scenePosition) :
                                            root.endDrag()
                                        onCentroidChanged: if (active)
                                                               root.moveDragGhost(centroid.scenePosition)
                                    }
                                    // Agents dropped here move to this category; a category
                                    // dropped here goes above or below this one.
                                    DropArea {
                                        id: categoryDrop
                                        anchors.fill: parent
                                        keys: ["lapis-agents", "lapis-category"]
                                        readonly property bool acceptsAgents: root.draggedAgents.some(
                                            id => root.agentCategory(id) !== categoryButton.modelData.id)
                                        property bool below: false
                                        onPositionChanged: function(drag) { below = drag.y > height / 2 }
                                        onDropped: function(drop) {
                                            const category = categoryButton.modelData.id
                                            if (root.draggedCategory.length > 0) {
                                                const at = categoryButton.index + (below ? 1 : 0)
                                                root.queueDrop(() => root.dropCategory(at))
                                            } else {
                                                root.queueDrop(() => root.dropOnCategory(category))
                                            }
                                            drop.accept()
                                        }
                                    }
                                    Rectangle {
                                        objectName: "categoryDropMarker"
                                        visible: categoryDrop.containsDrag && !categoryDrop.acceptsAgents
                                                 && root.draggedCategory !== categoryButton.modelData.id
                                        x: 4
                                        width: parent.width - 8
                                        height: 2
                                        y: categoryDrop.below ? parent.height - 1 : -1
                                        color: root.chrome.accent
                                    }
                                }

                                // The category's agents in order. A thin line in the group's
                                // colour runs down its rows; the agent on the stage lights its
                                // segment and takes a faint fill of that colour.
                                Repeater {
                                    id: agentRows
                                    model: group.agents.length
                                    delegate: Item {
                                        id: agentRow
                                        required property int index
                                        readonly property var agent: group.agents[index] ?? null
                                        readonly property string agentId: agent ? agent.agentId : ""
                                        readonly property bool marked: agent !== null && root.workspaceModel.focusedAgent !== null
                                                                       && root.workspaceModel.focusedAgent.agentId === agentId
                                        readonly property bool picked: agentId.length > 0 && root.isAgentSelected(agentId)
                                        readonly property string title: agent ? root.agentTabTitle(agent, group.titleAgents) : ""
                                        objectName: "sidebarAgent_" + agentId
                                        width: group.width
                                        height: root.sidebarRowHeight
                                        opacity: root.dragSource === "sidebar" && root.draggedAgents.indexOf(agentId) >= 0 ?
                                                     0.45 : 1
                                        Accessible.role: Accessible.Button
                                        Accessible.name: agent ? title + ", " + agent.statusLabel : ""
                                        Accessible.onPressAction: {
                                            if (root.interactionArmed && root.workspaceModel.selectAgent(agentRow.agentId))
                                                root.appController.deferTerminalFocus()
                                        }

                                        Rectangle {
                                            objectName: "sidebarAgentFill_" + agentRow.agentId
                                            anchors.fill: parent
                                            radius: root.chromeRadius
                                            // At rest, the hover tone at no strength, so an
                                            // eased change never dips through black.
                                            color: agentRow.marked ? Qt.alpha(group.hue, 0.16) :
                                                   rowPress.pressed ? root.chrome.press :
                                                   rowHover.hovered ? root.chrome.hover :
                                                   agentRow.picked ? Qt.alpha(root.chrome.accent, 0.08) :
                                                                     Qt.alpha(root.chrome.hover, 0)
                                            ColorEase on color {}
                                        }
                                        Rectangle {
                                            objectName: "sidebarAgentEdge_" + agentRow.agentId
                                            x: 0
                                            width: 2
                                            height: parent.height
                                            color: agentRow.marked ? group.hue : Qt.alpha(group.hue, group.active ? 0.55 : 0.38)
                                            ColorEase on color {}
                                        }
                                        RowLayout {
                                            anchors.fill: parent
                                            // The title starts under the group's name; the marks
                                            // follow it: what the agent is doing (a working
                                            // dot, an idle ring, an opening box, a diamond
                                            // waiting on an answer, a lost connection, an
                                            // ended agent), then whether its turn is unseen.
                                            anchors.leftMargin: root.sidebarInset
                                            anchors.rightMargin: root.sidebarInset - 2
                                            spacing: 10
                                            PlainText {
                                                id: rowTitle
                                                objectName: "sidebarTitle_" + agentRow.agentId
                                                text: agentRow.title
                                                color: agentRow.marked || rowHover.hovered || group.active ? root.chrome.text :
                                                                                                             root.chrome.muted
                                                ColorEase on color {}
                                                font.pixelSize: root.sidebarFont
                                                font.weight: agentRow.marked ? Font.DemiBold : Font.Normal
                                                elide: Text.ElideRight
                                                Layout.fillWidth: true
                                                Layout.minimumWidth: 0
                                                verticalAlignment: Text.AlignVCenter
                                            }
                                            StatusMark {
                                                id: rowMark
                                                objectName: "sidebarStatus_" + agentRow.agentId
                                                kind: agentRow.agent ? agentRow.agent.statusKind : "unknown"
                                                size: root.statusMarkSize
                                                Layout.preferredWidth: size
                                                Layout.preferredHeight: size
                                                Layout.alignment: Qt.AlignVCenter
                                            }
                                            // A confirmed finished turn not yet looked at (never
                                            // quiet output). It says the turn is unseen; the
                                            // mark above says what the agent is doing.
                                            Rectangle {
                                                objectName: "sidebarDot_" + agentRow.agentId
                                                visible: agentRow.agent !== null &&
                                                         agentRow.agent.dotVisible
                                                width: 7
                                                height: 7
                                                radius: width / 2
                                                color: root.chrome.accent
                                                Layout.preferredWidth: width
                                                Layout.preferredHeight: height
                                                Layout.alignment: Qt.AlignVCenter
                                            }
                                        }
                                        HoverHandler { id: rowHover }
                                        ToolTip.visible: rowHover.hovered && rowTitle.truncated && !rowPress.dragging
                                        ToolTip.delay: 600
                                        ToolTip.text: agentRow.title
                                        // A click shows the agent (Command- and Shift-click pick
                                        // several, as on the strip); a drag carries it to a
                                        // category, the + or the strip.
                                        DragOrClick {
                                            id: rowPress
                                            objectName: "sidebarPress_" + agentRow.agentId
                                            anchors.fill: parent
                                            enabled: root.interactionArmed && agentRow.agent !== null
                                            onTapped: function(modifiers) { root.clickAgent(agentRow.agentId, modifiers) }
                                            onDragStarted: function(scene) {
                                                root.beginAgentDrag(root.windowController.agentsToDrag(agentRow.agentId), "sidebar", scene)
                                            }
                                            onDragMoved: function(scene) { root.moveDragGhost(scene) }
                                            onDragEnded: root.endDrag()
                                        }
                                        TapHandler {
                                            acceptedButtons: Qt.RightButton
                                            enabled: root.interactionArmed && agentRow.agent !== null
                                            onTapped: {
                                                if (root.workspaceModel.selectAgent(agentRow.agentId))
                                                    root.popupAt(agentMenu, agentRow)
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        // A quiet plus right under the last category, lined up with
                        // the names, with its shortcut as a readout.
                        Button {
                            id: newCategoryButton
                            objectName: "newCategoryButton"
                            width: sidebarColumn.width
                            height: root.tabHeight
                            padding: 0
                            focusPolicy: Qt.NoFocus
                            hoverEnabled: true
                            enabled: root.interactionArmed
                            onClicked: root.openCategoryDialog("add")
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
                                    root.queueDrop(() => root.dropOnNewCategory())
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
                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: root.sidebarInset - 2
                                    anchors.rightMargin: 6
                                    spacing: 8
                                    PlainText {
                                        text: "+"
                                        color: newCategoryButton.hovered ? root.chrome.text : root.chrome.muted
                                        ColorEase on color {}
                                        font.pixelSize: root.sidebarFont
                                        Layout.alignment: Qt.AlignVCenter
                                    }
                                    PlainText {
                                        objectName: "newCategoryHint"
                                        text: root.shortcutText("newCategory")
                                        color: root.chrome.muted
                                        font.family: root.monoFamily
                                        font.pixelSize: root.sidebarReadout
                                        elide: Text.ElideRight
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        Layout.alignment: Qt.AlignVCenter
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
