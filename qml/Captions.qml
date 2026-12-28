import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Controls as Controls
import QtQuick.Controls.Basic as Basic
import Montaz

Rectangle {
    id: lane
    objectName: "captionsLane"

    required property EditorController controller
    required property real viewStartUs
    required property real viewEndUs
    required property real pixelsPerSecond
    required property color textColor
    required property color mutedColor
    required property color borderColor
    required property color accentColor
    property url projectFile
    property url recoveryFile
    property bool srtEnabled: true

    readonly property color cueColor: "#4b3861"
    readonly property color cueBorder: "#bca4e5"
    readonly property bool editable: !controller.trimActive && !controller.moveActive
    readonly property var visibleCues: cuesInView(controller.documentRevision)
    readonly property bool interactionPending: editorDialog.visible || pickerDialog.visible
        || anchorDialog.visible || importSrtDialog.visible || saveSrtDialog.visible || !!gesture
    readonly property bool canUseSrt: editable && srtEnabled && !controller.srtBusy
    property var gesture: null
    property real deltaUs: 0
    readonly property bool dragging: !!gesture && deltaUs !== 0
    readonly property real draftStartUs: !gesture ? 0
        : gesture.edge === 1 ? gesture.startUs : gesture.startUs + deltaUs
    readonly property real draftEndUs: !gesture ? 0
        : gesture.edge === -1 ? gesture.endUs : gesture.endUs + deltaUs

    color: "#20242b"
    border.color: borderColor
    radius: 5
    clip: true
    Accessible.name: qsTr("Ścieżka napisów")

    function chooseImportSrt() {
        if (canUseSrt)
            importSrtDialog.open()
    }

    function chooseSaveSrt() {
        if (canUseSrt)
            saveSrtDialog.open()
    }

    FileDialog {
        id: importSrtDialog
        objectName: "importSrtDialog"
        title: qsTr("Wybierz napisy SRT do importu")
        fileMode: FileDialog.OpenFile
        nameFilters: [qsTr("Napisy SRT (*.srt)")]
        acceptLabel: qsTr("Importuj")
        rejectLabel: qsTr("Anuluj")
        onAccepted: if (lane.canUseSrt) lane.controller.importSrt(selectedFile)
    }

    FileDialog {
        id: saveSrtDialog
        objectName: "saveSrtDialog"
        title: qsTr("Zapisz tekst i czasy napisów SRT")
        fileMode: FileDialog.SaveFile
        options: FileDialog.DontConfirmOverwrite
        defaultSuffix: "srt"
        nameFilters: [qsTr("Napisy SRT (*.srt)")]
        acceptLabel: qsTr("Zapisz")
        rejectLabel: qsTr("Anuluj")
        onAccepted: if (lane.canUseSrt) lane.controller.saveSrt(selectedFile, lane.projectFile, lane.recoveryFile)
    }

    function cuesInView(revision) {
        return controller.visibleCues(viewStartUs, viewEndUs)
    }

    function pixelAt(timeUs) {
        return (timeUs - viewStartUs) * pixelsPerSecond / 1000000
    }

    function add() {
        if (!editable || editorDialog.visible)
            return
        const draft = controller.cueDraftAtCursor()
        openEditor("", "", draft.startSeconds, draft.endSeconds, true)
    }

    function edit() {
        const cue = controller.selectedCue
        if (!editable || !cue.cueId || !controller.selectCue(cue.cueId))
            return
        openEditor(cue.cueId, cue.text, cue.startSeconds, cue.endSeconds, cue.visible)
    }

    function openEditor(cueId, text, startSeconds, endSeconds, rangeVisible) {
        editorDialog.cueId = cueId
        editorDialog.rangeVisible = rangeVisible
        editorDialog.baseRevision = controller.documentRevision
        editorDialog.showError = !!cueId
        cueText.text = text
        cueStart.text = startSeconds
        cueEnd.text = endSeconds
        editorDialog.open()
    }

    function choose() {
        if (editable && visibleCues.length)
            pickerDialog.open()
    }

    function chooseAnchor() {
        const cueId = controller.selectedCueId
        if (!editable || !cueId)
            return
        controller.selectCue(cueId)
        anchorDialog.cueId = cueId
        anchorDialog.shots = controller.cueAnchorClips()
        anchorDialog.open()
    }

    function cancelGesture() {
        gesture = null
        deltaUs = 0
    }

    function updateGesture(x) {
        const offset = x - gesture.pressX
        const delta = Math.round(offset * 1000000 / pixelsPerSecond)
        if (!dragging && Math.abs(offset) < 4)
            return
        const minimum = gesture.edge === 1 ? gesture.startUs + 1 - gesture.endUs : -gesture.startUs
        const maximum = gesture.edge === -1 ? gesture.endUs - 1 - gesture.startUs : Infinity
        deltaUs = Math.max(minimum, Math.min(delta, maximum))
    }

    function commitGesture() {
        const draft = gesture
        const start = draftStartUs
        const end = draftEndUs
        const commit = dragging
        cancelGesture()
        if (commit && editable)
            controller.setCueRange(draft.cueId, start, end)
    }

    onVisibleCuesChanged: cancelGesture()
    onEditableChanged: if (!editable) cancelGesture()

    function cueLabel(cue) {
        return cue.text.length ? cue.text : qsTr("Pusty napis")
    }

    function containsCueAt(x, y) {
        for (let i = 0; i < cueItems.count; ++i) {
            const item = cueItems.itemAt(i)
            if (item && item.contains(item.mapFromItem(lane, x, y)))
                return true
        }
        return false
    }

    Repeater {
        id: cueItems
        model: lane.visibleCues
        delegate: Rectangle {
            id: cueItem
            required property var modelData
            readonly property string cueId: modelData.cueId
            readonly property bool selected: lane.controller.selectedCueId === cueId
            readonly property real startX: lane.pixelAt(modelData.startUs)
            readonly property real endX: lane.pixelAt(modelData.endUs)
            readonly property real edgeWidth: width >= 24 ? Math.min(7, width / 4) : 0
            readonly property bool previewed: lane.dragging && lane.gesture.cueId === cueId

            objectName: "cue_" + cueId
            activeFocusOnTab: lane.editable
            x: Math.max(0, startX)
            y: 1
            width: Math.min(lane.width - x, Math.max(2, endX - x))
            height: lane.height - 2
            z: activeFocus ? 2 : selected ? 1 : 0
            opacity: previewed ? 0.35 : 1
            radius: 4
            color: lane.cueColor
            border.width: selected || activeFocus ? 2 : 1
            border.color: activeFocus ? lane.textColor : lane.cueBorder

            Accessible.role: Accessible.Button
            Accessible.name: lane.cueLabel(modelData)
            Accessible.description: (modelData.anchorClipId ? qsTr("Przypięty do ujęcia. ") : "")
                + qsTr("Napis od %1 s do %2 s. Spacja zaznacza, Enter otwiera edycję.")
                    .arg(modelData.startSeconds).arg(modelData.endSeconds)
            Accessible.onPressAction: openEditor()

            function openEditor() {
                if (lane.controller.selectCue(cueId))
                    lane.edit()
            }

            Keys.onShortcutOverride: event => {
                if (event.key === Qt.Key_Space || (event.key === Qt.Key_Escape && lane.gesture))
                    event.accepted = true
            }
            Keys.onSpacePressed: lane.controller.selectCue(cueId)
            Keys.onReturnPressed: openEditor()
            Keys.onEnterPressed: openEditor()
            Keys.onEscapePressed: event => {
                if (lane.gesture) {
                    lane.cancelGesture()
                    event.accepted = true
                }
            }

            Text {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                verticalAlignment: Text.AlignVCenter
                textFormat: Text.PlainText
                text: (cueItem.modelData.anchorClipId ? qsTr("Przypięty · ") : "")
                    + lane.cueLabel(cueItem.modelData).split(/\r?\n/, 1)[0]
                color: cueItem.modelData.text.length ? lane.textColor : lane.mutedColor
                elide: Text.ElideRight
                font.family: "Segoe UI"
                font.pixelSize: 13
            }

            Rectangle {
                x: 4
                anchors.verticalCenter: parent.verticalCenter
                visible: cueItem.selected && cueItem.edgeWidth > 0 && cueItem.startX >= 0
                width: 1
                height: 10
                color: lane.cueBorder
            }

            Rectangle {
                anchors.right: parent.right
                anchors.rightMargin: 4
                anchors.verticalCenter: parent.verticalCenter
                visible: cueItem.selected && cueItem.edgeWidth > 0 && cueItem.endX <= lane.width
                width: 1
                height: 10
                color: lane.cueBorder
            }

            MouseArea {
                anchors.fill: parent
                enabled: lane.editable
                preventStealing: true
                hoverEnabled: true
                cursorShape: edgeAt(mouseX) ? Qt.SizeHorCursor : Qt.OpenHandCursor

                function edgeAt(x) {
                    if (cueItem.edgeWidth && cueItem.startX >= 0 && x < cueItem.edgeWidth)
                        return -1
                    if (cueItem.edgeWidth && cueItem.endX <= lane.width && x > width - cueItem.edgeWidth)
                        return 1
                    return 0
                }
                onPressed: mouse => {
                    if (!lane.controller.selectCue(cueItem.cueId)) {
                        mouse.accepted = false
                        return
                    }
                    cueItem.forceActiveFocus(Qt.MouseFocusReason)
                    lane.gesture = {
                        cueId: cueItem.cueId,
                        startUs: cueItem.modelData.startUs,
                        endUs: cueItem.modelData.endUs,
                        pressX: mapToItem(lane, mouse.x, mouse.y).x,
                        edge: edgeAt(mouse.x)
                    }
                    lane.deltaUs = 0
                }
                onPositionChanged: mouse => {
                    if (pressed && lane.gesture?.cueId === cueItem.cueId)
                        lane.updateGesture(mapToItem(lane, mouse.x, mouse.y).x)
                }
                onReleased: mouse => {
                    if (lane.gesture?.cueId === cueItem.cueId) {
                        lane.updateGesture(mapToItem(lane, mouse.x, mouse.y).x)
                        lane.commitGesture()
                    }
                }
                onCanceled: lane.cancelGesture()
                onDoubleClicked: {
                    lane.cancelGesture()
                    cueItem.openEditor()
                }
            }
        }
    }

    Rectangle {
        objectName: "cueDragPreview"
        visible: lane.dragging && width > 0
        x: Math.max(0, lane.pixelAt(lane.draftStartUs))
        y: 1
        z: 3
        width: Math.max(0, Math.min(lane.width, lane.pixelAt(lane.draftEndUs)) - x)
        height: lane.height - 2
        color: lane.cueColor
        border.color: lane.cueBorder
        border.width: 2
        radius: 4
    }

    component CaptionDialog: Basic.Popup {
        parent: Controls.Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(540, parent ? parent.width - 40 : 540)
        padding: 16
        modal: true
        focus: true
        closePolicy: Basic.Popup.CloseOnEscape
        font.family: "Segoe UI"
        palette.window: "#1d2128"
        palette.windowText: lane.textColor
        palette.base: "#161b22"
        palette.text: lane.textColor
        palette.button: "#303943"
        palette.buttonText: lane.textColor
        palette.highlight: "#28514d"
        palette.highlightedText: lane.textColor

        background: Rectangle {
            radius: 6
            color: "#1d2128"
            border.color: lane.borderColor
        }
    }

    component CaptionLabel: Basic.Label {
        color: lane.textColor
        textFormat: Text.PlainText
        font.pixelSize: 13
    }

    CaptionDialog {
        id: editorDialog
        objectName: "cueEditor"
        property string cueId
        property var baseRevision
        property bool showError: false
        property bool rangeVisible: true
        onOpened: cueText.forceActiveFocus()

        Connections {
            target: lane.controller
            enabled: editorDialog.visible
            function onProjectChanged() {
                if (editorDialog.baseRevision !== lane.controller.documentRevision)
                    editorDialog.close()
            }
        }

        contentItem: ColumnLayout {
            spacing: 8

            CaptionLabel {
                text: editorDialog.cueId ? qsTr("Edycja napisu") : qsTr("Nowy napis")
                font.bold: true
            }
            CaptionLabel {
                objectName: "srtStyleNotice"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("SRT zapisuje tekst i czasy. Czcionka, rozmiar, kolor, obrys i pozycja pozostają w projekcie. Pusty wiersz oddziela napisy.")
            }
            Basic.ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: 145
                clip: true
                contentWidth: availableWidth
                Basic.ScrollBar.horizontal.policy: Basic.ScrollBar.AlwaysOff
                background: Rectangle {
                    color: "#161b22"
                    border.color: cueText.activeFocus ? lane.accentColor : lane.borderColor
                    radius: 4
                }

                Basic.TextArea {
                    id: cueText
                    objectName: "cueTextEditor"
                    Accessible.name: qsTr("Tekst napisu")
                    textFormat: TextEdit.PlainText
                    color: lane.textColor
                    selectionColor: "#28514d"
                    selectedTextColor: lane.textColor
                    wrapMode: TextEdit.Wrap
                    selectByMouse: true
                    padding: 8
                }
            }
            GridLayout {
                Layout.fillWidth: true
                visible: editorDialog.rangeVisible
                columns: 2
                rowSpacing: 6
                columnSpacing: 8
                CaptionLabel { text: qsTr("Początek w sekundach") }
                CaptionLabel { text: qsTr("Koniec w sekundach") }
                Basic.TextField {
                    id: cueStart
                    objectName: "cueStartField"
                    Layout.fillWidth: true
                    Accessible.name: qsTr("Początek napisu w sekundach")
                    selectByMouse: true
                }
                Basic.TextField {
                    id: cueEnd
                    objectName: "cueEndField"
                    Layout.fillWidth: true
                    Accessible.name: qsTr("Koniec napisu w sekundach")
                    selectByMouse: true
                }
            }
            CaptionLabel {
                objectName: "cueEditorError"
                Layout.fillWidth: true
                text: editorDialog.showError ? lane.controller.cueError : ""
                visible: text.length > 0
                color: "#ffb5ad"
                wrapMode: Text.WordWrap
                Accessible.role: Accessible.AlertMessage
            }
            RowLayout {
                Basic.Button {
                    objectName: "applyCueButton"
                    text: qsTr("Zatwierdź")
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: {
                        const cueId = editorDialog.cueId
                        let saved
                        if (!cueId)
                            saved = lane.controller.addCue(cueText.text, cueStart.text, cueEnd.text)
                        else if (editorDialog.rangeVisible)
                            saved = lane.controller.editCue(cueId, cueText.text, cueStart.text, cueEnd.text)
                        else
                            saved = lane.controller.setCueText(cueId, cueText.text)
                        if (saved || (cueId && !lane.controller.cueError))
                            editorDialog.close()
                        else
                            editorDialog.showError = true
                    }
                }
                Basic.Button {
                    text: qsTr("Anuluj")
                    objectName: "cancelCueButton"
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: editorDialog.close()
                }
            }
        }
    }

    CaptionDialog {
        id: anchorDialog
        objectName: "cueAnchorDialog"
        property string cueId
        property var shots: []

        onOpened: {
            anchorClip.currentIndex = anchorDialog.shots.length ? 0 : -1
            if (anchorClip.enabled)
                anchorClip.forceActiveFocus()
            else
                cancelAnchor.forceActiveFocus()
        }

        Connections {
            target: lane.controller
            enabled: anchorDialog.visible
            function onProjectChanged() { anchorDialog.close() }
        }

        contentItem: ColumnLayout {
            spacing: 8
            CaptionLabel { text: qsTr("Przypnij napis do ujęcia") }
            Basic.ComboBox {
                id: anchorClip
                objectName: "cueAnchorClipCombo"
                Layout.fillWidth: true
                enabled: anchorDialog.shots.length > 0
                model: anchorDialog.shots
                textRole: "label"
                valueRole: "clipId"
                popup.font.family: anchorClip.font.family
                Accessible.name: qsTr("Ujęcie obrazu")
            }
            CaptionLabel {
                objectName: "cueAnchorError"
                Layout.fillWidth: true
                visible: text.length > 0
                text: anchorDialog.shots.length > 0 ? lane.controller.cueError
                    : qsTr("Dodaj ujęcie obrazu na osi czasu, aby przypiąć napis.")
                color: "#ffb5ad"
                wrapMode: Text.WordWrap
                Accessible.role: Accessible.AlertMessage
            }
            RowLayout {
                Basic.Button {
                    objectName: "pinCueButton"
                    text: qsTr("Przypnij")
                    enabled: anchorClip.currentIndex >= 0
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: lane.controller.pinCue(anchorDialog.cueId, anchorClip.currentValue)
                }
                Basic.Button {
                    id: cancelAnchor
                    objectName: "cancelCueAnchorButton"
                    text: qsTr("Anuluj")
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: anchorDialog.close()
                }
            }
        }
    }

    CaptionDialog {
        id: pickerDialog
        objectName: "cuePicker"
        onOpened: {
            cuePicker.currentIndex = Math.max(0, lane.visibleCues.findIndex(
                cue => cue.cueId === lane.controller.selectedCueId))
            cuePicker.forceActiveFocus()
        }

        contentItem: ColumnLayout {
            spacing: 8
            CaptionLabel { text: qsTr("Wybierz napis z widocznego zakresu osi") }
            Basic.ComboBox {
                id: cuePicker
                objectName: "cuePickerCombo"
                Layout.fillWidth: true
                popup.font.family: cuePicker.font.family
                Accessible.name: qsTr("Napisy w widocznym zakresie osi")
                model: pickerDialog.visible ? lane.visibleCues.map(cue =>
                    qsTr("%1–%2 s · %3").arg(cue.startSeconds).arg(cue.endSeconds)
                        .arg(lane.cueLabel(cue).split(/\r?\n/, 1)[0])) : []
            }
            Basic.Button {
                objectName: "selectCueButton"
                text: qsTr("Zaznacz")
                enabled: cuePicker.currentIndex >= 0
                Keys.onReturnPressed: clicked()
                Keys.onEnterPressed: clicked()
                onClicked: {
                    const cue = lane.visibleCues[cuePicker.currentIndex]
                    if (cue && lane.controller.selectCue(cue.cueId))
                        pickerDialog.close()
                }
            }
        }
    }
}
