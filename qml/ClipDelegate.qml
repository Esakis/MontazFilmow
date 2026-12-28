import QtQuick
import QtQuick.Controls as Controls
import Montaz

Rectangle {
    id: tile
    objectName: "timelineClip"

    required property EditorController controller
    required property var modelData
    required property int track
    required property real viewStartUs
    required property real viewportWidth
    required property real pixelsPerSecond
    required property color textColor
    required property color accentColor

    signal moveUpdated(point scenePosition, real deltaUs, bool forceFree)
    signal moveReleased(point scenePosition, real deltaUs, bool forceFree)
    signal trimDragged(real timeUs, bool disableSnap)
    signal trimDragEnded()
    signal linkMenuRequested(point scenePosition)

    property bool snapDisabled: false
    property bool skipInsertion: false
    property bool dragAlt: false
    readonly property bool gestureHeld: clipBody.pressed || leftEdge.pressed || rightEdge.pressed
    readonly property string clipId: modelData.clipId || ""
    readonly property bool isVideo: track === ClipModel.Video
    readonly property bool isFreezeFrame: isVideo && !!modelData.isFreezeFrame
    readonly property bool independentAudio: track === ClipModel.Music || track === ClipModel.Voice
        || (track === ClipModel.Original && !modelData.linkId)
    property bool contextMenuEnabled: true
    readonly property bool canOpenContextMenu: contextMenuEnabled && !!clipId
        && !controller.trimActive && !controller.moveActive && !controller.relinking

    function requestContextMenu(scenePosition) {
        if ((controller.hasClipGroup && selected) || controller.selectClip(clipId))
            linkMenuRequested(scenePosition)
    }
    readonly property var draft: controller.trimState
    readonly property bool editing: controller.trimActive && !!clipId
        && (draft.clipId === clipId || draft.originalClipId === clipId)
    readonly property real startUs: editing ? draft.exactStartUs : (modelData.exactStartUs ?? 0)
    readonly property real endUs: editing ? draft.exactEndUs : (modelData.exactEndUs ?? 0)
    readonly property real durationUs: endUs - startUs
    readonly property bool selected: controller.selectedClipIds.indexOf(clipId) >= 0 || editing
    readonly property string durationText: qsTr("%1 s").arg(
        (durationUs / 1000000).toLocaleString(Qt.locale("pl_PL"), "f",
            durationUs % 1000000 === 0 ? 0 : 3))
    readonly property string description: (modelData.name || "") + " · " + durationText
    readonly property real committedWidth: ((modelData.exactEndUs ?? 0) - (modelData.exactStartUs ?? 0))
                                         * pixelsPerSecond / 1000000
    readonly property real clipStartX: (startUs - viewStartUs) * pixelsPerSecond / 1000000
    readonly property real clipEndX: (endUs - viewStartUs) * pixelsPerSecond / 1000000
    readonly property real handleWidth: !isFreezeFrame && committedWidth >= 18 ? Math.min(9, committedWidth / 4) : 0

    x: Math.max(0, Math.min(viewportWidth, clipStartX))
    width: Math.max(0, Math.min(viewportWidth, clipEndX) - x)
    radius: 5
    color: isFreezeFrame ? (selected ? "#365e79" : "#233f55")
        : isVideo ? (selected ? "#28514d" : "#24423f")
        : track === ClipModel.Music ? (selected ? "#335681" : "#283e5b")
        : track === ClipModel.Voice ? (selected ? "#6b4936" : "#503a31")
        : (selected ? "#4c416a" : "#3b334e")
    border.width: 1
    border.color: isFreezeFrame ? "#8ac6ef" : isVideo ? "#38635d" : "#5c4d77"
    clip: true
    // A delegate held by a gesture can be out of view while it still has focus.
    activeFocusOnTab: width > 0 || activeFocus
    Rectangle {
        id: transitionMarker
        visible: tile.isVideo && (tile.modelData.transitionKind ?? 0) !== 0
            && tile.clipEndX <= tile.viewportWidth && width > 0
        x: rightEdge.x - width - 2
        y: 2
        z: 2
        width: Math.max(0, Math.min(18, rightEdge.x - leftEdge.width - 4))
        height: 6
        radius: 3
        color: tile.modelData.transitionKind === 4 ? "#c1adeb" : "#8ce0d4"
    }

    Accessible.name: description + (modelData.transitionKind ? " · " + qsTr("Przejście po ujęciu") : "")
    Accessible.description: (independentAudio && !controller.hasClipGroup ? qsTr("Shift i strzałka przesuwają klip o 10 ms. ") : "")
        + (canOpenContextMenu ? qsTr("Shift+F10 otwiera menu klipu. Ctrl+Enter zmienia zaznaczenie klipu.") : "")
    Keys.onShortcutOverride: event => {
        if (event.key === Qt.Key_Menu || (event.key === Qt.Key_F10 && event.modifiers === Qt.ShiftModifier))
            event.accepted = canOpenContextMenu
    }
    Keys.onPressed: event => {
        if (canOpenContextMenu && (event.key === Qt.Key_Menu
                || (event.key === Qt.Key_F10 && event.modifiers === Qt.ShiftModifier))) {
            event.accepted = true
            if (!event.isAutoRepeat)
                requestContextMenu(mapToItem(null, width / 2, height / 2))
            return
        }
        if (canOpenContextMenu && event.modifiers === Qt.ControlModifier
                && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
            event.accepted = true
            if (!event.isAutoRepeat)
                controller.toggleClipSelection(clipId)
            return
        }
        if (event.key === Qt.Key_Return && !controller.trimActive) {
            controller.selectClip(clipId)
            event.accepted = true
            return
        }
        if (!independentAudio || controller.hasClipGroup || controller.trimActive || controller.moveActive
                || event.modifiers !== Qt.ShiftModifier
                || (event.key !== Qt.Key_Left && event.key !== Qt.Key_Right))
            return
        event.accepted = true
        if (!event.isAutoRepeat && controller.beginMove(clipId)) {
            controller.updateMoveBy(event.key === Qt.Key_Left ? -10000 : 10000)
            controller.commitMove()
        }
    }

    function selectAt(scenePosition) {
        const point = tile.parent.mapFromItem(null, scenePosition.x, scenePosition.y)
        tile.forceActiveFocus(Qt.MouseFocusReason)
        controller.selectClip(clipId)
        controller.seekTimeline(viewStartUs * pixelsPerSecond / 1000000, point.x, pixelsPerSecond)
    }

    function sceneTimeOffset(sceneX) {
        return tile.parent.mapFromItem(null, sceneX, 0).x * 1000000 / pixelsPerSecond
    }

    function refreshGesture() {
        if (clipBody.pressed && clipBody.movingClip && controller.moveActive)
            clipBody.refreshMove()
        if (leftEdge.pressed && leftEdge.trimmingDrag && controller.trimActive)
            leftEdge.updateTrim(leftEdge.lastSceneX, tile.snapDisabled)
        if (rightEdge.pressed && rightEdge.trimmingDrag && controller.trimActive)
            rightEdge.updateTrim(rightEdge.lastSceneX, tile.snapDisabled)
    }

    onViewStartUsChanged: Qt.callLater(refreshGesture)
    onPixelsPerSecondChanged: Qt.callLater(refreshGesture)

    component ClipText: Text {
        width: parent.width
        color: tile.textColor
        font.family: "Segoe UI"
        font.pixelSize: 13
        textFormat: Text.PlainText
        elide: Text.ElideRight
    }

    TimelineMediaItem {
        objectName: tile.isVideo ? "timelineThumbnails" : "timelinePeaks"
        anchors.fill: parent
        visible: tile.width >= 8
        media: tile.controller.timelineMedia
        clipId: tile.clipId
        viewStartUs: tile.viewStartUs
        viewportWidth: tile.viewportWidth
        pixelsPerSecond: tile.pixelsPerSecond
    }

    Rectangle {
        id: clipLabel
        readonly property real rightLimit: transitionMarker.visible
            ? Math.min(tile.width - x, transitionMarker.x - 3) : tile.width - x
        x: tile.handleWidth > 0 ? tile.handleWidth + 1 : 3
        y: 1
        width: Math.max(0, rightLimit - x)
        height: 16
        visible: width >= 24
        radius: 2
        color: "#de192225"

        ClipText {
            x: 3
            anchors.verticalCenter: parent.verticalCenter
            width: Math.max(0, parent.width - x - (lengthLabel.visible ? lengthLabel.width + 7 : 3))
            font.weight: Font.DemiBold
            text: tile.modelData.name || ""
        }

        Text {
            id: lengthLabel
            anchors.right: parent.right
            anchors.rightMargin: 3
            anchors.verticalCenter: parent.verticalCenter
            visible: clipLabel.width >= implicitWidth + 65
            font.family: "Segoe UI"
            font.pixelSize: 11
            color: tile.isVideo ? "#b9dcd5" : "#d7caec"
            text: tile.durationText
        }
    }

    MouseArea {
        id: clipBody
        objectName: "clipBody"
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        readonly property bool canMove: tile.isVideo || tile.independentAudio || !!tile.modelData.linkId
        property point pressPosition
        property point lastPosition
        property real pressViewStartUs
        property real pressOffsetUs
        property bool crossedThreshold: false
        property bool movingClip: false
        property bool mouseGesture: false
        property bool toggleSelection: false
        preventStealing: mouseGesture && canMove && !tile.controller.trimActive
        Accessible.name: tile.description

        function scenePosition(mouse) {
            return mapToItem(null, mouse.x, mouse.y)
        }

        function deltaUs(point) {
            return (tile.viewStartUs - pressViewStartUs)
                + (tile.sceneTimeOffset(point.x) - pressOffsetUs)
        }

        function refreshMove() {
            tile.dragAlt = tile.snapDisabled
            tile.moveUpdated(lastPosition, deltaUs(lastPosition), tile.skipInsertion)
        }

        onPressed: mouse => {
            if (mouse.button === Qt.RightButton) {
                mouse.accepted = tile.canOpenContextMenu
                return
            }
            pressPosition = scenePosition(mouse)
            pressViewStartUs = tile.viewStartUs
            pressOffsetUs = tile.sceneTimeOffset(pressPosition.x)
            crossedThreshold = false
            movingClip = false
            toggleSelection = (mouse.modifiers & Qt.ControlModifier) !== 0
            mouseGesture = !toggleSelection && mouse.source === Qt.MouseEventNotSynthesized
        }
        onPositionChanged: mouse => {
            if (!pressed || !mouseGesture || !canMove || tile.controller.trimActive)
                return
            const point = scenePosition(mouse)
            lastPosition = point
            if (!crossedThreshold && Math.max(Math.abs(point.x - pressPosition.x),
                                               Math.abs(point.y - pressPosition.y)) >= 6) {
                crossedThreshold = true
                movingClip = tile.controller.beginMove(tile.clipId)
                if (movingClip)
                    tile.forceActiveFocus(Qt.MouseFocusReason)
            }
            if (movingClip && tile.controller.moveActive) {
                tile.dragAlt = (mouse.modifiers & Qt.AltModifier) !== 0
                tile.moveUpdated(point, deltaUs(point), (mouse.modifiers & Qt.ShiftModifier) !== 0)
            }
        }
        onReleased: mouse => {
            const commit = movingClip && tile.controller.moveActive
            movingClip = false
            mouseGesture = false
            if (commit) {
                const point = scenePosition(mouse)
                tile.dragAlt = (mouse.modifiers & Qt.AltModifier) !== 0
                tile.moveReleased(point, deltaUs(point), (mouse.modifiers & Qt.ShiftModifier) !== 0)
            }
        }
        onCanceled: {
            if (movingClip)
                tile.controller.cancelMove()
            movingClip = false
            mouseGesture = false
        }
        onClicked: mouse => {
            if (mouse.button === Qt.RightButton) {
                tile.forceActiveFocus(Qt.MouseFocusReason)
                tile.requestContextMenu(scenePosition(mouse))
            } else if (toggleSelection) {
                tile.forceActiveFocus(Qt.MouseFocusReason)
                tile.controller.toggleClipSelection(tile.clipId)
            } else if (!crossedThreshold) {
                tile.selectAt(scenePosition(mouse))
            }
        }
    }

    HoverHandler { id: clipHover }

    Controls.ToolTip {
        visible: clipHover.hovered && !tile.controller.moveActive
                 && !leftEdge.containsMouse && !rightEdge.containsMouse
        delay: 500
        text: tile.description
    }

    component EdgeHandle: MouseArea {
        id: handle
        required property bool atEnd
        readonly property int side: atEnd ? EditorController.TrimEnd : EditorController.TrimStart
        readonly property bool highlighted: tile.editing && tile.draft.edge === side
        property real pressX
        property real originalUs
        property real pressViewStartUs
        property real pressOffsetUs
        property real lastSceneX
        property bool trimmingDrag: false
        readonly property real edgeX: atEnd ? tile.clipEndX : tile.clipStartX
        readonly property bool edgeInView: edgeX >= 0 && edgeX <= tile.viewportWidth

        objectName: atEnd ? "clipEndHandle" : "clipStartHandle"
        x: atEnd ? tile.width - width : 0
        width: edgeInView || pressed ? Math.min(tile.width, tile.handleWidth) : 0
        height: tile.height
        enabled: pressed || (width > 0 && !tile.modelData.isStill && !tile.controller.hasClipGroup && !tile.controller.moveActive
                             && (tile.isVideo || tile.independentAudio || !!tile.modelData.linkId))
        acceptedButtons: Qt.LeftButton
        hoverEnabled: true
        preventStealing: true
        cursorShape: enabled ? Qt.SizeHorCursor : Qt.ArrowCursor
        Accessible.name: atEnd ? qsTr("Koniec klipu") : qsTr("Początek klipu")

        function position(mouse) {
            return mapToItem(null, mouse.x, mouse.y)
        }

        function updateTrim(sceneX, disableSnap) {
            lastSceneX = sceneX
            const deltaUs = (tile.viewStartUs - pressViewStartUs)
                + (tile.sceneTimeOffset(sceneX) - pressOffsetUs)
            tile.trimDragged(originalUs + deltaUs, disableSnap)
        }

        onPressed: mouse => {
            if ((mouse.modifiers & Qt.ControlModifier) !== 0) {
                mouse.accepted = false
                return
            }
            pressX = position(mouse).x
            pressViewStartUs = tile.viewStartUs
            pressOffsetUs = tile.sceneTimeOffset(pressX)
            originalUs = atEnd ? tile.endUs : tile.startUs
            trimmingDrag = false
        }
        onPositionChanged: mouse => {
            if (!pressed)
                return
            const sceneX = position(mouse).x
            const delta = sceneX - pressX
            if (!trimmingDrag && Math.abs(delta) >= 3)
                trimmingDrag = tile.controller.beginTrim(tile.clipId, side)
            if (trimmingDrag && tile.controller.trimActive)
                updateTrim(sceneX, (mouse.modifiers & Qt.AltModifier) !== 0)
        }
        onReleased: mouse => {
            if (trimmingDrag && tile.controller.trimActive) {
                updateTrim(position(mouse).x, (mouse.modifiers & Qt.AltModifier) !== 0)
                tile.controller.finishTrimDrag()
                tile.trimDragEnded()
            }
        }
        onCanceled: {
            if (trimmingDrag) {
                tile.controller.cancelTrim()
                tile.trimDragEnded()
            }
        }
        onClicked: mouse => {
            if (!trimmingDrag)
                tile.selectAt(position(mouse))
        }
        onDoubleClicked: mouse => {
            tile.controller.beginTrim(tile.clipId, side)
            mouse.accepted = true
        }

        Rectangle {
            anchors.verticalCenter: parent.verticalCenter
            anchors.left: handle.atEnd ? undefined : parent.left
            anchors.right: handle.atEnd ? parent.right : undefined
            anchors.margins: handle.highlighted ? 0 : 2
            width: Math.min(tile.width, handle.highlighted ? 3 : 2)
            height: handle.highlighted ? tile.height : 18
            visible: handle.highlighted || (handle.enabled && (tile.selected || handle.containsMouse))
            color: handle.highlighted ? "#ffd285" : tile.accentColor
        }
    }

    EdgeHandle { id: leftEdge; atEnd: false }
    EdgeHandle { id: rightEdge; atEnd: true }

    Rectangle {
        anchors.fill: parent
        visible: tile.selected || tile.activeFocus
        radius: tile.radius
        color: "transparent"
        border.width: tile.selected ? 2 : 1
        border.color: tile.activeFocus ? tile.textColor : tile.accentColor
    }
}
