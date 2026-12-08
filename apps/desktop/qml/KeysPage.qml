import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The Keys page: every action that has a key, scope by scope. The window's
// own actions come first, then the terminal's and the thread's fixed keys.
// The rows come from the window, which builds them from the shortcut
// registry, and the search predicate is the Settings page's own, so a key
// is found by its label, by the name lapis.json uses, or by the keys in
// force.
ColumnLayout {
    id: keysPage

    // Every action with a key: {label, action, keys, rawKeys, scope,
    // configurable}.
    property var rows: []
    // The page's search: the same predicate the rest of Settings uses, over
    // a row's label, its name and its keys.
    property var matches: function(text) { return true }
    // A search is running: then a row shows when it matches.
    property bool searching: false
    // The Keys section is the one open, with no search running.
    property bool current: false
    // The page's colors and type, as the rest of Settings shows them.
    property color textColor: "#e7eef4"
    property color mutedColor: "#8ea0b3"
    property string monoFamily: ""
    property int readoutFont: 11
    property int helpFont: 11

    // The keys a row shows, and the same text the search sees: a row with
    // no keys says so, and is found by that word.
    function keysText(row) {
        const keys = row.keys || ""
        return keys.length > 0 ? keys : qsTr("No key")
    }
    // Everything a row is found by: its label, the name lapis.json uses, the
    // keys in force, and the word "key".
    function haystack(row) {
        return row.label + " " + (row.configurable ? row.action : "") + " " + keysText(row)
               + " " + (row.rawKeys || "") + " shortcut key"
    }
    // The rows of one scope: the window's own actions, or the terminal's and
    // the thread's fixed keys. Every action in the registry reaches this
    // page, so a key is answered here.
    function scopeRows(scope) {
        return rows.filter(row => row.scope === scope)
    }
    // Whether a row shows: in a search, when it matches; otherwise when the
    // Keys section is the one open.
    function rowShown(row) {
        return searching ? matches(haystack(row)) : current
    }
    // Whether any row of a scope matches the search.
    function scopeMatches(scope) {
        return rows.some(row => row.scope === scope && matches(haystack(row)))
    }

    // Settings' own row contract: this page is the "keys" section, so the
    // section heading and the "nothing matches" line read it like any
    // other row.
    readonly property bool isSettingRow: true
    readonly property string section: "keys"
    readonly property bool available: true
    readonly property bool modified: false
    readonly property bool shown: searching ? rows.some(row => rowShown(row)) : current
    visible: shown
    function reset() {}

    spacing: 10
    Layout.fillWidth: true
    // The label's share of a row; the keys take what is left.
    readonly property int labelWidth: Math.max(120, width * 0.45)

    component PlainLabel: Label { textFormat: Text.PlainText }

    // One row per action with a key: its label, the name lapis.json uses,
    // and the keys in force.
    component KeyRow: RowLayout {
        id: keyRow
        required property var modelData
        readonly property bool isSettingRow: true
        readonly property string section: "keys"
        readonly property bool shown: keysPage.rowShown(keyRow.modelData)
        readonly property bool available: true
        readonly property bool modified: false
        function reset() {}
        objectName: "key-" + modelData.label
        visible: shown
        Layout.fillWidth: true
        spacing: 8
        PlainLabel {
            Layout.maximumWidth: keysPage.labelWidth
            text: keyRow.modelData.label
            color: keysPage.textColor
            elide: Text.ElideRight
        }
        PlainLabel {
            visible: keyRow.modelData.configurable === true
            text: keyRow.modelData.action
            color: keysPage.mutedColor
            font.family: keysPage.monoFamily
            font.pixelSize: keysPage.readoutFont
        }
        // The keys take the room left in the row and wrap, so a long chord
        // list stays whole at the narrowest window; a tooltip carries the
        // whole value when the row had to break it.
        PlainLabel {
            id: keysLabel
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: keysPage.keysText(keyRow.modelData)
            color: keysPage.mutedColor
            font.family: keysPage.monoFamily
            font.pixelSize: keysPage.readoutFont
            horizontalAlignment: Text.AlignRight
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            HoverHandler { id: keysHover }
            ToolTip.visible: keysHover.hovered && keysLabel.lineCount > 1
            ToolTip.delay: 600
            ToolTip.text: keysLabel.text
        }
    }

    // The heading over a scope's rows.
    component ScopeHeading: PlainLabel {
        id: heading
        required property string scope
        required property string title
        visible: keysPage.scopeRows(scope).length > 0
                 && (keysPage.searching ? keysPage.scopeMatches(scope) : keysPage.current)
        Layout.fillWidth: true
        Layout.topMargin: heading.scope === "window" ? 0 : 8
        text: heading.title
        color: keysPage.mutedColor
        font.pixelSize: keysPage.helpFont
        font.bold: true
        font.capitalization: Font.AllUppercase
    }

    // How a key is changed, shown with the section.
    PlainLabel {
        visible: !keysPage.searching && keysPage.current
        Layout.fillWidth: true
        text: qsTr("To change a key, add the action's name and up to four keys under \"keybindings\" in lapis.json (Advanced), for example \"toggleTerminal\": [\"Meta+`\"]. Each action's name is shown beside its label. The terminal's and the thread's own keys are fixed.")
        color: keysPage.mutedColor
        font.pixelSize: keysPage.helpFont
        wrapMode: Text.WordWrap
    }

    // The window's own actions, then the terminal's and the thread's fixed
    // keys.
    ScopeHeading { objectName: "windowShortcutHeading"; scope: "window"; title: qsTr("Window keys") }
    Repeater {
        objectName: "windowShortcutList"
        model: keysPage.scopeRows("window")
        delegate: KeyRow { }
    }
    ScopeHeading { objectName: "terminalShortcutHeading"; scope: "terminal"; title: qsTr("Terminal keys") }
    Repeater {
        objectName: "terminalShortcutList"
        model: keysPage.scopeRows("terminal")
        delegate: KeyRow { }
    }
    ScopeHeading { objectName: "threadShortcutHeading"; scope: "thread"; title: qsTr("Thread keys") }
    Repeater {
        objectName: "threadShortcutList"
        model: keysPage.scopeRows("thread")
        delegate: KeyRow { }
    }
}
