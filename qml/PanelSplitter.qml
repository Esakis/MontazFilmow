import QtQuick
import QtQuick.Controls.Basic as Basic

MouseArea {
    id: splitter

    required property string label
    required property color accentColor
    required property color idleColor
    required property int currentSize
    required property int minimumSize
    required property int maximumSize
    property bool vertical: false
    property int direction: 1
    readonly property int thickness: 12
    readonly property int dragSize: dragPreview
    property int dragPreview: -1
    property int startSize: 0
    property real startPosition: 0
    property bool dragCancelled: false

    signal sizeRequested(int size)

    acceptedButtons: Qt.LeftButton
    hoverEnabled: true
    preventStealing: true
    cursorShape: vertical ? Qt.SplitVCursor : Qt.SplitHCursor
    activeFocusOnTab: true
    Accessible.role: Accessible.Splitter
    Accessible.name: label
    Accessible.description: vertical
        ? qsTr("Wysokość: %1. Przeciągnij lub użyj strzałek w górę i w dół.").arg(currentSize)
        : qsTr("Szerokość: %1. Przeciągnij lub użyj strzałek w lewo i w prawo.").arg(currentSize)
    Accessible.onIncreaseAction: adjustSize(16)
    Accessible.onDecreaseAction: adjustSize(-16)

    function scenePosition(mouse) {
        const point = mapToItem(null, mouse.x, mouse.y)
        return vertical ? point.y : point.x
    }

    function limit(size) {
        return Math.max(minimumSize, Math.min(maximumSize, Math.round(size)))
    }

    function adjustSize(delta) {
        const size = limit(currentSize + delta)
        if (!pressed && size !== currentSize)
            sizeRequested(size)
    }

    function cancelResize() {
        dragCancelled = true
        dragPreview = -1
    }

    function movementForKey(key) {
        if (key === (vertical ? Qt.Key_Up : Qt.Key_Left))
            return -1
        if (key === (vertical ? Qt.Key_Down : Qt.Key_Right))
            return 1
        return 0
    }

    onPressed: mouse => {
        forceActiveFocus(Qt.MouseFocusReason)
        startSize = currentSize
        startPosition = scenePosition(mouse)
        dragCancelled = false
    }
    onPositionChanged: mouse => {
        if (pressed && !dragCancelled)
            dragPreview = limit(startSize + direction * (scenePosition(mouse) - startPosition))
    }
    onReleased: {
        if (dragPreview >= 0 && dragPreview !== startSize)
            sizeRequested(dragPreview)
        dragPreview = -1
    }
    onCanceled: cancelResize()

    Keys.onShortcutOverride: event => {
        if (movementForKey(event.key) || event.key === Qt.Key_Left || event.key === Qt.Key_Right
                || (pressed && event.key === Qt.Key_Escape))
            event.accepted = true
    }
    Keys.onPressed: event => {
        const movement = movementForKey(event.key)
        if (movement) {
            adjustSize(16 * direction * movement)
            event.accepted = true
        } else if (pressed && event.key === Qt.Key_Escape) {
            cancelResize()
            event.accepted = true
        } else if (event.key === Qt.Key_Left || event.key === Qt.Key_Right) {
            event.accepted = true
        }
    }

    Rectangle {
        anchors.fill: parent
        radius: 4
        color: splitter.containsMouse || splitter.pressed || splitter.activeFocus
            ? "#293e3e" : "transparent"
        border.width: splitter.activeFocus ? 1 : 0
        border.color: splitter.accentColor
    }

    Rectangle {
        anchors.centerIn: parent
        width: splitter.vertical ? 36 : 3
        height: splitter.vertical ? 3 : 36
        radius: 1.5
        color: splitter.containsMouse || splitter.pressed || splitter.activeFocus
            ? splitter.accentColor : splitter.idleColor
    }

    Basic.ToolTip.visible: (containsMouse || activeFocus) && !pressed
    Basic.ToolTip.delay: 600
    Basic.ToolTip.text: Accessible.name + ". " + Accessible.description
}
