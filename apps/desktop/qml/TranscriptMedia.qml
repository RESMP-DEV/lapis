import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs

// Files a message names, shown in place: images, SVG and GIFs drawn at
// their size (up to the column), audio and video played in place, other
// files as a card that opens them. Click an image to open it full size;
// drag any of them out to another app, or right-click for the rest.
// Transcript places these where media is shown, and keeps one quiet
// service instance so the shared right-click menu outlives the delegates.
// The thread's root is passed as `view` explicitly: what used to be read
// through Transcript's lexical `root` scope is named here.
Column {
    id: mediaView

    // The visual view, for its colors, fonts, sizes and model.
    property var view
    property var items: []
    property bool alignRight: false

    spacing: 8
    visible: items.length > 0

    function openMedia(media) {
        if (!media)
            return
        if (!view.mediaActions || !view.mediaActions.open(media.path))
            Qt.openUrlExternally(media.url)
    }
    function isPicture(media) {
        return media !== null && media !== undefined
               && (media.kind === "image" || media.kind === "svg" || media.kind === "animation")
    }
    function bytesLabel(n) {
        return n >= 1e9 ? (n / 1e9).toFixed(1) + " GB" : n >= 1e6 ? (n / 1e6).toFixed(1) + " MB"
             : n >= 1e3 ? Math.round(n / 1e3) + " KB" : n + " B"
    }
    // One right-click menu for every media list, held by the thread
    // (view.mediaMenu) so it survives the delegates scrolling away.
    function showMediaMenu(media, item, at) {
        if (!view.mediaMenu)
            view.mediaMenu = mediaMenuComponent.createObject(view)
        view.mediaMenu.show(media, item, at)
    }

    Repeater {
        model: mediaView.items
        delegate: Item {
            id: mediaCell
            objectName: "mediaItem"
            required property var modelData
            readonly property var media: modelData
            anchors.right: mediaView.alignRight ? parent.right : undefined
            width: shown.item ? shown.item.width : 0
            height: shown.item ? shown.item.height : 0
            Loader {
                id: shown
                readonly property var media: mediaCell.media
                property real room: mediaView.width
                sourceComponent: mediaCell.modelData.kind === "image" || mediaCell.modelData.kind === "svg" ? imageMedia
                               : mediaCell.modelData.kind === "animation" ? animationMedia
                               : mediaCell.modelData.kind === "audio" || mediaCell.modelData.kind === "video" ? playbackMedia
                               : fileMedia
            }
            MediaGrip {
                anchors.fill: parent
                media: mediaCell.media
                // A player takes its own clicks (play, seek); its fallback
                // card opens the file as the others do.
                plays: shown.item !== null && shown.item.item !== undefined && shown.item.item !== null
                       && typeof shown.item.item.toggle === "function"
                seeking: plays && shown.item.item.seeking === true
            }
        }
    }

    // A drawn chevron, centered on its box rather than on a font's
    // baseline. It matches Transcript's own Chevron exactly; this file
    // stands alone, so the menu's arrows draw their own.
    component Chevron: Canvas {
        id: chevronShape
        property color color: mediaView.view.mutedTextColor
        implicitWidth: Math.round(mediaView.view.codeSize * 0.75)
        implicitHeight: implicitWidth
        onColorChanged: requestPaint()
        onWidthChanged: requestPaint()
        onPaint: {
            const g = getContext("2d")
            g.reset()
            const s = Math.min(width, height)
            g.strokeStyle = color
            g.lineWidth = Math.max(1.4, s / 7)
            g.lineCap = "round"
            g.lineJoin = "round"
            g.beginPath()
            g.moveTo(width / 2 - s * 0.15, height / 2 - s * 0.3)
            g.lineTo(width / 2 + s * 0.15, height / 2)
            g.lineTo(width / 2 - s * 0.15, height / 2 + s * 0.3)
            g.stroke()
        }
    }
    // Over a shown file: a click opens it (not over a player), a drag takes
    // the file out of the window, and a right-click or Control-click opens
    // its menu. A drag never also counts as the click.
    component MediaGrip: Item {
        id: grip
        property var media: null
        property bool plays: false
        // A player's line being dragged to seek, which is not a file drag.
        property bool seeking: false
        readonly property string path: media ? media.path : ""
        // A press moved past the drag distance starts the file drag. The
        // handler only watches (it never takes the press), so the player's
        // own buttons still work and a press that stays put is a click.
        PointHandler {
            id: gripPoint
            acceptedButtons: Qt.LeftButton
            property bool started: false
            onActiveChanged: if (!active) started = false
            onPointChanged: {
                if (!active || started || !mediaView.view.mediaActions || grip.path.length === 0 || grip.seeking)
                    return
                const moved = Math.hypot(point.position.x - point.pressPosition.x,
                                         point.position.y - point.pressPosition.y)
                if (moved < Application.styleHints.startDragDistance)
                    return
                started = true
                // Runs until the drop; macOS then sends the release the drop
                // consumed, which ends this press.
                mediaView.view.mediaActions.drag(grip.path, mediaView.isPicture(grip.media), grip)
            }
        }
        HoverHandler {
            enabled: !grip.plays
            cursorShape: Qt.PointingHandCursor
        }
        TapHandler {
            enabled: !grip.plays
            acceptedButtons: Qt.LeftButton
            acceptedModifiers: Qt.NoModifier
            onTapped: mediaView.openMedia(grip.media)
        }
        TapHandler {
            acceptedButtons: Qt.RightButton
            onTapped: function(point) { mediaView.view.showMediaMenu(grip.media, grip, point.position) }
        }
        TapHandler {
            acceptedButtons: Qt.LeftButton
            acceptedModifiers: Qt.ControlModifier
            onTapped: function(point) { mediaView.view.showMediaMenu(grip.media, grip, point.position) }
        }
    }
    // One menu for whichever file was right-clicked, in the bar menus' style.
    component MediaMenuItem: MenuItem {
        id: mediaItem
        indicator: null
        arrow: Chevron {
            visible: mediaItem.subMenu !== null
            x: mediaItem.width - width - 10
            anchors.verticalCenter: parent.verticalCenter
            color: mediaView.view.mutedTextColor
        }
        contentItem: Text {
            leftPadding: 6
            text: mediaItem.text
            color: mediaItem.enabled ? mediaView.view.textColor : mediaView.view.mutedTextColor
            font.family: mediaView.view.sansFamily
            font.pixelSize: mediaView.view.codeSize
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: 6
            color: mediaItem.highlighted ? mediaView.view.tint(mediaView.view.textColor, 0.1) : "transparent"
        }
    }
    component MediaMenu: Menu {
        id: mediaMenu
        property var media: null
        readonly property string path: media ? media.path : ""
        readonly property bool picture: mediaView.isPicture(media)
        readonly property bool acts: mediaView.view.mediaActions !== null && path.length > 0
        function show(media, item, at) {
            mediaMenu.media = media
            mediaMenu.popup(item, at.x, at.y)
        }
        width: Math.max(180, Math.round(mediaView.view.codeSize * 15))
        background: Rectangle {
            radius: 10
            color: mediaView.view.raisedColor
            border.color: mediaView.view.borderColor
        }
        // The item that opens Open With.
        delegate: MediaMenuItem {}
        MediaMenuItem {
            objectName: "mediaOpen"
            text: qsTr("Open")
            onTriggered: mediaView.openMedia(mediaMenu.media)
        }
        Menu {
            id: openWith
            title: qsTr("Open With")
            // Only for pictures, with the apps Command-click opens paths in.
            enabled: mediaMenu.picture && mediaView.view.model !== null
            width: Math.max(160, Math.round(mediaView.view.codeSize * 12))
            background: Rectangle {
                radius: 10
                color: mediaView.view.raisedColor
                border.color: mediaView.view.borderColor
            }
            delegate: MediaMenuItem {}
            Instantiator {
                model: openWith.enabled && mediaMenu.opened ? mediaView.view.model.editors() : []
                delegate: MediaMenuItem {
                    required property var modelData
                    text: modelData.label
                    onTriggered: mediaView.view.model.openPath(mediaMenu.path, modelData.id)
                }
                onObjectAdded: (index, object) => openWith.insertItem(index, object)
                onObjectRemoved: (index, object) => openWith.removeItem(object)
            }
        }
        MediaMenuItem {
            objectName: "mediaReveal"
            text: qsTr("Show in Finder")
            enabled: mediaMenu.acts
            onTriggered: mediaView.view.mediaActions.reveal(mediaMenu.path)
        }
        MenuSeparator {
            contentItem: Rectangle { implicitHeight: 1; color: mediaView.view.borderColor }
        }
        MediaMenuItem {
            objectName: "mediaCopy"
            text: mediaMenu.picture ? qsTr("Copy Image") : qsTr("Copy File")
            enabled: mediaMenu.acts
            onTriggered: mediaMenu.picture ? mediaView.view.mediaActions.copyImage(mediaMenu.path)
                                           : mediaView.view.mediaActions.copyFile(mediaMenu.path)
        }
        MediaMenuItem {
            objectName: "mediaCopyPath"
            text: qsTr("Copy Path")
            enabled: mediaMenu.acts
            onTriggered: mediaView.view.mediaActions.copyPath(mediaMenu.path)
        }
        MediaMenuItem {
            objectName: "mediaSaveAs"
            text: qsTr("Save As…")
            enabled: mediaMenu.acts
            onTriggered: {
                mediaSave.source = mediaMenu.path
                mediaSave.selectedFile = mediaView.view.mediaActions.saveSuggestion(mediaMenu.path)
                mediaSave.open()
            }
        }
    }
    // Made on the first right-click, so the thread never builds (or lays out
    // again on a theme or font change) a menu nobody opened.
    Component {
        id: mediaMenuComponent
        MediaMenu { objectName: "mediaMenu" }
    }
    FileDialog {
        id: mediaSave
        property string source: ""
        title: qsTr("Save a copy")
        fileMode: FileDialog.SaveFile
        onAccepted: if (mediaView.view.mediaActions) mediaView.view.mediaActions.saveCopy(source, selectedFile)
    }
    Component {
        id: imageMedia
        Image {
            id: picture
            readonly property var media: parent ? parent.media : null
            readonly property bool vector: media !== null && media.kind === "svg"
            // Its own size from the file's header, before it is decoded.
            readonly property real ownWidth: media && media.width > 0 ? media.width : implicitWidth
            readonly property real ownHeight: media && media.height > 0 ? media.height : implicitHeight
            source: media ? media.url : ""
            asynchronous: true
            fillMode: Image.PreserveAspectFit
            // Never decoded larger than it can be shown; an SVG is drawn at
            // twice its shown size so it stays sharp on Retina.
            sourceSize.width: vector ? Math.round(width * 2) : parent ? Math.round(parent.room * 2) : 0
            // Large images are taken as Retina (2x), as screenshots and
            // 200 dpi charts are; small ones and SVGs show at their own size.
            width: Math.min(parent ? parent.room : 0, !vector && ownWidth >= 800 ? ownWidth / 2 : ownWidth)
            height: ownWidth > 0 ? width * ownHeight / ownWidth : 0
            // A see-through picture drawn for the other kind of page (white
            // strokes made for a dark thread, now on a light one, or the
            // reverse) sits on a card of that kind, so its lines stay
            // visible; one that suits the page sits on it bare.
            readonly property string ink: media && media.alpha && mediaView.view.mediaActions
                                          ? mediaView.view.mediaActions.inkTone(media.path) : ""
            readonly property bool carded: (ink === "light" && mediaView.view.lightPage)
                                           || (ink === "dark" && !mediaView.view.lightPage)
            Rectangle {
                objectName: "inkCard"
                z: -1
                visible: picture.carded
                anchors.fill: parent
                anchors.margins: -6
                radius: mediaView.view.radius
                color: mediaView.view.lightPage ? "#26272b" : "#f3f2ee"
            }
            // A frame round an opaque picture; a see-through one (a diagram
            // of strokes) sits on the thread's own background, unframed.
            Rectangle {
                anchors.fill: parent
                visible: !(parent.media && parent.media.alpha)
                color: "transparent"
                border.color: mediaView.view.borderColor
                radius: 4
            }
        }
    }
    Component {
        id: animationMedia
        AnimatedImage {
            readonly property var media: parent ? parent.media : null
            source: media ? media.url : ""
            asynchronous: true
            fillMode: Image.PreserveAspectFit
            width: Math.min(parent ? parent.room : 0, implicitWidth)
            height: implicitWidth > 0 ? width * implicitHeight / implicitWidth : 0
        }
    }
    // The player lives in its own file, so the thread still loads where Qt
    // Multimedia is missing; the file then shows as a card.
    Component {
        id: playbackMedia
        Loader {
            id: playbackLoader
            readonly property var media: parent ? parent.media : null
            readonly property real room: parent ? parent.room : 0
            source: Qt.resolvedUrl("MediaPlayback.qml")
            onLoaded: {
                if (typeof item.toggle !== "function")
                    return // the card it fell back to
                item.view = mediaView.view
                item.media = Qt.binding(() => playbackLoader.media)
                item.room = Qt.binding(() => playbackLoader.room)
            }
            onStatusChanged: if (status === Loader.Error) sourceComponent = fileMedia
        }
    }
    Component {
        id: fileMedia
        Rectangle {
            readonly property var media: parent ? parent.media : null
            width: Math.min(parent ? parent.room : 0, fileRow.implicitWidth + 28)
            height: fileRow.implicitHeight + 18
            radius: mediaView.view.radius - 2
            color: fileHover.hovered ? mediaView.view.tint(mediaView.view.textColor, 0.1)
                                     : mediaView.view.raisedColor
            HoverHandler { id: fileHover }
            Row {
                id: fileRow
                anchors.verticalCenter: parent.verticalCenter
                x: 14
                spacing: 10
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: !parent.parent.media ? "" : ({ audio: "♪", video: "▶", html: "◧", pdf: "▤", svg: "◇" })[parent.parent.media.kind] || "▢"
                    color: mediaView.view.accentColor
                    font.pixelSize: mediaView.view.stepSize + 2
                }
                Column {
                    anchors.verticalCenter: parent.verticalCenter
                    Text {
                        text: fileRow.parent.media ? fileRow.parent.media.name : ""
                        color: mediaView.view.textColor
                        font.family: mediaView.view.sansFamily
                        font.pixelSize: mediaView.view.stepSize
                        elide: Text.ElideMiddle
                        width: Math.min(implicitWidth, mediaView.view.columnWidth * 0.7)
                    }
                    Text {
                        text: !fileRow.parent.media ? ""
                              : qsTr("%1 · %2 · opens in its app").arg(fileRow.parent.media.type)
                                .arg(mediaView.bytesLabel(fileRow.parent.media.size))
                        color: mediaView.view.mutedTextColor
                        font.family: mediaView.view.sansFamily
                        font.pixelSize: mediaView.view.codeSize - 1
                    }
                }
            }
        }
    }
}
