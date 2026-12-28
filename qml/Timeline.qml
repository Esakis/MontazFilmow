import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Item {
    id: timeline
    objectName: "timeline"

    required property EditorController controller
    required property color textColor
    required property color mutedColor
    required property color accentColor
    required property color borderColor
    property Item transportKeys
    property Item headerHost
    property url projectFile
    property url recoveryFile
    property bool srtEnabled: true
    property bool clipClipboardEnabled: true
    property bool editsEnabled: true
    property bool fitTracksToHeight: false
    readonly property bool previewModeBlocked: videoLayerMoveArea !== null
        || viewport.dragging || scrollBar.pressed
    readonly property bool canOpenContextMenu: editsEnabled && !captionInteractionPending && !silenceDialogOpen
        && !sceneDialogOpen && !trackingDialogOpen && !verticalDialogOpen
        && !controller.trimActive && !controller.moveActive && !controller.relinking
    readonly property bool canSplit: canOpenContextMenu && controller.canSplitSelectedClip
    readonly property bool canRemove: editsEnabled && !captionInteractionPending && !silenceDialogOpen
        && !sceneDialogOpen && !trackingDialogOpen && !verticalDialogOpen
        && controller.canRemoveSelectedClip
    readonly property bool canDuplicate: clipClipboardEnabled && canRemove && !controller.hasClipGroup
    readonly property bool canRippleTrim: canOpenContextMenu && controller.canRippleTrimToPlayhead
    readonly property bool canDetectSilence: canOpenContextMenu && !controller.hasClipGroup
        && !controller.detectingSilence && (linkClip.track === ClipModel.Music || linkClip.track === ClipModel.Voice
            || (linkTrack && !!linkClip.linkId))
    readonly property bool canDetectScenes: canOpenContextMenu && !controller.hasClipGroup
        && !controller.detectingScenes && !controller.stabilizing && !controller.selectedVideoLayerClipId
        && linkClip.track === ClipModel.Video && !linkClip.isStill && !linkClip.isFreezeFrame
    readonly property bool canTrackObject: canOpenContextMenu && !controller.hasClipGroup
        && !controller.tracking && !controller.stabilizing && !controller.srtBusy
        && !controller.selectedVideoLayerClipId && linkClip.track === ClipModel.Video
        && !linkClip.isStill && !linkClip.isFreezeFrame
    readonly property bool canReframeVertical: canOpenContextMenu && !controller.hasClipGroup
        && !controller.analyzingVertical && !controller.stabilizing && !controller.srtBusy
        && !controller.selectedVideoLayerClipId && linkClip.track === ClipModel.Video
        && !linkClip.isStill && !linkClip.isFreezeFrame
    readonly property bool editMenuOpen: removeMenu.visible || linkMenu.visible || linkDialog.visible
        || emptyContextMenu.visible || videoLayerMenu.visible || stillLayerDuration.visible
    readonly property bool canPasteClip: clipClipboardEnabled && canOpenContextMenu && controller.hasCopiedClip
        && controller.previewMode === EditorController.Film

    readonly property real labelWidth: 134
    readonly property real rulerHeight: 28
    readonly property bool layered: controller.hasVideoLayers
    readonly property real laneGap: 4
    readonly property real baseLaneHeight: layered ? 24 : 36
    readonly property real baseAudioLaneHeight: layered ? 24 : 34
    readonly property real trackHeightAdjustment: fitTracksToHeight
        ? Math.max(-6, Math.floor((height - implicitHeight) / 4)) : 0
    readonly property real laneHeight: baseLaneHeight + trackHeightAdjustment
    readonly property real audioLaneHeight: baseAudioLaneHeight + trackHeightAdjustment
    readonly property real videoLayerHeight: 18
    readonly property real videoLayerStep: videoLayerHeight + laneGap
    readonly property real videoY: rulerHeight + (layered ? 2 * videoLayerStep : 0)
    readonly property real originalY: videoY + laneHeight + laneGap
    readonly property real musicY: originalY + laneHeight + laneGap
    readonly property real voiceY: musicY + audioLaneHeight + laneGap
    readonly property real captionsY: voiceY + audioLaneHeight + laneGap
    readonly property real captionsHeight: 24
    readonly property bool transcriptionDialogOpen: transcriptionDialog.visible
    readonly property bool silenceDialogOpen: silenceDialog.visible
    readonly property bool sceneDialogOpen: sceneDialog.visible
    readonly property bool trackingDialogOpen: trackingDialog.visible
    readonly property bool verticalDialogOpen: verticalDialog.visible
    readonly property bool captionInteractionPending: captions.interactionPending || captionMenu.visible
        || transcriptionDialogOpen
    readonly property real scrollbarSpace: 13
    implicitHeight: editToolbar.height + videoY + 2 * (baseLaneHeight + laneGap)
        + 2 * (baseAudioLaneHeight + laneGap) + captionsHeight + scrollbarSpace
        + (headerHost ? 0 : zoomControls.height)
    property real pixelsPerSecond: 52
    readonly property real viewStartUs: viewport.contentX * 1000000 / pixelsPerSecond
    readonly property real viewEndUs: viewStartUs + viewport.width * 1000000 / pixelsPerSecond
    readonly property real mediaViewportWidth: viewport.width
    readonly property var rulerTicks: timelineScale.ticks(viewStartUs, viewport.width, pixelsPerSecond)
    readonly property int tickCount: rulerTicks.length
    property int modelRevision: 0
    readonly property var transitionKinds: controller.videoTransitionKinds
    readonly property var moveDraft: controller.moveState
    readonly property var linkClip: controller.selectedClip
    readonly property bool linkTrack: linkClip.track === ClipModel.Video || linkClip.track === ClipModel.Original
    readonly property bool canOpenLinkMenu: linkTrack && canOpenContextMenu && !controller.hasClipGroup
    property bool overMoveTarget: false
    property var movePointer: null
    property MouseArea videoLayerMoveArea: null
    property real trimPointerUs: NaN
    property real submittedTrimUs: NaN
    property var trimSnap: ({})
    property bool snapDisabled: false
    property bool skipInsertion: false
    property bool changingScale: false
    readonly property var snap: controller.trimActive ? trimSnap
        : controller.moveActive && overMoveTarget ? moveDraft : ({})
    readonly property real snapPositionX: timelineScale.positionAt(snap.snapUs ?? -1, viewStartUs, pixelsPerSecond)

    TimelineScale {
        id: timelineScale
        objectName: "timelineScale"
    }

    function toPixels(deltaUs) {
        return timelineScale.positionAt(deltaUs, 0, pixelsPerSecond)
    }

    function closeTranscriptionDialog() {
        if (transcriptionDialog.visible)
            transcriptionDialog.close()
    }

    function closeSilenceDialog() {
        if (silenceDialog.visible)
            silenceDialog.close()
    }

    function openSilenceDialog() {
        if (canDetectSilence)
            silenceDialog.openFor(controller.selectedClipId, linkTrack)
    }

    function closeSceneDialog() {
        if (sceneDialog.visible)
            sceneDialog.close()
    }

    function openSceneDialog() {
        if (canDetectScenes)
            sceneDialog.openFor(controller.selectedClipId)
    }

    function closeTrackingDialog() {
        if (trackingDialog.visible)
            trackingDialog.close()
    }

    function openTrackingDialog() {
        if (canTrackObject)
            trackingDialog.openFor(controller.selectedClipId)
    }

    function closeVerticalDialog() {
        if (verticalDialog.visible)
            verticalDialog.close()
    }

    function openVerticalDialog() {
        if (canReframeVertical)
            verticalDialog.openFor(controller.selectedClipId)
    }

    function openTranscriptionDialog() {
        if (controller.transcribing)
            return
        controller.transcribeClip(controller.selectedVideoLayerClipId || controller.selectedClipId)
        transcriptionDialog.open()
    }

    function cancelVideoLayerMove() {
        if (!videoLayerMoveArea)
            return false
        videoLayerMoveArea.cancelMove()
        return true
    }

    function cancelCaptionGesture() {
        captions.cancelGesture()
    }

    function scrollBy(pixels) {
        viewport.cancelFlick()
        viewport.contentX = Math.max(0, Math.min(viewport.contentX + pixels,
                                                 viewport.contentWidth - viewport.width))
    }

    function zoomAt(x, steps) {
        const oldScale = pixelsPerSecond
        const newScale = timelineScale.zoomScale(oldScale, steps)
        if (newScale === oldScale)
            return
        const start = viewStartUs
        const anchor = Math.max(0, Math.min(x, viewport.width))
        const maxStart = controller.timelineDurationUs + (16 - viewport.width) * 1000000 / newScale
        viewport.cancelFlick()
        changingScale = true
        pixelsPerSecond = newScale
        viewport.contentX = toPixels(timelineScale.zoomStartUs(start, anchor, oldScale, newScale, maxStart))
        changingScale = false
    }

    function updateMoveAt(scenePosition, fromLibrary, deltaUs, forceFree, disableSnap) {
        if (!controller.moveActive)
            return false
        movePointer = { position: scenePosition, fromLibrary: fromLibrary, deltaUs: deltaUs }
        skipInsertion = !!forceFree
        snapDisabled = !!disableSnap
        const point = viewport.mapFromItem(null, scenePosition.x, scenePosition.y)
        const insideWidth = point.x >= 0 && point.x <= viewport.width
        const audioTrack = point.y >= musicY && point.y < musicY + audioLaneHeight ? ClipModel.Music
            : point.y >= voiceY && point.y < voiceY + audioLaneHeight ? ClipModel.Voice : -1
        if (fromLibrary && insideWidth && audioTrack >= 0) {
            overMoveTarget = true
            const timeUs = timelineScale.timeAt(viewStartUs, point.x, pixelsPerSecond)
            return controller.updateAudioDrop(audioTrack, timeUs)
        }
        if (!fromLibrary && moveDraft.group) {
            overMoveTarget = insideWidth && (audioTrack >= 0
                || (point.y >= videoY && point.y < originalY + laneHeight))
            return overMoveTarget && controller.updateMoveBy(deltaUs)
        }
        if (!fromLibrary && (moveDraft.track === ClipModel.Original
                || moveDraft.track === ClipModel.Music || moveDraft.track === ClipModel.Voice)) {
            const original = point.y >= originalY && point.y < originalY + laneHeight
            overMoveTarget = insideWidth && (moveDraft.track === ClipModel.Original
                ? original : audioTrack === moveDraft.track)
            if (!overMoveTarget)
                return false
            return snapDisabled ? controller.updateMoveBy(deltaUs)
                                : controller.updateMoveWithSnap(deltaUs, pixelsPerSecond)
        }
        const videoBottom = videoY + laneHeight
        const bottom = fromLibrary ? videoBottom : videoBottom + laneGap + laneHeight
        overMoveTarget = insideWidth && (!fromLibrary || moveDraft.libraryVideo)
                         && point.y >= videoY && point.y < bottom
        if (!overMoveTarget)
            return false

        const timeUs = timelineScale.timeAt(viewStartUs, point.x, pixelsPerSecond)
        if (!skipInsertion && point.y < videoBottom) {
            const target = controller.moveInsertionTarget(timeUs)
            if (toPixels(target.distanceUs) <= 8)
                return controller.updateMove(0, true, target.beforeVideoId)
        }
        if (fromLibrary)
            return controller.updateMove(timeUs, false, "")
        return snapDisabled ? controller.updateMoveBy(deltaUs)
                            : controller.updateMoveWithSnap(deltaUs, pixelsPerSecond)
    }

    function finishMoveAt(scenePosition, fromLibrary, deltaUs, forceFree, disableSnap) {
        if (!controller.moveActive)
            return
        updateMoveAt(scenePosition, fromLibrary, deltaUs, forceFree, disableSnap)
        if (overMoveTarget)
            controller.commitMove()
        else
            controller.cancelMove()
    }

    function refreshMove() {
        if (movePointer)
            updateMoveAt(movePointer.position, movePointer.fromLibrary, movePointer.deltaUs,
                         skipInsertion, snapDisabled)
    }

    function updateTrimAt(timeUs, disableSnap) {
        if (!controller.trimActive)
            return
        trimPointerUs = timeUs
        snapDisabled = disableSnap
        trimSnap = snapDisabled ? ({}) : controller.trimSnapTarget(timeUs, pixelsPerSecond)
        const targetUs = trimSnap.snapUs ?? timeUs
        if (targetUs !== submittedTrimUs) {
            controller.dragTrim(targetUs)
            submittedTrimUs = targetUs
        }
    }

    function clearTrimDrag() {
        trimPointerUs = NaN
        submittedTrimUs = NaN
        trimSnap = ({})
    }

    function modifierChanged(key, pressed) {
        if (key === Qt.Key_Alt)
            snapDisabled = pressed
        else if (key === Qt.Key_Shift)
            skipInsertion = pressed
        else
            return
        if (movePointer)
            refreshMove()
        else if (key === Qt.Key_Alt && !isNaN(trimPointerUs))
            updateTrimAt(trimPointerUs, snapDisabled)
    }

    function refreshLibraryMove() {
        if (movePointer && movePointer.fromLibrary)
            refreshMove()
    }

    function updateMediaViewport() {
        if (controller)
            controller.timelineMedia.setViewport(viewStartUs, mediaViewportWidth, pixelsPerSecond)
    }

    Component.onCompleted: updateMediaViewport()
    onMediaViewportWidthChanged: updateMediaViewport()
    onViewStartUsChanged: {
        updateMediaViewport()
        Qt.callLater(refreshLibraryMove)
    }
    onPixelsPerSecondChanged: {
        updateMediaViewport()
        Qt.callLater(refreshLibraryMove)
    }

    function visibleClipIds(track, revision) {
        const clips = controller.clipModel.clipsInRange(track, Math.floor(viewStartUs), Math.ceil(viewEndUs))
        const selected = new Set(controller.selectedClipIds)
        const ids = new Set()
        const occupiedPixels = new Set()
        for (const clip of clips) {
            const startX = toPixels(clip.exactStartUs - viewStartUs)
            const endX = toPixels(clip.exactEndUs - viewStartUs)
            if (endX <= 0 || startX >= viewport.width)
                continue
            // Bardzo krótkie klipy mogą dzielić ten sam piksel widoku.
            if (!selected.has(clip.clipId) && endX - startX < 1) {
                const pixel = Math.floor(Math.max(0, startX))
                if (occupiedPixels.has(pixel))
                    continue
                occupiedPixels.add(pixel)
            }
            ids.add(clip.clipId)
        }
        if (controller.trimActive) {
            const draft = controller.trimState
            const id = draft.audio ? (track === draft.track ? draft.clipId : "")
                : track === ClipModel.Video ? draft.clipId : track === ClipModel.Original ? draft.originalClipId : ""
            if (id && draft.exactEndUs > viewStartUs && draft.exactStartUs < viewEndUs)
                ids.add(id)
        }
        return ids
    }

    function clipData(clipId, revision) {
        const clip = controller.clipModel.clipById(clipId)
        if (clip.track === ClipModel.Video)
            clip.transitionKind = transitionKinds[clipId] || 0
        return clip
    }

    function revealAppendedClip() {
        const clip = controller.selectedClip
        if (!clip.clipId)
            return
        const endX = toPixels(clip.exactEndUs - viewStartUs)
        const startX = toPixels(clip.exactStartUs - viewStartUs)
        if (endX <= 0 || startX >= viewport.width
                || (endX - startX <= viewport.width && (startX < 0 || endX > viewport.width)))
            scrollBy(Math.min(startX, endX + 16 - viewport.width))
    }

    Connections {
        target: timeline.controller
        function onTimelineChanged() {
            ++timeline.modelRevision
            Qt.callLater(timeline.revealAppendedClip)
        }
        function onMoveChanged() {
            if (!timeline.controller.moveActive) {
                timeline.overMoveTarget = false
                timeline.movePointer = null
            }
        }
        function onTrimChanged() {
            if (!timeline.controller.trimActive)
                timeline.clearTrimDrag()
        }
    }

    component TimelineText: Text {
        color: timeline.textColor
        font.family: "Segoe UI"
        font.pixelSize: 13
        textFormat: Text.PlainText
    }

    component TrackLabel: Rectangle {
        property alias text: caption.text
        property color mark
        property int captionRightMargin: 8

        width: timeline.labelWidth - 8
        height: timeline.laneHeight
        radius: 5
        color: "#242a32"

        Rectangle {
            x: 8
            anchors.verticalCenter: parent.verticalCenter
            width: 3
            height: 16
            radius: 1.5
            color: parent.mark
        }

        TimelineText {
            id: caption
            anchors.left: parent.left
            anchors.leftMargin: 18
            anchors.right: parent.right
            anchors.rightMargin: parent.captionRightMargin
            anchors.verticalCenter: parent.verticalCenter
            elide: Text.ElideRight
            color: timeline.mutedColor
            font.weight: Font.DemiBold
        }
    }

    component VideoLayerLane: Rectangle {
        id: layerLane
        required property int laneNumber
        width: viewport.width
        height: timeline.videoLayerHeight
        color: "#202630"
        clip: true

        Repeater {
            model: {
                const revision = timeline.controller.documentRevision
                return timeline.controller.videoLayerClips(layerLane.laneNumber)
            }

            delegate: Rectangle {
                id: layerClip
                required property var modelData
                readonly property bool selected: timeline.controller.selectedVideoLayerClipId === modelData.clipId
                readonly property var draft: timeline.controller.trimState
                readonly property bool editing: timeline.controller.trimActive && draft.clipId === modelData.clipId
                readonly property real startUs: editing ? draft.exactStartUs : modelData.startUs
                readonly property real endUs: editing ? draft.exactEndUs : modelData.endUs
                property real pressX: 0
                property real offsetX: 0
                x: timeline.toPixels(startUs - timeline.viewStartUs) + offsetX
                y: 1
                width: Math.max(4, timeline.toPixels(endUs - startUs))
                height: layerLane.height - 2
                radius: 3
                color: selected ? "#365d8a" : "#284461"
                border.color: selected ? "#bcdbff" : "#6587ad"
                activeFocusOnTab: x < layerLane.width && x + width > 0
                Accessible.name: modelData.name
                Accessible.selected: selected
                Accessible.description: qsTr("Enter zaznacza klip. Shift+F10 otwiera jego menu.")

                function openMenu(x, y) {
                    videoLayerMenu.clipData = modelData
                    const point = mapToItem(timeline, x, y)
                    videoLayerMenu.popup(timeline, point.x, point.y)
                }

                Keys.onShortcutOverride: event => {
                    if (event.key === Qt.Key_Menu || (event.key === Qt.Key_F10 && event.modifiers === Qt.ShiftModifier))
                        event.accepted = timeline.canOpenContextMenu
                }
                Keys.onPressed: event => {
                    const menuKey = event.key === Qt.Key_Menu
                        || (event.key === Qt.Key_F10 && event.modifiers === Qt.ShiftModifier)
                    if (!timeline.canOpenContextMenu || (!menuKey && event.key !== Qt.Key_Return
                            && event.key !== Qt.Key_Enter))
                        return
                    event.accepted = true
                    if (!event.isAutoRepeat && timeline.controller.selectVideoLayerClip(modelData.clipId) && menuKey)
                        openMenu(Math.max(0, -x), height)
                }

                TimelineText {
                    anchors.fill: parent
                    anchors.leftMargin: 5
                    anchors.rightMargin: 3
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                    font.pixelSize: 11
                    text: layerClip.modelData.name
                }

                MouseArea {
                    id: layerMouse
                    property bool moveCanceled: false
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    enabled: timeline.canOpenContextMenu
                    preventStealing: true

                    function cancelMove() {
                        moveCanceled = true
                        layerClip.offsetX = 0
                    }

                    onPressed: mouse => {
                        if (!timeline.controller.selectVideoLayerClip(layerClip.modelData.clipId)) {
                            mouse.accepted = false
                            return
                        }
                        layerClip.forceActiveFocus(Qt.MouseFocusReason)
                        if (mouse.button === Qt.LeftButton) {
                            moveCanceled = false
                            layerClip.pressX = mapToItem(layerLane, mouse.x, mouse.y).x
                            timeline.videoLayerMoveArea = layerMouse
                        }
                    }
                    onPositionChanged: mouse => {
                        if (moveCanceled || !(pressedButtons & Qt.LeftButton))
                            return
                        const delta = mapToItem(layerLane, mouse.x, mouse.y).x - layerClip.pressX
                        layerClip.offsetX = Math.abs(delta) < 3 ? 0
                            : Math.max(-timeline.toPixels(layerClip.modelData.startUs), delta)
                    }
                    onCanceled: {
                        layerClip.offsetX = 0
                        if (timeline.videoLayerMoveArea === layerMouse)
                            timeline.videoLayerMoveArea = null
                    }
                    onReleased: mouse => {
                        if (mouse.button === Qt.RightButton) {
                            if (timeline.videoLayerMoveArea !== layerMouse)
                                layerClip.openMenu(mouse.x, mouse.y)
                            return
                        }
                        if (timeline.videoLayerMoveArea === layerMouse)
                            timeline.videoLayerMoveArea = null
                        const data = layerClip.modelData
                        const delta = layerClip.offsetX
                        layerClip.offsetX = 0
                        if (moveCanceled)
                            return
                        if (delta) {
                            timeline.controller.moveVideoLayerClip(data.clipId, Math.max(0,
                                Math.round(data.startUs + delta * 1000000 / timeline.pixelsPerSecond)))
                        } else {
                            timeline.controller.seekTimeline(viewport.contentX, layerClip.pressX,
                                                             timeline.pixelsPerSecond)
                        }
                    }
                }
            }
        }
    }

    component ClipLane: AudioTrack {
        id: lane
        readonly property var visibleIds: timeline.visibleClipIds(track, timeline.modelRevision)
        property string grabbedClipId: ""

        function syncClips() {
            if (!delegates || !visibleIds)
                return
            const wanted = new Set(visibleIds)
            for (let i = delegates.count - 1; i >= 0; --i) {
                const clipId = delegates.get(i).visibleClipId
                if (!wanted.delete(clipId) && clipId !== grabbedClipId)
                    delegates.remove(i)
            }
            for (const clipId of wanted)
                delegates.append({ visibleClipId: clipId })
        }

        onVisibleIdsChanged: {
            if (timeline.changingScale)
                Qt.callLater(syncClips)
            else
                syncClips()
        }
        Component.onCompleted: syncClips()

        ListModel { id: delegates }

        width: viewport.width
        height: independentAudio ? timeline.audioLaneHeight : timeline.laneHeight
        borderColor: timeline.borderColor
        dropHighlighted: independentAudio && timeline.overMoveTarget && timeline.moveDraft.track === track

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton
            onClicked: mouse => timeline.controller.seekTimeline(
                viewport.contentX, mouse.x, timeline.pixelsPerSecond)
        }

        Repeater {
            model: delegates

            delegate: ClipDelegate {
                required property string visibleClipId
                modelData: timeline.clipData(visibleClipId, timeline.modelRevision)
                controller: timeline.controller
                track: lane.track
                viewStartUs: timeline.viewStartUs
                viewportWidth: lane.width
                pixelsPerSecond: timeline.pixelsPerSecond
                textColor: timeline.textColor
                accentColor: timeline.accentColor
                contextMenuEnabled: timeline.canOpenContextMenu
                snapDisabled: timeline.snapDisabled
                skipInsertion: timeline.skipInsertion
                y: 1
                height: lane.height - 2
                onGestureHeldChanged: {
                    if (gestureHeld)
                        lane.grabbedClipId = visibleClipId
                    else
                        Qt.callLater(releasePin)
                }
                function releasePin() {
                    if (!gestureHeld && lane.grabbedClipId === visibleClipId) {
                        lane.grabbedClipId = ""
                        lane.syncClips()
                    }
                }
                onMoveUpdated: (position, delta, forceFree) =>
                    timeline.updateMoveAt(position, false, delta, forceFree, dragAlt)
                onMoveReleased: (position, delta, forceFree) =>
                    timeline.finishMoveAt(position, false, delta, forceFree, dragAlt)
                onTrimDragged: (timeUs, disableSnap) => timeline.updateTrimAt(timeUs, disableSnap)
                onTrimDragEnded: timeline.clearTrimDrag()
                Keys.forwardTo: timeline.transportKeys ? [timeline.transportKeys] : []
                onLinkMenuRequested: scenePosition => {
                    if (timeline.canOpenContextMenu) {
                        const point = timeline.mapFromItem(null, scenePosition.x, scenePosition.y)
                        linkMenu.clipContext = true
                        linkMenu.popup(timeline, point.x, point.y)
                    }
                }
            }
        }
    }

    component TimelineButton: Basic.Button {
        id: button
        implicitHeight: 28
        focusPolicy: Qt.StrongFocus
        hoverEnabled: true
        padding: 3
        font.family: "Segoe UI"
        font.pixelSize: 13
        font.weight: Font.DemiBold
        Accessible.name: text
        property string shortcutHelp: ""
        readonly property string helpText: shortcutHelp || Accessible.description
            || (Accessible.name === text ? "" : Accessible.name)
        Basic.ToolTip.visible: helpText.length > 0 && (hovered || visualFocus)
        Basic.ToolTip.delay: 450
        Basic.ToolTip.text: helpText
        Keys.onShortcutOverride: event => {
            if (visualFocus && event.key === Qt.Key_Space)
                event.accepted = true
        }

        contentItem: Text {
            text: button.text
            font: button.font
            textFormat: Text.PlainText
            color: button.enabled ? timeline.textColor : timeline.mutedColor
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }

        background: Rectangle {
            radius: 5
            color: !button.enabled ? "#1a1e24"
                   : button.down ? "#293e3e" : button.hovered ? "#303942" : "#242b33"
            border.width: button.visualFocus ? 2 : 1
            border.color: button.visualFocus ? timeline.textColor : timeline.borderColor
        }
    }

    component EditButton: TimelineButton {
        Accessible.description: shortcutHelp
        Keys.onShortcutOverride: event => {
            if (event.key === Qt.Key_Space)
                event.accepted = true
        }
        Keys.onReturnPressed: clicked()
        Keys.onEnterPressed: clicked()
    }

    component TimelineMenuItem: Basic.MenuItem {
        id: item
        property string shortcutHint: ""
        readonly property color disabledTextColor: "#82909f"
        implicitHeight: 34
        leftPadding: 10
        rightPadding: 10
        hoverEnabled: item.enabled
        Accessible.name: text
        Basic.ToolTip.visible: actionLabel.truncated && (hovered || visualFocus)
        Basic.ToolTip.delay: 450
        Basic.ToolTip.text: item.text

        contentItem: Item {
            implicitWidth: actionLabel.implicitWidth + hint.implicitWidth + 18
            implicitHeight: actionLabel.implicitHeight

            TimelineText {
                id: actionLabel
                anchors.left: parent.left
                anchors.right: hint.left
                anchors.rightMargin: item.shortcutHint.length ? 18 : 0
                anchors.verticalCenter: parent.verticalCenter
                elide: Text.ElideRight
                color: item.enabled ? timeline.textColor : item.disabledTextColor
                text: item.text
            }

            TimelineText {
                id: hint
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                color: item.enabled ? timeline.mutedColor : item.disabledTextColor
                text: item.shortcutHint
            }
        }

        background: Rectangle {
            radius: 4
            color: !item.enabled ? "transparent"
                   : item.down ? "#2a4946" : item.highlighted || item.hovered ? "#293e3e" : "transparent"
            border.width: item.enabled && (item.highlighted || item.visualFocus) ? 1 : 0
            border.color: timeline.accentColor
        }
    }

    Row {
        id: editToolbar
        objectName: "timelineEditToolbar"
        height: 30
        topPadding: 1
        Accessible.role: Accessible.ToolBar
        Accessible.name: qsTr("Narzędzia montażu")
        spacing: 4

        EditButton {
            objectName: "splitButton"
            width: implicitWidth + 14
            text: qsTr("Podziel")
            shortcutHelp: qsTr("Podziel przy kursorze (S)")
            enabled: timeline.canSplit
            onClicked: timeline.controller.splitSelectedClip()
        }

        EditButton {
            objectName: "timelineTrimBeforeButton"
            width: implicitWidth + 14
            text: qsTr("Usuń przed (Q)")
            shortcutHelp: qsTr("Usuń fragment przed kursorem (Q). Luka domyka się na głównej osi czasu.")
            enabled: timeline.canRippleTrim
            onClicked: timeline.controller.rippleTrimToPlayhead(true)
        }

        EditButton {
            objectName: "timelineTrimAfterButton"
            width: implicitWidth + 14
            text: qsTr("Usuń od (W)")
            shortcutHelp: qsTr("Usuń fragment od kursora (W). Luka domyka się na głównej osi czasu.")
            enabled: timeline.canRippleTrim
            onClicked: timeline.controller.rippleTrimToPlayhead(false)
        }

        EditButton {
            objectName: "timelineDuplicateButton"
            width: implicitWidth + 14
            text: qsTr("Duplikuj")
            shortcutHelp: qsTr("Duplikuj klip (Ctrl+D)")
            enabled: timeline.canDuplicate
            onClicked: timeline.controller.duplicateSelectedClip()
        }

        EditButton {
            objectName: "timelineDeleteButton"
            width: implicitWidth + 14
            text: qsTr("Usuń")
            shortcutHelp: qsTr("Usuń zaznaczenie z pozostawieniem luki (Delete)")
            enabled: timeline.canRemove
            onClicked: timeline.controller.removeSelectedClip(false)
        }

        EditButton {
            objectName: "timelineClearGroupButton"
            width: implicitWidth + 14
            text: qsTr("Wyczyść grupę")
            shortcutHelp: qsTr("Wyczyść zaznaczenie grupy. Ctrl+klik lub Ctrl+Enter zmienia zaznaczenie klipu.")
            enabled: timeline.canOpenContextMenu && timeline.controller.hasClipGroup
            onClicked: timeline.controller.selectClip("")
        }

        EditButton {
            id: removeButton
            objectName: "removeMenuButton"
            width: implicitWidth + 14
            text: qsTr("Edycja ▾")
            Accessible.name: qsTr("Opcje edycji klipu")
            Accessible.description: qsTr("Pokaż dostępne operacje montażu dla zaznaczenia.")
            enabled: timeline.canRemove || timeline.canPasteClip || timeline.canDetectScenes
                || timeline.canTrackObject || timeline.canReframeVertical
            onClicked: removeMenu.open()

            Basic.Menu {
                id: removeMenu
                objectName: "removeMenu"
                popupType: Basic.Popup.Item
                focus: true
                y: removeButton.height + 2
                padding: 4
                width: Math.max(300, Math.max(keepGap.implicitWidth, closeGap.implicitWidth,
                                             trimStart.implicitWidth, trimEnd.implicitWidth)
                                + leftPadding + rightPadding)

                background: Rectangle {
                    radius: 5
                    color: "#1d2128"
                    border.color: timeline.borderColor
                }

                TimelineMenuItem {
                    objectName: "copyClipAction"
                    text: qsTr("Kopiuj klip")
                    shortcutHint: qsTr("Ctrl+C")
                    enabled: timeline.canDuplicate
                    onTriggered: timeline.controller.copySelectedClip()
                }

                TimelineMenuItem {
                    objectName: "pasteClipAction"
                    text: qsTr("Wklej klip")
                    shortcutHint: qsTr("Ctrl+V")
                    enabled: timeline.canPasteClip
                    onTriggered: timeline.controller.pasteClip()
                }

                TimelineMenuItem {
                    objectName: "duplicateClipAction"
                    text: qsTr("Duplikuj klip")
                    shortcutHint: qsTr("Ctrl+D")
                    enabled: timeline.canDuplicate
                    onTriggered: timeline.controller.duplicateSelectedClip()
                }

                Basic.MenuSeparator {}

                TimelineMenuItem {
                    id: keepGap
                    objectName: "removeClipAction"
                    text: qsTr("Usuń z pozostawieniem luki")
                    shortcutHint: qsTr("Delete")
                    enabled: timeline.canRemove
                    onTriggered: timeline.controller.removeSelectedClip(false)
                }

                TimelineMenuItem {
                    id: closeGap
                    objectName: "removeAndCloseGapAction"
                    text: qsTr("Usuń i domknij lukę")
                    shortcutHint: qsTr("Shift+Delete")
                    enabled: timeline.canRemove
                    onTriggered: timeline.controller.removeSelectedClip(true)
                }

                TimelineMenuItem {
                    id: trimStart
                    objectName: "rippleTrimStartAction"
                    text: qsTr("Usuń przed kursorem")
                    Accessible.description: qsTr("Domyka lukę na głównej ścieżce obrazu. Klipy na niezależnych ścieżkach zachowują swoje pozycje.")
                    shortcutHint: qsTr("Q")
                    enabled: timeline.canRippleTrim
                    onTriggered: timeline.controller.rippleTrimToPlayhead(true)
                }

                TimelineMenuItem {
                    id: trimEnd
                    objectName: "rippleTrimEndAction"
                    text: qsTr("Usuń od kursora")
                    Accessible.description: qsTr("Domyka lukę na głównej ścieżce obrazu. Klipy na niezależnych ścieżkach zachowują swoje pozycje.")
                    shortcutHint: qsTr("W")
                    enabled: timeline.canRippleTrim
                    onTriggered: timeline.controller.rippleTrimToPlayhead(false)
                }

                Basic.MenuSeparator {}

                TimelineMenuItem {
                    objectName: "silenceAction"
                    text: qsTr("Wykryj ciszę…")
                    enabled: timeline.canDetectSilence
                    onTriggered: Qt.callLater(timeline.openSilenceDialog)
                }

                TimelineMenuItem {
                    objectName: "sceneAction"
                    text: qsTr("Wykryj sceny…")
                    enabled: timeline.canDetectScenes
                    onTriggered: Qt.callLater(timeline.openSceneDialog)
                }

                TimelineMenuItem {
                    objectName: "trackingAction"
                    text: qsTr("Śledź obiekt…")
                    enabled: timeline.canTrackObject
                    onTriggered: Qt.callLater(timeline.openTrackingDialog)
                }

                TimelineMenuItem {
                    objectName: "verticalAction"
                    text: qsTr("Kadruj do pionu…")
                    enabled: timeline.canReframeVertical
                    onTriggered: Qt.callLater(timeline.openVerticalDialog)
                }
            }
        }
    }

    Repeater {
        model: timeline.layered ? [3, 2] : []

        delegate: TrackLabel {
            required property int modelData
            y: viewport.y + timeline.rulerHeight + (3 - modelData) * timeline.videoLayerStep
            height: timeline.videoLayerHeight
            mark: "#92b8ec"
            text: "V" + modelData
        }
    }

    TrackLabel {
        y: viewport.y + timeline.videoY
        mark: timeline.accentColor
        text: timeline.layered ? qsTr("V1 · Obraz") : qsTr("Obraz")
    }

    TrackLabel {
        y: viewport.y + timeline.originalY
        mark: "#bca4e5"
        text: qsTr("Dźwięk filmu")
    }

    TrackLabel {
        y: viewport.y + timeline.musicY
        height: timeline.audioLaneHeight
        mark: musicLane.trackColor
        text: qsTr("Muzyka")
    }

    TrackLabel {
        y: viewport.y + timeline.voiceY
        height: timeline.audioLaneHeight
        mark: voiceLane.trackColor
        text: qsTr("Lektor")
    }

    TrackLabel {
        objectName: "captionsTrackLabel"
        y: viewport.y + timeline.captionsY
        height: timeline.captionsHeight
        mark: captions.cueBorder
        text: qsTr("Napisy")
        captionRightMargin: 58

        Row {
            anchors.right: parent.right
            anchors.rightMargin: 2
            anchors.verticalCenter: parent.verticalCenter
            spacing: 3

            TimelineButton {
                objectName: "addCueButton"
                height: 22
                width: 25
                text: qsTr("+")
                Accessible.name: qsTr("Dodaj napis przy kursorze")
                enabled: captions.editable
                Keys.onShortcutOverride: event => {
                    if (event.key === Qt.Key_Space)
                        event.accepted = true
                }
                Keys.onReturnPressed: clicked()
                Keys.onEnterPressed: clicked()
                onClicked: captions.add()
            }

            TimelineButton {
                id: captionMenuButton
                objectName: "cueMenuButton"
                height: 22
                width: 25
                text: qsTr("▾")
                Accessible.name: qsTr("Opcje napisów")
                enabled: captions.editable
                Keys.onShortcutOverride: event => {
                    if (event.key === Qt.Key_Space)
                        event.accepted = true
                }
                Keys.onReturnPressed: clicked()
                Keys.onEnterPressed: clicked()
                onClicked: captionMenu.popup(captionMenuButton, 0, -captionMenu.height)
            }
        }
    }

    Basic.Menu {
        id: captionMenu
        objectName: "cueMenu"
        popupType: Basic.Popup.Item
        focus: true
        width: 274
        padding: 4
        background: Rectangle {
            radius: 5
            color: "#1d2128"
            border.color: timeline.borderColor
        }

        TimelineMenuItem {
            objectName: "editCueAction"
            text: qsTr("Edytuj napis")
            enabled: !!timeline.controller.selectedCueId
            onTriggered: Qt.callLater(captions.edit)
        }
        TimelineMenuItem {
            objectName: "pinCueAction"
            text: qsTr("Przypnij do ujęcia…")
            enabled: !!timeline.controller.selectedCueId && !timeline.controller.selectedCue.anchorClipId
            onTriggered: Qt.callLater(captions.chooseAnchor)
        }
        TimelineMenuItem {
            objectName: "unpinCueAction"
            text: qsTr("Odepnij od ujęcia")
            enabled: !!timeline.controller.selectedCue.anchorClipId
            onTriggered: timeline.controller.unpinCue(timeline.controller.selectedCueId)
        }
        TimelineMenuItem {
            objectName: "splitCueAction"
            text: qsTr("Podziel przy kursorze")
            shortcutHint: qsTr("S")
            enabled: timeline.controller.canSplitSelectedCue
            onTriggered: timeline.controller.splitSelectedCue()
        }
        TimelineMenuItem {
            objectName: "removeCueAction"
            text: qsTr("Usuń napis")
            shortcutHint: qsTr("Delete")
            enabled: !!timeline.controller.selectedCueId
            onTriggered: timeline.controller.removeSelectedCue()
        }
        TimelineMenuItem {
            objectName: "chooseCueAction"
            text: qsTr("Wybierz napis w widoku…")
            enabled: captions.visibleCues.length > 0
            onTriggered: Qt.callLater(captions.choose)
        }
        TimelineMenuItem {
            objectName: "importSrtAction"
            text: qsTr("Importuj SRT…")
            enabled: captions.canUseSrt
            onTriggered: Qt.callLater(captions.chooseImportSrt)
        }
        TimelineMenuItem {
            objectName: "saveSrtAction"
            text: qsTr("Zapisz SRT…")
            enabled: captions.canUseSrt
            Accessible.description: qsTr("Zapisuje tekst i czasy. Styl napisów pozostaje w projekcie.")
            onTriggered: Qt.callLater(captions.chooseSaveSrt)
        }
        TimelineMenuItem {
            objectName: "transcribeAction"
            text: qsTr("Rozpoznaj mowę po polsku…")
            enabled: timeline.srtEnabled && !timeline.controller.transcribing
            onTriggered: Qt.callLater(timeline.openTranscriptionDialog)
        }
    }

    SilenceDialog {
        id: silenceDialog
        controller: timeline.controller
        textColor: timeline.textColor
        mutedColor: timeline.mutedColor
        accentColor: timeline.accentColor
        borderColor: timeline.borderColor
    }

    SceneDialog {
        id: sceneDialog
        controller: timeline.controller
        textColor: timeline.textColor
        mutedColor: timeline.mutedColor
        accentColor: timeline.accentColor
        borderColor: timeline.borderColor
    }

    TrackingDialog {
        id: trackingDialog
        controller: timeline.controller
        textColor: timeline.textColor
        mutedColor: timeline.mutedColor
        accentColor: timeline.accentColor
        borderColor: timeline.borderColor
    }

    VerticalDialog {
        id: verticalDialog
        controller: timeline.controller
        textColor: timeline.textColor
        mutedColor: timeline.mutedColor
        accentColor: timeline.accentColor
        borderColor: timeline.borderColor
    }

    Basic.Dialog {
        id: transcriptionDialog
        objectName: "transcriptionDialog"
        parent: Controls.Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(620, parent ? parent.width - 40 : 620)
        title: qsTr("Rozpoznaj mowę po polsku")
        modal: true
        focus: true
        padding: 16
        closePolicy: Basic.Popup.CloseOnEscape
        palette.window: "#1d2128"
        palette.windowText: timeline.textColor
        palette.text: timeline.textColor
        palette.button: "#303943"
        palette.buttonText: timeline.textColor
        palette.highlight: timeline.accentColor
        readonly property var draft: timeline.controller.transcriptionDraft

        function seconds(timeUs) {
            return (timeUs / 1000000).toFixed(6).replace(/0+$/, "").replace(/\.$/, "").replace(".", ",")
        }

        onAboutToHide: timeline.controller.discardTranscription()
        onOpened: {
            if (timeline.controller.transcribing)
                transcriptionCancel.forceActiveFocus()
            else
                transcriptionDiscard.forceActiveFocus()
        }

        background: Rectangle {
            radius: 6
            color: "#1d2128"
            border.color: timeline.borderColor
        }

        contentItem: ColumnLayout {
            spacing: 10

            Basic.Label {
                Layout.fillWidth: true
                visible: timeline.controller.transcribing
                color: timeline.textColor
                text: qsTr("Rozpoznawanie lokalne (%1%)").arg(timeline.controller.transcriptionProgress)
            }
            Basic.ProgressBar {
                objectName: "transcriptionProgress"
                Layout.fillWidth: true
                visible: timeline.controller.transcribing
                from: 0
                to: 100
                value: timeline.controller.transcriptionProgress
                indeterminate: value === 0
            }
            Basic.Label {
                Layout.fillWidth: true
                visible: transcriptionDialog.draft.length > 0
                color: timeline.mutedColor
                text: qsTr("Sprawdź tekst i czasy na osi projektu przed dodaniem napisów.")
                wrapMode: Text.WordWrap
            }
            ListView {
                objectName: "transcriptionPreview"
                Layout.fillWidth: true
                Layout.preferredHeight: 290
                visible: transcriptionDialog.draft.length > 0
                model: transcriptionDialog.draft
                spacing: 10
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                Accessible.name: qsTr("Podgląd rozpoznanych napisów")
                Basic.ScrollBar.vertical: Basic.ScrollBar {}

                delegate: Column {
                    id: previewCue
                    required property var modelData
                    width: ListView.view.width - 16
                    spacing: 3

                    Basic.Label {
                        width: parent.width
                        color: timeline.mutedColor
                        text: qsTr("%1–%2 s").arg(transcriptionDialog.seconds(previewCue.modelData.startUs))
                            .arg(transcriptionDialog.seconds(previewCue.modelData.endUs))
                    }
                    Basic.Label {
                        width: parent.width
                        color: timeline.textColor
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        text: previewCue.modelData.text
                    }
                }
            }
            Basic.Label {
                Layout.fillWidth: true
                visible: text.length > 0
                color: timeline.textColor
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                text: timeline.controller.transcriptionError
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                Basic.Button {
                    id: transcriptionCancel
                    objectName: "transcriptionCancel"
                    visible: timeline.controller.transcribing
                    text: qsTr("Anuluj")
                    onClicked: {
                        timeline.controller.cancelTranscription()
                        transcriptionDialog.close()
                    }
                }
                Basic.Button {
                    id: transcriptionDiscard
                    objectName: "transcriptionDiscard"
                    visible: !timeline.controller.transcribing
                    text: transcriptionDialog.draft.length > 0 ? qsTr("Odrzuć") : qsTr("Zamknij")
                    onClicked: transcriptionDialog.close()
                }
                Basic.Button {
                    objectName: "transcriptionAccept"
                    visible: transcriptionDialog.draft.length > 0
                    enabled: !timeline.controller.transcribing
                    text: qsTr("Dodaj napisy")
                    onClicked: {
                        if (timeline.controller.acceptTranscription())
                            transcriptionDialog.close()
                    }
                }
            }
        }
    }

    Row {
        id: zoomControls
        parent: timeline.headerHost || timeline
        x: parent.width - width
        y: timeline.headerHost ? (parent.height - height) / 2 : viewport.y + viewport.height
        spacing: 4
        TimelineButton {
            objectName: "timelineZoomOutButton"
            width: 61
            height: 24
            text: qsTr("−")
            Accessible.name: qsTr("Pomniejsz oś czasu")
            Accessible.description: qsTr("Ctrl i kółko myszy zmieniają skalę w miejscu wskazania")
            enabled: timelineScale.zoomScale(timeline.pixelsPerSecond, -1) < timeline.pixelsPerSecond
            onClicked: timeline.zoomAt(viewport.width / 2, -1)
        }
        TimelineButton {
            objectName: "timelineZoomInButton"
            width: 61
            height: 24
            text: qsTr("+")
            Accessible.name: qsTr("Powiększ oś czasu")
            Accessible.description: qsTr("Ctrl i kółko myszy zmieniają skalę w miejscu wskazania")
            enabled: timelineScale.zoomScale(timeline.pixelsPerSecond, 1) > timeline.pixelsPerSecond
            onClicked: timeline.zoomAt(viewport.width / 2, 1)
        }
        TimelineButton {
            id: linkButton
            objectName: "linkMenuButton"
            width: 128
            height: 24
            text: qsTr("Powiązanie ▾")
            Accessible.name: qsTr("Opcje powiązania obrazu i dźwięku")
            visible: timeline.linkTrack
            enabled: timeline.canOpenLinkMenu
            onClicked: {
                linkMenu.clipContext = false
                linkMenu.popup(linkButton, 0, height)
            }
            Keys.onReturnPressed: clicked()
            Keys.onEnterPressed: clicked()
        }
    }

    Basic.Menu {
        id: linkMenu
        objectName: "linkMenu"
        popupType: Basic.Popup.Item
        focus: true
        property bool clipContext: false
        width: clipContext ? 320 : 220
        padding: 4
        background: Rectangle {
            radius: 5
            color: "#1d2128"
            border.color: timeline.borderColor
        }

        TimelineMenuItem {
            visible: linkMenu.clipContext
            height: visible ? implicitHeight : 0
            objectName: "contextSplitClipAction"
            text: qsTr("Podziel przy kursorze")
            shortcutHint: qsTr("S")
            enabled: linkMenu.clipContext && timeline.canSplit
            onTriggered: timeline.controller.splitSelectedClip()
        }
        TimelineMenuItem {
            visible: linkMenu.clipContext
            height: visible ? implicitHeight : 0
            objectName: "contextRippleTrimStartAction"
            text: trimStart.text
            shortcutHint: trimStart.shortcutHint
            Accessible.description: qsTr("Domyka lukę na głównej ścieżce obrazu.")
            enabled: linkMenu.clipContext && timeline.canRippleTrim
            onTriggered: timeline.controller.rippleTrimToPlayhead(true)
        }
        TimelineMenuItem {
            visible: linkMenu.clipContext
            height: visible ? implicitHeight : 0
            objectName: "contextRippleTrimEndAction"
            text: trimEnd.text
            shortcutHint: trimEnd.shortcutHint
            Accessible.description: qsTr("Domyka lukę na głównej ścieżce obrazu.")
            enabled: linkMenu.clipContext && timeline.canRippleTrim
            onTriggered: timeline.controller.rippleTrimToPlayhead(false)
        }
        TimelineMenuItem {
            visible: linkMenu.clipContext
            height: visible ? implicitHeight : 0
            objectName: "contextCopyClipAction"
            text: qsTr("Kopiuj klip")
            shortcutHint: qsTr("Ctrl+C")
            enabled: linkMenu.clipContext && timeline.canDuplicate
            onTriggered: timeline.controller.copySelectedClip()
        }
        TimelineMenuItem {
            visible: linkMenu.clipContext
            height: visible ? implicitHeight : 0
            objectName: "contextDuplicateClipAction"
            text: qsTr("Duplikuj klip")
            shortcutHint: qsTr("Ctrl+D")
            enabled: linkMenu.clipContext && timeline.canDuplicate
            onTriggered: timeline.controller.duplicateSelectedClip()
        }
        TimelineMenuItem {
            visible: linkMenu.clipContext
            height: visible ? implicitHeight : 0
            objectName: "contextRemoveClipAction"
            text: qsTr("Usuń z pozostawieniem luki")
            shortcutHint: qsTr("Delete")
            enabled: linkMenu.clipContext && timeline.canRemove
            onTriggered: timeline.controller.removeSelectedClip(false)
        }
        TimelineMenuItem {
            visible: linkMenu.clipContext
            height: visible ? implicitHeight : 0
            objectName: "contextRemoveAndCloseGapAction"
            text: qsTr("Usuń i domknij lukę")
            shortcutHint: qsTr("Shift+Delete")
            enabled: linkMenu.clipContext && timeline.canRemove
            onTriggered: timeline.controller.removeSelectedClip(true)
        }
        TimelineMenuItem {
            visible: linkMenu.clipContext
            height: visible ? implicitHeight : 0
            objectName: "contextClearGroupAction"
            text: qsTr("Wyczyść zaznaczenie grupy")
            enabled: linkMenu.clipContext && timeline.canOpenContextMenu && timeline.controller.hasClipGroup
            onTriggered: timeline.controller.selectClip("")
        }
        Basic.MenuSeparator {
            visible: linkMenu.clipContext
            height: visible ? implicitHeight : 0
        }

        TimelineMenuItem {
            objectName: "unlinkClipAction"
            text: qsTr("Rozłącz dźwięk")
            enabled: timeline.canOpenLinkMenu && !!timeline.linkClip.linkId
            onTriggered: timeline.controller.unlinkClip(timeline.controller.selectedClipId)
        }
        TimelineMenuItem {
            objectName: "linkClipsAction"
            text: qsTr("Połącz")
            enabled: timeline.canOpenLinkMenu && !timeline.linkClip.linkId
            onTriggered: {
                linkDialog.clipId = timeline.controller.selectedClipId
                linkDialog.open()
            }
        }
    }

    Basic.Popup {
        id: linkDialog
        objectName: "linkClipsDialog"
        parent: Controls.Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(520, parent ? parent.width - 40 : 520)
        padding: 16
        modal: true
        focus: true
        closePolicy: Basic.Popup.CloseOnEscape

        property string clipId: ""
        readonly property var candidates: visible ? refreshCandidates(timeline.controller.documentRevision) : []
        readonly property var candidate: candidates[candidatePicker.currentIndex] ?? null
        function refreshCandidates(revision) {
            return timeline.controller.linkCandidates(clipId)
        }
        onOpened: {
            candidatePicker.currentIndex = candidates.length > 0 ? 0 : -1
            if (candidates.length > 0)
                candidatePicker.forceActiveFocus()
            else
                closeLinkDialog.forceActiveFocus()
        }
        background: Rectangle {
            radius: 6
            color: "#1d2128"
            border.color: timeline.borderColor
        }
        contentItem: Column {
            spacing: 10
            TimelineText {
                width: parent.width
                text: qsTr("Wybierz drugi klip do połączenia")
            }
            Basic.ComboBox {
                id: candidatePicker
                objectName: "linkCandidatePicker"
                width: parent.width
                visible: count > 0
                model: linkDialog.candidates
                textRole: "label"
                font.pixelSize: 13
                Accessible.name: qsTr("Drugi klip do połączenia")
                palette.button: "#242b33"
                palette.buttonText: timeline.textColor
                palette.base: "#1d2128"
                palette.text: timeline.textColor
                palette.highlight: "#28514d"
                palette.highlightedText: timeline.textColor
                palette.window: "#1d2128"
                palette.windowText: timeline.textColor
            }
            TimelineText {
                objectName: "linkCandidateError"
                width: parent.width
                wrapMode: Text.WordWrap
                color: "#ffb5ad"
                text: timeline.controller.linkError || (linkDialog.candidate ? linkDialog.candidate.error
                    : candidatePicker.count > 0 ? qsTr("Wybierz klip z listy.")
                    : qsTr("Na drugiej ścieżce nie ma klipu do połączenia."))
                visible: text.length > 0
                Accessible.role: Accessible.AlertMessage
                Accessible.name: text
            }
            Row {
                spacing: 8
                TimelineButton {
                    objectName: "confirmLinkButton"
                    width: 110
                    text: qsTr("Połącz")
                    enabled: !!linkDialog.candidate && !linkDialog.candidate.error
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: {
                        if (enabled && timeline.controller.linkClips(linkDialog.clipId, linkDialog.candidate.id))
                            linkDialog.close()
                    }
                }
                TimelineButton {
                    id: closeLinkDialog
                    objectName: "cancelLinkButton"
                    width: 110
                    text: qsTr("Anuluj")
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: linkDialog.close()
                }
            }
        }
    }

    Basic.Menu {
        id: emptyContextMenu
        objectName: "timelineEmptyContextMenu"
        property real targetTimeUs: 0
        popupType: Basic.Popup.Item
        focus: true
        width: 240
        padding: 4

        background: Rectangle {
            radius: 5
            color: "#1d2128"
            border.color: timeline.borderColor
        }

        TimelineMenuItem {
            objectName: "pasteClipAtAction"
            text: qsTr("Wklej w wybrane miejsce")
            enabled: timeline.canPasteClip
            onTriggered: timeline.controller.pasteClipAt(emptyContextMenu.targetTimeUs)
        }
    }

    Basic.Menu {
        id: videoLayerMenu
        property var clipData: ({})
        popupType: Basic.Popup.Item
        focus: true
        width: 240
        padding: 4

        background: Rectangle {
            radius: 5
            color: "#1d2128"
            border.color: timeline.borderColor
        }

        TimelineMenuItem {
            text: qsTr("Zmień czas zdjęcia…")
            enabled: !!videoLayerMenu.clipData.isStill
            onTriggered: {
                stillLayerDuration.clipId = videoLayerMenu.clipData.clipId
                stillLayerDuration.seconds = videoLayerMenu.clipData.stillDurationText
                stillLayerDuration.open()
            }
        }
        TimelineMenuItem {
            text: qsTr("Podziel klip")
            enabled: timeline.controller.canSplitSelectedClip
            onTriggered: timeline.controller.splitSelectedClip()
        }
        TimelineMenuItem {
            text: qsTr("Kopiuj klip")
            enabled: timeline.clipClipboardEnabled
            onTriggered: timeline.controller.copySelectedClip()
        }
        TimelineMenuItem {
            text: qsTr("Duplikuj klip")
            enabled: timeline.clipClipboardEnabled
            onTriggered: timeline.controller.duplicateSelectedClip()
        }
        TimelineMenuItem {
            text: qsTr("Usuń klip z warstwy")
            onTriggered: timeline.controller.removeVideoLayerClip(videoLayerMenu.clipData.clipId)
        }
    }

    Basic.Dialog {
        id: stillLayerDuration
        property string clipId
        property alias seconds: durationField.text
        anchors.centerIn: parent
        modal: true
        title: qsTr("Czas zdjęcia w sekundach")
        standardButtons: Basic.Dialog.Ok | Basic.Dialog.Cancel
        onOpened: {
            standardButton(Basic.Dialog.Ok).text = qsTr("Zatwierdź")
            standardButton(Basic.Dialog.Cancel).text = qsTr("Anuluj")
            durationField.forceActiveFocus()
            durationField.selectAll()
        }
        onAccepted: timeline.controller.setStillDurationText(clipId, seconds)

        contentItem: Basic.TextField {
            id: durationField
            Accessible.name: stillLayerDuration.title
            onAccepted: stillLayerDuration.accept()
        }
    }

    Flickable {
        id: viewport
        objectName: "timelineViewport"
        y: editToolbar.height
        activeFocusOnTab: true
        Accessible.name: qsTr("Oś czasu")
        Accessible.description: qsTr("Shift+F10 otwiera menu wklejania przy kursorze.")

        Keys.onShortcutOverride: event => {
            if (event.key === Qt.Key_Menu || (event.key === Qt.Key_F10 && event.modifiers === Qt.ShiftModifier))
                event.accepted = timeline.canOpenContextMenu
        }
        Keys.onPressed: event => {
            if (!timeline.canOpenContextMenu || (event.key !== Qt.Key_Menu
                    && (event.key !== Qt.Key_F10 || event.modifiers !== Qt.ShiftModifier)))
                return
            event.accepted = true
            if (event.isAutoRepeat)
                return
            emptyContextMenu.targetTimeUs = timeline.controller.cursorTimeUs
            const x = timelineScale.positionAt(emptyContextMenu.targetTimeUs,
                                               timeline.viewStartUs, timeline.pixelsPerSecond)
            emptyContextMenu.popup(viewport, Math.max(0, Math.min(width, x)), timeline.rulerHeight)
        }
        anchors.left: parent.left
        anchors.leftMargin: timeline.labelWidth
        anchors.right: parent.right
        height: timeline.captionsY + timeline.captionsHeight + timeline.scrollbarSpace
        contentWidth: Math.max(width, timeline.toPixels(timeline.controller.timelineDurationUs) + 16)
        contentHeight: height
        flickableDirection: Flickable.HorizontalFlick
        boundsBehavior: Flickable.StopAtBounds
        clip: true

        Basic.ScrollBar.horizontal: Basic.ScrollBar {
            id: scrollBar
            objectName: "timelineScrollBar"
            z: 2
            height: timeline.scrollbarSpace
            padding: 3
            minimumSize: 0.06
            policy: Basic.ScrollBar.AsNeeded
            visible: size < 1
            activeFocusOnTab: true
            Accessible.name: qsTr("Przewijanie osi czasu")
            Keys.onShortcutOverride: event => {
                if (event.key === Qt.Key_Left || event.key === Qt.Key_Right)
                    event.accepted = true
            }
            Keys.onLeftPressed: timeline.scrollBy(-viewport.width / 8)
            Keys.onRightPressed: timeline.scrollBy(viewport.width / 8)
            Keys.onPressed: event => {
                switch (event.key) {
                case Qt.Key_Home: timeline.scrollBy(-viewport.contentWidth); break
                case Qt.Key_End: timeline.scrollBy(viewport.contentWidth); break
                case Qt.Key_PageUp: timeline.scrollBy(-viewport.width); break
                case Qt.Key_PageDown: timeline.scrollBy(viewport.width); break
                default: return
                }
                event.accepted = true
            }
            background: Rectangle {
                color: "#20242b"
                radius: 5
            }
            contentItem: Rectangle {
                implicitHeight: 7
                radius: 3.5
                color: scrollBar.activeFocus ? timeline.accentColor : "#596776"
            }
        }

        Item {
            // Obszar przewijania jest wirtualny. Warstwa rysowania pozostaje w miejscu.
            parent: viewport
            width: viewport.width
            height: viewport.height - timeline.scrollbarSpace

            WheelHandler {
                target: null
                enabled: !captions.interactionPending
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                onWheel: event => {
                    const vertical = event.angleDelta.y / 120
                    const horizontal = event.angleDelta.x / 120
                    if ((event.modifiers & Qt.ControlModifier) !== 0) {
                        const steps = vertical || (event.pixelDelta.y / 80)
                        if (steps)
                            timeline.zoomAt(point.position.x, steps)
                    } else {
                        const pixels = event.pixelDelta.x || event.pixelDelta.y
                            || (horizontal || vertical) * 80
                        timeline.scrollBy(-pixels)
                    }
                    event.accepted = true
                }
            }

            MouseArea {
                y: timeline.rulerHeight
                width: parent.width
                height: parent.height - y
                acceptedButtons: Qt.LeftButton
                onClicked: mouse => timeline.controller.seekTimeline(
                    viewport.contentX, mouse.x, timeline.pixelsPerSecond)
            }

            MouseArea {
                objectName: "timelineEmptyContextArea"
                width: parent.width
                height: parent.height
                acceptedButtons: Qt.RightButton
                preventStealing: true
                enabled: timeline.canOpenContextMenu
                onPressed: mouse => {
                    if (mouse.y >= captions.y && captions.containsCueAt(mouse.x, mouse.y - captions.y))
                        mouse.accepted = false
                }
                onClicked: mouse => {
                    viewport.forceActiveFocus(Qt.MouseFocusReason)
                    emptyContextMenu.targetTimeUs = Math.round(
                        timelineScale.timeAt(timeline.viewStartUs, mouse.x, timeline.pixelsPerSecond))
                    const point = mapToItem(timeline, mouse.x, mouse.y)
                    emptyContextMenu.popup(timeline, point.x, point.y)
                }
            }

            Item {
                id: ruler
                objectName: "timelineRuler"
                width: parent.width
                height: timeline.rulerHeight
                Keys.forwardTo: timeline.transportKeys ? [timeline.transportKeys] : []

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton
                    enabled: timeline.controller.timelineDurationUs > 0
                    preventStealing: true

                    function seek(x) {
                        timeline.controller.seekTimeline(viewport.contentX,
                            Math.max(0, Math.min(ruler.width, x)), timeline.pixelsPerSecond)
                    }

                    onPressed: mouse => {
                        ruler.forceActiveFocus(Qt.MouseFocusReason)
                        seek(mouse.x)
                    }
                    onPositionChanged: mouse => {
                        if (pressed)
                            seek(mouse.x)
                    }
                }

                Repeater {
                    model: timeline.rulerTicks

                    Item {
                        id: tick
                        objectName: "timelineTick"
                        required property var modelData
                        readonly property real timeUs: modelData.timeUs
                        x: timeline.toPixels(timeUs - timeline.viewStartUs)
                        height: timeline.rulerHeight

                        TimelineText {
                            x: 4
                            visible: tick.x + x + implicitWidth <= ruler.width
                            color: timeline.mutedColor
                            font.pixelSize: 12
                            text: tick.modelData.label
                        }

                        Rectangle {
                            anchors.bottom: parent.bottom
                            anchors.bottomMargin: 3
                            width: 1
                            height: 7
                            color: "#62707f"
                        }
                    }
                }
            }

            Repeater {
                model: timeline.layered ? [3, 2] : []

                delegate: VideoLayerLane {
                    required property int modelData
                    laneNumber: modelData
                    objectName: "videoLayer" + laneNumber
                    y: timeline.rulerHeight + (3 - laneNumber) * timeline.videoLayerStep
                }
            }

            ClipLane {
                objectName: "videoLane"
                y: timeline.videoY
                track: ClipModel.Video
            }

            ClipLane {
                objectName: "originalLane"
                y: timeline.originalY
                track: ClipModel.Original
            }

            ClipLane {
                id: musicLane
                objectName: "musicLane"
                y: timeline.musicY
                track: ClipModel.Music
            }

            ClipLane {
                id: voiceLane
                objectName: "voiceLane"
                y: timeline.voiceY
                track: ClipModel.Voice
            }

            Captions {
                id: captions
                y: timeline.captionsY
                width: parent.width
                height: timeline.captionsHeight
                controller: timeline.controller
                projectFile: timeline.projectFile
                recoveryFile: timeline.recoveryFile
                srtEnabled: timeline.srtEnabled
                viewStartUs: timeline.viewStartUs
                viewEndUs: timeline.viewEndUs
                pixelsPerSecond: timeline.pixelsPerSecond
                textColor: timeline.textColor
                mutedColor: timeline.mutedColor
                borderColor: timeline.borderColor
                accentColor: timeline.accentColor
            }

            TimelineText {
                x: 12
                y: timeline.videoY + (timeline.laneHeight - height) / 2
                width: parent.width - 24
                elide: Text.ElideRight
                color: timeline.mutedColor
                visible: timeline.controller.timelineDurationUs === 0
                text: qsTr("Przeciągnij nagranie z biblioteki na oś czasu.")
            }

            Rectangle {
                objectName: "timelineCursor"
                readonly property real timeUs: timeline.controller.cursorTimeUs
                readonly property real positionX: timeline.toPixels(
                    timeUs - timeline.viewStartUs)
                x: Math.max(0, Math.min(parent.width - width, positionX - width / 2))
                y: 3
                width: 2
                height: parent.height - y
                visible: timeUs >= 0
                         && positionX >= 0 && positionX <= parent.width
                color: "#ffd285"

                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 8
                    height: 6
                    radius: 2
                    color: parent.color
                }
            }

            Rectangle {
                objectName: "timelineMovePreview"
                readonly property int track: timeline.moveDraft.track ?? ClipModel.Video
                readonly property bool separateLane: track === ClipModel.Music || track === ClipModel.Voice
                readonly property real startX: timeline.toPixels((timeline.moveDraft.startUs ?? 0)
                                                                   - timeline.viewStartUs)
                readonly property real endX: timeline.toPixels((timeline.moveDraft.endUs ?? 0)
                                                                 - timeline.viewStartUs)
                x: Math.max(0, startX)
                y: (track === ClipModel.Original ? timeline.originalY
                    : track === ClipModel.Music ? timeline.musicY
                    : track === ClipModel.Voice ? timeline.voiceY : timeline.videoY) + 1
                width: Math.max(0, Math.min(endX, parent.width) - x)
                height: (separateLane ? timeline.audioLaneHeight : timeline.laneHeight) - 2
                visible: timeline.overMoveTarget && timeline.controller.moveActive
                         && !!timeline.moveDraft.valid && !timeline.moveDraft.group
                         && !timeline.moveDraft.insertion && width > 0
                radius: 5
                color: "#8028514d"
                border.width: 2
                border.color: track === ClipModel.Original ? "#bca4e5"
                    : track === ClipModel.Music ? musicLane.trackColor
                    : track === ClipModel.Voice ? voiceLane.trackColor : timeline.accentColor
                Accessible.name: qsTr("Proponowane położenie klipu")

                Rectangle {
                    objectName: "timelineOriginalMovePreview"
                    y: timeline.laneHeight + timeline.laneGap
                    width: parent.width
                    height: parent.height
                    visible: !!timeline.moveDraft.linked
                    radius: parent.radius
                    color: "#804c416a"
                    border.width: parent.border.width
                    border.color: "#bca4e5"
                    Accessible.name: qsTr("Proponowane położenie dźwięku ujęcia")
                }
            }

            Repeater {
                model: timeline.overMoveTarget ? (timeline.moveDraft.groupClips ?? []) : []
                delegate: Rectangle {
                    required property var modelData
                    readonly property int track: modelData.track
                    readonly property bool separateLane: track === ClipModel.Music || track === ClipModel.Voice
                    readonly property real endX: timeline.toPixels(modelData.endUs - timeline.viewStartUs)

                    x: Math.max(0, timeline.toPixels(modelData.startUs - timeline.viewStartUs))
                    y: (track === ClipModel.Original ? timeline.originalY
                        : track === ClipModel.Music ? timeline.musicY
                        : track === ClipModel.Voice ? timeline.voiceY : timeline.videoY) + 1
                    width: Math.max(0, Math.min(endX, viewport.width) - x)
                    height: (separateLane ? timeline.audioLaneHeight : timeline.laneHeight) - 2
                    visible: width > 0
                    radius: 5
                    color: "#8028514d"
                    border.width: 2
                    border.color: timeline.accentColor
                }
            }

            Rectangle {
                objectName: "timelineInsertionMarker"
                readonly property real positionX: timeline.toPixels(
                    (timeline.moveDraft.markerUs || 0) - timeline.viewStartUs)
                x: Math.max(0, Math.min(parent.width - width, positionX - width / 2))
                y: timeline.videoY - 4
                width: 4
                height: timeline.laneHeight + timeline.laneGap + 4
                radius: 2
                visible: timeline.overMoveTarget && timeline.controller.moveActive
                         && !!timeline.moveDraft.insertion && positionX >= 0 && positionX <= parent.width
                color: timeline.moveDraft.valid ? timeline.accentColor : "#ffb5ad"
                Accessible.name: qsTr("Miejsce wstawienia ujęcia")

                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 12
                    height: 6
                    radius: 2
                    color: parent.color
                }
            }

            Rectangle {
                objectName: "timelineSnapMarker"
                readonly property real timeUs: timeline.snap.snapUs ?? -1
                readonly property real positionX: timeline.snapPositionX
                x: Math.max(0, Math.min(parent.width - width, positionX - width / 2))
                y: timeline.rulerHeight - 4
                width: 3
                height: parent.height - y
                radius: 1.5
                color: "#bca4e5"
                visible: !!timeline.snap.snapKind && positionX >= 0 && positionX <= parent.width
                Accessible.name: qsTr("Miejsce przyciągania")
            }
        }
    }

    component StatusText: TimelineText {
        id: statusText
        parent: timeline.headerHost || timeline
        x: timeline.headerHost ? 86 : 0
        y: timeline.headerHost ? 0 : viewport.y + viewport.height
        width: Math.max(0, zoomControls.x - x - 8)
        height: timeline.headerHost ? parent.height : zoomControls.height
        verticalAlignment: Text.AlignVCenter
        wrapMode: Text.WordWrap
        maximumLineCount: 2
        elide: Text.ElideRight
        HoverHandler { id: statusHover }
        Basic.ToolTip.visible: statusHover.hovered && statusText.truncated
        Basic.ToolTip.text: statusText.text
    }

    StatusText {
        id: splitError
        objectName: "splitError"
        visible: text.length > 0 && !clipboardStatus.visible && !moveStatus.visible && !removeStatus.visible
            && !snapStatus.visible && !linkStatus.visible
        color: "#ffd285"
        text: timeline.controller.splitError
    }

    StatusText {
        objectName: "cueTimelineError"
        text: timeline.controller.cueError
        visible: text.length > 0 && !clipboardStatus.visible && !timeline.captionInteractionPending
            && !moveStatus.visible && !removeStatus.visible && !snapStatus.visible && !linkStatus.visible
        color: "#ffb5ad"
        Accessible.role: Accessible.AlertMessage
    }

    StatusText {
        id: moveStatus
        objectName: "moveError"
        visible: text.length > 0 && !clipboardStatus.visible && !removeStatus.visible && !snapStatus.visible && !linkStatus.visible
                 && !timeline.controller.trimActive
        color: timeline.controller.moveError.length ? "#ffb5ad" : timeline.mutedColor
        text: timeline.controller.moveError.length ? timeline.controller.moveError
            : timeline.overMoveTarget && timeline.controller.moveActive && timeline.moveDraft.valid
                ? (timeline.moveDraft.group ? qsTr("Przesuń grupę · Esc anuluje")
                    : timeline.moveDraft.insertion ? qsTr("Wstaw ujęcie w zaznaczonym miejscu · Esc anuluje")
                    : timeline.moveDraft.track !== ClipModel.Video
                        ? qsTr("Umieść dźwięk · Esc anuluje")
                        : qsTr("Przenieś ujęcie · Shift pomija wstawienie · Alt wyłącza przyciąganie · Esc anuluje"))
                : ""
        Accessible.name: text
    }

    StatusText {
        id: removeStatus
        objectName: "removeError"
        visible: text.length > 0 && !clipboardStatus.visible && !timeline.controller.moveActive && !timeline.controller.trimActive
            && !linkStatus.visible
        color: "#ffb5ad"
        text: timeline.controller.removeError
        Accessible.name: text
    }

    StatusText {
        id: linkStatus
        objectName: "linkError"
        color: "#ffb5ad"
        text: timeline.controller.linkError
        visible: text.length > 0 && !clipboardStatus.visible && !linkDialog.visible
            && !timeline.controller.moveActive && !timeline.controller.trimActive
        Accessible.role: Accessible.AlertMessage
        Accessible.name: text
    }

    StatusText {
        id: clipboardStatus
        objectName: "clipClipboardError"
        text: timeline.controller.clipClipboardError
        visible: text.length > 0 && !timeline.controller.moveActive && !timeline.controller.trimActive
        color: "#ffb5ad"
        Accessible.role: Accessible.AlertMessage
        Accessible.name: text
    }

    StatusText {
        id: snapStatus
        objectName: "timelineSnapStatus"
        color: timeline.controller.trimState.audio && timeline.controller.trimState.error ? "#ffb5ad"
            : timeline.snap.snapKind ? "#d7caec" : timeline.mutedColor
        visible: text.length > 0 && !clipboardStatus.visible
            && (timeline.controller.trimActive || !timeline.controller.moveError.length)
        text: {
            if (timeline.controller.trimState.audio && timeline.controller.trimState.error)
                return timeline.controller.trimState.error
            if (timeline.snap.snapKind === "cursor")
                return qsTr("Przyciąganie do kursora · Alt wyłącza przyciąganie")
            if (timeline.snap.snapKind === "clipStart")
                return qsTr("Przyciąganie do początku klipu · Alt wyłącza przyciąganie")
            if (timeline.snap.snapKind === "clipEnd")
                return qsTr("Przyciąganie do końca klipu · Alt wyłącza przyciąganie")
            if (!isNaN(timeline.trimPointerUs) || (timeline.overMoveTarget && timeline.controller.moveActive
                                                 && !timeline.moveDraft.insertion)) {
                if (timeline.snapDisabled)
                    return qsTr("Przyciąganie wyłączone (Alt) · Esc anuluje")
                if (timeline.controller.trimActive)
                    return qsTr("Przycinanie · Alt wyłącza przyciąganie · Esc anuluje")
            }
            return ""
        }
        Accessible.name: text
    }
}
