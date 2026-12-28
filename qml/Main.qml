import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Templates as Templates
import QtQuick.Window
import Montaz

Window {
    id: editor
    objectName: "editorWindow"

    readonly property EditorController editorController: document
    readonly property ExportController exportController: exporter
    readonly property DocumentController documentController: projectDocument
    // Osadzony widok pozwala gospodarzowi zarządzać zamykaniem własnego okna.
    property bool confirmUnsavedOnClose: false
    property bool recoveryEnabled: false
    property url recoveryDirectory
    property bool layoutPersistenceEnabled: false
    property url layoutTestDirectory
    readonly property int defaultLibraryWidth: 272
    readonly property int defaultPropertiesWidth: 228
    readonly property int defaultTimelineHeight: 291
    property int preferredLibraryWidth: defaultLibraryWidth
    property int preferredPropertiesWidth: defaultPropertiesWidth
    property int preferredTimelineHeight: defaultTimelineHeight
    readonly property int libraryWidth: librarySplitter.currentSize
    readonly property int propertiesWidth: propertiesSplitter.currentSize
    readonly property int timelineHeight: timelineSplitter.currentSize
    property bool previewFullscreen: false
    property Item previewReturnFocus
    property Item shortcutsReturnFocus
    property size previewReturnSize
    property bool previewReturnMaximized: false
    property bool documentCloseApproved: false
    property bool queueCloseApproved: false
    property bool closingAfterExport: false
    property bool trimNumbersPending: false
    property bool audioInspectorOpen: false
    readonly property bool audioInspectorVisible: audioInspectorOpen && !document.trimActive

    Basic.Dialog {
        id: freezeFrameDialog
        objectName: "freezeFrameDialog"
        parent: Controls.Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(390, parent ? parent.width - 32 : 390)
        padding: 18
        modal: true
        focus: true
        closePolicy: Controls.Popup.CloseOnEscape
        header: null
        title: resizing ? qsTr("Długość zamrożenia") : qsTr("Zamrożenie klatki")
        font.family: "Segoe UI"
        font.pixelSize: 14
        palette.button: "#242b33"
        palette.buttonText: editor.textColor

        property string clipId
        property bool resizing: false
        property string editError

        background: Rectangle {
            color: editor.surfaceColor
            border.color: editor.borderColor
            radius: 8
        }

        function openFor(clip) {
            clipId = clip.clipId
            resizing = !!clip.isFreezeFrame
            freezeDuration.text = resizing ? String(clip.freezeFrameDurationUs / 1000000).replace(".", ",") : "2"
            editError = ""
            open()
        }

        function applyFields() {
            const value = freezeDuration.text.trim().replace(",", ".")
            const duration = /^(?:\d+(?:\.\d{0,6})?|\.\d{1,6})$/.test(value)
                ? Math.round(Number(value) * 1000000) : NaN
            if (!(duration >= 100000 && duration <= 60000000)) {
                editError = qsTr("Podaj długość zamrożenia od 0,1 do 60 s.")
                return
            }
            const applied = resizing ? document.setFreezeFrameDuration(clipId, duration)
                : document.insertFreezeFrame(clipId, duration)
            if (applied)
                close()
            else
                editError = document.freezeFrameError
        }

        onOpened: {
            freezeDuration.forceActiveFocus()
            freezeDuration.selectAll()
        }

        contentItem: ColumnLayout {
            spacing: 10

            Basic.Label {
                Layout.fillWidth: true
                color: editor.textColor
                font.bold: true
                text: freezeFrameDialog.title
            }

            RowLayout {
                Layout.fillWidth: true
                Basic.Label {
                    color: editor.textColor
                    text: qsTr("Czas (s)")
                }
                Basic.TextField {
                    id: freezeDuration
                    objectName: "freezeFrameDuration"
                    Layout.fillWidth: true
                    color: editor.textColor
                    selectByMouse: true
                    Accessible.name: qsTr("Czas zamrożenia w sekundach")
                    onAccepted: freezeFrameDialog.applyFields()
                    background: Rectangle {
                        color: editor.color
                        border.color: freezeDuration.activeFocus ? editor.accentColor : editor.borderColor
                        radius: 4
                    }
                }
            }

            Basic.Label {
                Layout.fillWidth: true
                visible: text.length > 0
                wrapMode: Text.WordWrap
                color: "#ffb5ad"
                text: freezeFrameDialog.editError
                Accessible.role: Accessible.AlertMessage
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight
                Basic.Button {
                    objectName: "freezeFrameCancel"
                    text: qsTr("Anuluj")
                    onClicked: freezeFrameDialog.close()
                }
                Basic.Button {
                    objectName: "freezeFrameApply"
                    text: qsTr("Zastosuj")
                    onClicked: freezeFrameDialog.applyFields()
                }
            }
        }
    }

    Basic.Dialog {
        id: videoTransitionDialog
        objectName: "videoTransitionDialog"
        parent: Controls.Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(460, parent ? parent.width - 32 : 460)
        padding: 20
        modal: true
        focus: true
        font.family: "Segoe UI"
        font.pixelSize: 14
        palette.window: editor.surfaceColor
        palette.base: editor.color
        palette.button: "#242b33"
        palette.text: editor.textColor
        palette.windowText: editor.textColor
        palette.buttonText: editor.textColor
        palette.highlight: "#2a4946"
        palette.highlightedText: editor.textColor
        title: qsTr("Przejście po ujęciu")
        header: null

        property string clipId
        property string toId
        property real maxDurationUs
        property bool fadeAudioRequested
        property string editError

        background: Rectangle {
            color: editor.surfaceColor
            border.color: editor.borderColor
            radius: 8
        }

        onOpened: transitionKind.forceActiveFocus()

        function openFor(clip) {
            const transition = clip.transition
            clipId = clip.clipId
            toId = transition.toId
            maxDurationUs = transition.maxDurationUs
            transitionKind.currentIndex = transition.kind || 1
            transitionDuration.text = seconds(transition.durationUs || Math.min(500000, maxDurationUs))
            fadeAudioRequested = transition.fadeAudio && transition.kind !== 4
            editError = ""
            open()
        }

        function seconds(us) {
            return String(us / 1000000).replace(".", ",")
        }

        function applyFields() {
            const kind = transitionKind.currentIndex
            const value = transitionDuration.text.trim().replace(",", ".")
            const duration = /^(?:\d+(?:\.\d{0,6})?|\.\d{1,6})$/.test(value)
                ? Math.round(Number(value) * 1000000) : NaN
            if (kind !== 0 && !(duration >= 100000 && duration <= maxDurationUs)) {
                editError = qsTr("Wpisz czas od 0,1 do %1 s.").arg(seconds(maxDurationUs))
                return
            }
            const clip = document.selectedVideoClip
            if (clip.clipId === clipId && clip.transition.toId === toId
                    && document.setVideoTransition(clipId, kind, kind === 0 ? 0 : duration,
                                                   transitionAudio.checked)) {
                close()
            } else {
                editError = qsTr("Sprawdź zaznaczenie, sąsiednie ujęcie i czas przejścia.")
            }
        }

        contentItem: ColumnLayout {
            spacing: 10

            Basic.Label {
                Layout.fillWidth: true
                color: editor.textColor
                font.bold: true
                text: videoTransitionDialog.title
            }

            Basic.ComboBox {
                id: transitionKind
                objectName: "videoTransitionKind"
                Layout.fillWidth: true
                Accessible.name: qsTr("Rodzaj przejścia")
                model: [qsTr("Brak przejścia"), qsTr("Przenikanie"), qsTr("Przesuwanie w lewo"),
                        qsTr("Rozmycie z przenikaniem"), qsTr("Tylko dźwięk")]
            }

            RowLayout {
                Layout.fillWidth: true
                enabled: transitionKind.currentIndex !== 0
                Basic.Label {
                    color: editor.textColor
                    text: qsTr("Czas (s)")
                }
                Basic.TextField {
                    id: transitionDuration
                    objectName: "videoTransitionDuration"
                    Layout.fillWidth: true
                    color: editor.textColor
                    selectByMouse: true
                    Accessible.name: qsTr("Czas przejścia w sekundach")
                    onAccepted: videoTransitionDialog.applyFields()
                    background: Rectangle {
                        color: editor.color
                        border.color: transitionDuration.activeFocus ? editor.accentColor : editor.borderColor
                        radius: 4
                    }
                }
            }

            Basic.CheckBox {
                id: transitionAudio
                objectName: "videoTransitionAudio"
                Layout.fillWidth: true
                enabled: transitionKind.currentIndex > 0 && transitionKind.currentIndex < 4
                checked: transitionKind.currentIndex === 4 || videoTransitionDialog.fadeAudioRequested
                onToggled: videoTransitionDialog.fadeAudioRequested = checked
                text: transitionKind.currentIndex === 4 ? qsTr("Przejście obejmuje sparowany dźwięk")
                                                       : qsTr("Uwzględnij sparowany dźwięk")
            }

            Basic.Label {
                Layout.fillWidth: true
                visible: transitionKind.currentIndex === 4 || (transitionAudio.enabled && transitionAudio.checked)
                wrapMode: Text.WordWrap
                color: editor.mutedColor
                text: qsTr("Dźwięk pierwszego ujęcia łagodnie cichnie do zera przy cięciu. Dźwięk kolejnego narasta od zera w drugiej połowie przejścia.")
            }

            Basic.Label {
                Layout.fillWidth: true
                visible: text.length > 0
                wrapMode: Text.WordWrap
                color: "#ffb5ad"
                text: videoTransitionDialog.editError
                Accessible.role: Accessible.AlertMessage
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight
                Basic.Button {
                    objectName: "videoTransitionCancel"
                    text: qsTr("Anuluj")
                    onClicked: videoTransitionDialog.close()
                }
                Basic.Button {
                    objectName: "videoTransitionApply"
                    text: qsTr("Zastosuj")
                    onClicked: videoTransitionDialog.applyFields()
                }
            }
        }
    }

    Basic.Dialog {
        id: videoTransformDialog
        objectName: "videoTransformDialog"
        parent: Controls.Overlay.overlay
        anchors.centerIn: parent
        width: 460
        padding: 20
        modal: true
        focus: true
        font.family: "Segoe UI"
        font.pixelSize: 14
        palette.window: editor.surfaceColor
        palette.base: editor.color
        palette.button: "#242b33"
        palette.text: editor.textColor
        palette.windowText: editor.textColor
        palette.buttonText: editor.textColor
        palette.highlight: "#2a4946"
        palette.highlightedText: editor.textColor
        title: qsTr("Pozycja, skala i obrót")
        property string clipId
        property string editError

        header: null
        background: Rectangle {
            color: editor.surfaceColor
            border.color: editor.borderColor
            radius: 8
        }

        onOpened: xField.forceActiveFocus()

        function openFor(transform) {
            clipId = transform.clipId
            xField.text = String(transform.x).replace(".", ",")
            yField.text = String(transform.y).replace(".", ",")
            scaleField.text = String(transform.scale).replace(".", ",")
            rotationField.text = String(transform.rotation).replace(".", ",")
            editError = ""
            open()
        }

        function decimal(field) {
            const value = field.text.trim().replace(",", ".")
            return /^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?$/.test(value) ? Number(value) : NaN
        }

        function applyTransform(x, y, scale, rotation) {
            if (document.selectedVideoTransform.clipId === clipId
                    && document.setVideoTransform(clipId, x, y, scale, rotation)) {
                close()
            } else {
                editError = qsTr("Sprawdź zakresy wartości i zaznaczenie klipu.")
            }
        }

        function applyFields() {
            applyTransform(decimal(xField), decimal(yField), decimal(scaleField), decimal(rotationField))
        }

        component TransformLabel: Basic.Label {
            color: editor.textColor
            font.family: videoTransformDialog.font.family
            font.pixelSize: videoTransformDialog.font.pixelSize
        }

        component TransformField: Basic.TextField {
            id: field
            Layout.fillWidth: true
            implicitHeight: 34
            leftPadding: 10
            rightPadding: 10
            selectByMouse: true
            inputMethodHints: Qt.ImhFormattedNumbersOnly
            background: Rectangle {
                radius: 5
                color: editor.color
                border.color: field.activeFocus ? editor.accentColor : editor.borderColor
                border.width: field.activeFocus ? 2 : 1
            }
        }

        component TransformButton: Basic.Button {
            id: button
            property bool primary: false
            implicitHeight: 36
            leftPadding: 14
            rightPadding: 14
            focusPolicy: Qt.StrongFocus
            palette.buttonText: primary ? "#102421" : editor.textColor
            background: Rectangle {
                radius: 5
                color: button.primary ? (button.down ? "#4ebdac" : editor.accentColor)
                                      : (button.down ? "#2a4946" : "#242b33")
                border.color: button.activeFocus ? editor.textColor : editor.borderColor
                border.width: button.activeFocus ? 2 : (button.primary ? 0 : 1)
            }
        }

        contentItem: ColumnLayout {
            spacing: 12

            TransformLabel {
                text: videoTransformDialog.title
                font.pixelSize: 18
                font.weight: Font.DemiBold
            }

            TransformLabel {
                Layout.fillWidth: true
                color: editor.mutedColor
                wrapMode: Text.WordWrap
                text: qsTr("Pozycja (0, 0) to środek kadru. Dodatnie X przesuwa obraz w prawo, a dodatnie Y w dół. Skala 1 to 100%.")
            }

            TransformLabel {
                Layout.fillWidth: true
                visible: !!document.selectedVideoTransform.animated
                wrapMode: Text.WordWrap
                text: qsTr("Ujęcie ma animację. Te wartości bazowe zaczną działać po usunięciu wszystkich punktów.")
            }

            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 16
                rowSpacing: 8

                TransformLabel { text: xField.Accessible.name }
                TransformField {
                    id: xField
                    objectName: "videoTransformX"
                    onAccepted: videoTransformDialog.applyFields()
                    Accessible.name: qsTr("Pozycja X (−2 do 2)")
                }
                TransformLabel { text: yField.Accessible.name }
                TransformField {
                    id: yField
                    objectName: "videoTransformY"
                    onAccepted: videoTransformDialog.applyFields()
                    Accessible.name: qsTr("Pozycja Y (−2 do 2)")
                }
                TransformLabel { text: scaleField.Accessible.name }
                TransformField {
                    id: scaleField
                    objectName: "videoTransformScale"
                    onAccepted: videoTransformDialog.applyFields()
                    Accessible.name: qsTr("Skala (0,05 do 8)")
                }
                TransformLabel { text: rotationField.Accessible.name }
                TransformField {
                    id: rotationField
                    objectName: "videoTransformRotation"
                    onAccepted: videoTransformDialog.applyFields()
                    Accessible.name: qsTr("Obrót (−360° do 360°)")
                }
            }

            Basic.ComboBox {
                id: presetSelector
                objectName: "videoTransformPreset"
                Layout.fillWidth: true
                implicitHeight: 36
                focusPolicy: Qt.StrongFocus
                background: Rectangle {
                    radius: 5
                    color: presetSelector.down ? "#2a4946" : "#242b33"
                    border.color: presetSelector.activeFocus ? editor.accentColor : editor.borderColor
                    border.width: presetSelector.activeFocus ? 2 : 1
                }
                Accessible.name: qsTr("Obraz w obrazie")
                model: [qsTr("Mały kadr w narożniku…"), qsTr("Lewy górny"), qsTr("Prawy górny"),
                        qsTr("Lewy dolny"), qsTr("Prawy dolny")]
                currentIndex: 0
                onActivated: index => {
                    if (index > 0) {
                        // 25% rozmiaru profilu i 5% marginesu od krawędzi.
                        videoTransformDialog.applyTransform(index % 2 ? -0.325 : 0.325,
                                                           index < 3 ? -0.325 : 0.325, 0.25, 0)
                    }
                    currentIndex = 0
                }
            }

            TransformLabel {
                Layout.fillWidth: true
                padding: 10
                color: "#ffc4bc"
                visible: text.length > 0
                wrapMode: Text.WordWrap
                text: videoTransformDialog.editError
                background: Rectangle {
                    radius: 5
                    color: "#39272a"
                    border.color: "#a66562"
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                TransformButton {
                    objectName: "videoTransformReset"
                    text: qsTr("Resetuj")
                    onClicked: videoTransformDialog.applyTransform(0, 0, 1, 0)
                }
                Item { Layout.fillWidth: true }
                TransformButton {
                    objectName: "videoTransformCancel"
                    text: qsTr("Anuluj")
                    onClicked: videoTransformDialog.close()
                }
                TransformButton {
                    objectName: "videoTransformApply"
                    primary: true
                    text: qsTr("Zastosuj")
                    onClicked: videoTransformDialog.applyFields()
                }
            }
        }
    }

    Component.onCompleted: {
        projectDocument.recoveryDirectory = editor.recoveryDirectory
        projectDocument.recoveryEnabled = editor.recoveryEnabled
        const sizes = layoutStore.load(layoutPersistenceEnabled, layoutTestDirectory)
        preferredLibraryWidth = sizes.libraryWidth ?? defaultLibraryWidth
        preferredPropertiesWidth = sizes.propertiesWidth ?? defaultPropertiesWidth
        preferredTimelineHeight = sizes.timelineHeight ?? defaultTimelineHeight
    }

    PanelLayoutStore { id: layoutStore }

    Timer {
        id: saveLayoutTimer
        interval: 250
        onTriggered: editor.savePanelLayout()
    }

    function scheduleLayoutSave() {
        if (layoutPersistenceEnabled || layoutTestDirectory.toString().length > 0)
            saveLayoutTimer.restart()
    }

    function savePanelLayout() {
        saveLayoutTimer.stop()
        return layoutStore.save(layoutPersistenceEnabled, layoutTestDirectory, {
            libraryWidth: preferredLibraryWidth,
            propertiesWidth: preferredPropertiesWidth,
            timelineHeight: preferredTimelineHeight
        })
    }

    function resetPanelLayout() {
        preferredLibraryWidth = defaultLibraryWidth
        preferredPropertiesWidth = defaultPropertiesWidth
        preferredTimelineHeight = defaultTimelineHeight
        scheduleLayoutSave()
    }

    EditorController { id: document }
    DocumentController {
        id: projectDocument
        objectName: "documentController"
        editor: document
        exporter: exporter
        onOpenFileRequested: projectOpenDialog.open()
        onSaveFileRequested: projectSaveDialog.open()
        onUnsavedChangesRequested: {
            unsavedDialog.decision = DocumentController.Cancel
            unsavedDialog.open()
        }
        onCloseApproved: {
            editor.documentCloseApproved = true
            Qt.callLater(() => editor.close())
        }
    }

    RecoveryDialog {
        id: recoveryDialog
        controller: projectDocument
        surfaceColor: editor.surfaceColor
        textColor: editor.textColor
        mutedColor: editor.mutedColor
        borderColor: editor.borderColor
        accentColor: editor.accentColor
    }

    FileDialog {
        id: projectOpenDialog
        objectName: "projectOpenDialog"
        title: qsTr("Otwórz projekt")
        fileMode: FileDialog.OpenFile
        nameFilters: [qsTr("Projekt Montaż Filmów (*.montaz)")]
        acceptLabel: qsTr("Otwórz")
        rejectLabel: qsTr("Anuluj")
        onAccepted: projectDocument.openFile(selectedFile)
        onRejected: projectDocument.cancelFileDialog()
    }

    FileDialog {
        id: projectSaveDialog
        objectName: "projectSaveDialog"
        title: qsTr("Zapisz projekt jako")
        fileMode: FileDialog.SaveFile
        options: FileDialog.DontConfirmOverwrite
        nameFilters: [qsTr("Projekt Montaż Filmów (*.montaz)")]
        defaultSuffix: "montaz"
        acceptLabel: qsTr("Zapisz")
        rejectLabel: qsTr("Anuluj")
        onAccepted: projectDocument.saveFile(selectedFile)
        onRejected: projectDocument.cancelFileDialog()
    }

    Controls.Popup {
        id: unsavedDialog
        objectName: "unsavedChangesDialog"
        parent: Controls.Overlay.overlay
        anchors.centerIn: parent
        width: 440
        padding: 20
        modal: true
        focus: true
        closePolicy: Controls.Popup.CloseOnEscape
        property int decision: DocumentController.Cancel
        onOpened: unsavedSaveButton.forceActiveFocus()
        onClosed: projectDocument.resolveUnsaved(decision)

        background: Rectangle {
            radius: 8
            color: editor.surfaceColor
            border.color: editor.borderColor
        }

        contentItem: ColumnLayout {
            spacing: 16
            UiText {
                Layout.fillWidth: true
                text: qsTr("Zapisać zmiany w projekcie „%1”?").arg(projectDocument.fileName)
                font.pixelSize: 18
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                ProjectButton {
                    id: unsavedSaveButton
                    objectName: "unsavedSaveButton"
                    text: qsTr("Zapisz")
                    onClicked: {
                        unsavedDialog.decision = DocumentController.Save
                        unsavedDialog.close()
                    }
                }
                ProjectButton {
                    objectName: "unsavedDiscardButton"
                    text: qsTr("Odrzuć")
                    onClicked: {
                        unsavedDialog.decision = DocumentController.Discard
                        unsavedDialog.close()
                    }
                }
                ProjectButton {
                    objectName: "unsavedCancelButton"
                    text: qsTr("Anuluj")
                    onClicked: unsavedDialog.close()
                }
            }
        }
    }

    ExportController {
        id: exporter
        objectName: "exportController"
        onChanged: {
            if (editor.closingAfterExport && !busy)
                Qt.callLater(() => editor.close())
        }
    }

    ExportQueueDialog {
        id: exportQueue
        parent: Controls.Overlay.overlay
        controller: exporter
        editorController: document
        projectFile: projectDocument.fileUrl
        recoveryFile: projectDocument.recoveryFileUrl
        canAdd: !projectDocument.busy && !editor.closingAfterExport && !editor.documentCloseApproved
            && !document.relinking && !document.trimActive && !document.moveActive
            && document.timelineDurationUs > 0
        surfaceColor: editor.surfaceColor
        fieldColor: editor.color
        textColor: editor.textColor
        mutedColor: editor.mutedColor
        borderColor: editor.borderColor
        accentColor: editor.accentColor
        onClosed: {
            if (!editor.queueCloseApproved && !editor.closingAfterExport && !unsavedDialog.visible)
                queueButton.forceActiveFocus()
        }
    }

    Controls.Popup {
        id: queueCloseConfirmation
        objectName: "queueCloseConfirmation"
        parent: Controls.Overlay.overlay
        anchors.centerIn: parent
        width: 460
        padding: 20
        modal: true
        focus: true
        closePolicy: Controls.Popup.CloseOnEscape
        onOpened: stayOpenButton.forceActiveFocus()
        onClosed: {
            if (editor.queueCloseApproved) {
                exportQueue.close()
                Qt.callLater(() => editor.close())
            }
        }

        background: Rectangle {
            radius: 8
            color: editor.surfaceColor
            border.color: editor.borderColor
        }
        contentItem: ColumnLayout {
            spacing: 16
            UiText {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("Zamknąć program? Lista zadań zniknie, a niezakończone eksporty zostaną przerwane.")
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                ProjectButton {
                    id: stayOpenButton
                    objectName: "queueStayOpen"
                    text: qsTr("Wróć")
                    onClicked: queueCloseConfirmation.close()
                }
                ProjectButton {
                    objectName: "queueConfirmClose"
                    text: qsTr("Zamknij program")
                    onClicked: {
                        editor.queueCloseApproved = true
                        queueCloseConfirmation.close()
                    }
                }
            }
        }
    }

    readonly property bool editingText: document.isTextEditing(activeFocusItem)
    TransformKeyframesDialog {
        id: keyframesDialog
        parent: Controls.Overlay.overlay
        controller: editor.editorController
        surfaceColor: editor.surfaceColor
        fieldColor: editor.color
        textColor: editor.textColor
        mutedColor: editor.mutedColor
        borderColor: editor.borderColor
        accentColor: editor.accentColor
    }

    BackgroundRemovalDialog {
        id: backgroundDialog
        parent: Controls.Overlay.overlay
        controller: editor.editorController
        surfaceColor: editor.surfaceColor
        fieldColor: editor.color
        textColor: editor.textColor
        mutedColor: editor.mutedColor
        borderColor: editor.borderColor
    }

    readonly property bool documentActionPending: unsavedDialog.visible || recoveryDialog.visible
        || exportQueue.visible || exportQueue.fileDialogVisible || queueCloseConfirmation.visible
        || keyframesDialog.visible || freezeFrameDialog.visible || backgroundDialog.visible
        || (!!timelinePanel.contentItem
            && (timelinePanel.contentItem.silenceDialogOpen || timelinePanel.contentItem.sceneDialogOpen
                || timelinePanel.contentItem.trackingDialogOpen || timelinePanel.contentItem.verticalDialogOpen))
        || projectSettings.visible || cacheSettings.visible
        || !!playerPanel.contentItem?.gpuDialogOpen || editor.documentCloseApproved
    readonly property bool captionInteractionPending: !!timelinePanel.contentItem
        && timelinePanel.contentItem.captionInteractionPending
    readonly property bool resizingPanels: librarySplitter.pressed || propertiesSplitter.pressed || timelineSplitter.pressed
    readonly property bool editorShortcutsBlocked: previewFullscreen || resizingPanels
    readonly property bool timelineEditsEnabled: !editorShortcutsBlocked && !documentActionPending && !captionInteractionPending
        && !projectDocument.busy && !closingAfterExport && !document.relinking
    readonly property bool timelineEditMenuOpen: !!timelinePanel.contentItem
        && timelinePanel.contentItem.editMenuOpen
    readonly property bool shortcutOverlayOpen: shortcutsHelp.visible || documentActionPending || captionInteractionPending
        || timelineEditMenuOpen || videoTransformDialog.visible || videoTransitionDialog.visible
        || projectOpenDialog.visible || projectSaveDialog.visible || exportDialog.fileDialogVisible
        || exportCodecSelector.popup.visible || exportEncoderSelector.popup.visible || exportCaptionSelector.popup.visible
        || !!libraryPanel.contentItem?.shortcutOverlayOpen || !!playerPanel.contentItem?.shortcutOverlayOpen
        || !!propertiesPanel.contentItem?.previewModeBlocked
    readonly property bool shortcutsAvailable: !shortcutOverlayOpen && !editingText && !resizingPanels
    readonly property bool timelineShortcutsEnabled: timelineEditsEnabled && shortcutsAvailable && !videoLayerMoveActive
    readonly property bool rippleTrimShortcutsEnabled: timelineShortcutsEnabled
        && document.canRippleTrimToPlayhead
    readonly property bool clipClipboardEnabled: timelineEditsEnabled && !document.trimActive && !document.moveActive
    readonly property bool transportShortcutsEnabled: shortcutsAvailable
        && (document.canPreview || document.trimActive) && !document.moveActive && !videoLayerMoveActive
        && !(document.trimActive && trimNumbersPending)
    readonly property bool canEnterPreviewFullscreen: !editorShortcutsBlocked && document.canPreview
        && shortcutsAvailable
        && !document.trimActive && !document.moveActive && !document.relinking
        && !document.colorComparisonActive && !projectDocument.busy && !closingAfterExport
        && !libraryPanel.contentItem?.previewModeBlocked && !playerPanel.contentItem?.previewModeBlocked
        && !propertiesPanel.contentItem?.previewModeBlocked && !timelinePanel.contentItem?.previewModeBlocked
    readonly property bool videoLayerMoveActive: !!timelinePanel.contentItem && timelinePanel.contentItem.videoLayerMoveArea !== null
    readonly property bool timelineGestureActive: document.trimActive || document.moveActive || videoLayerMoveActive
    readonly property bool canOpenShortcutsHelp: !editorShortcutsBlocked && !shortcutOverlayOpen
        && !timelineGestureActive

    function openShortcutsHelp() {
        if (canOpenShortcutsHelp) {
            shortcutsReturnFocus = activeFocusItem
            shortcutsHelp.open()
        }
    }

    ShortcutsHelp {
        id: shortcutsHelp
        parent: Controls.Overlay.overlay
        surfaceColor: editor.surfaceColor
        fieldColor: editor.color
        textColor: editor.textColor
        mutedColor: editor.mutedColor
        borderColor: editor.borderColor
        accentColor: editor.accentColor
        onClosed: {
            const previous = editor.shortcutsReturnFocus
            editor.shortcutsReturnFocus = null
            if (previous && previous.visible && previous.enabled)
                previous.forceActiveFocus(Qt.ShortcutFocusReason)
            else
                shortcutsHelpButton.forceActiveFocus(Qt.ShortcutFocusReason)
        }
    }

    Shortcut {
        sequence: "F1"
        context: Qt.WindowShortcut
        enabled: editor.canOpenShortcutsHelp
        autoRepeat: false
        onActivated: editor.openShortcutsHelp()
    }

    function enterPreviewFullscreen() {
        if (!canEnterPreviewFullscreen || document.previewWindowInteractionBlocked())
            return
        previewReturnFocus = activeFocusItem
        previewReturnSize = Qt.size(workspace.width, workspace.height)
        previewReturnMaximized = visibility === Window.Maximized
        fullscreenControls.focus = false
        previewFullscreen = true
        fullscreenStage.forceActiveFocus(Qt.OtherFocusReason)
        fullscreenControlsTimer.restart()
        showFullScreen()
    }

    function leavePreviewFullscreen() {
        if (!previewFullscreen)
            return
        fullscreenControlsTimer.stop()
        fullscreenControls.focus = false
        if (previewReturnMaximized)
            showMaximized()
        else
            showNormal()
        previewFullscreen = false
        const focusItem = previewReturnFocus
        previewReturnFocus = null
        if (focusItem && focusItem.visible && focusItem.enabled)
            focusItem.forceActiveFocus(Qt.OtherFocusReason)
        else
            fullscreenPreviewButton.forceActiveFocus(Qt.OtherFocusReason)
    }

    Shortcut {
        sequence: "F11"
        context: Qt.WindowShortcut
        enabled: editor.previewFullscreen || editor.canEnterPreviewFullscreen
        autoRepeat: false
        onActivated: {
            if (editor.previewFullscreen)
                editor.leavePreviewFullscreen()
            else
                editor.enterPreviewFullscreen()
        }
    }
    Shortcut {
        sequence: "Escape"
        context: Qt.WindowShortcut
        enabled: editor.previewFullscreen
        autoRepeat: false
        onActivated: editor.leavePreviewFullscreen()
    }
    Shortcut {
        sequence: "Ctrl+Shift+B"
        context: Qt.WindowShortcut
        enabled: editor.timelineShortcutsEnabled && !document.trimActive && !document.moveActive
            && !!document.selectedVideoClip.clipId
        autoRepeat: false
        onActivated: backgroundDialog.openFor(document.selectedVideoClip)
    }
    Shortcut {
        sequence: "Ctrl+Shift+N"
        context: Qt.WindowShortcut
        enabled: editor.timelineShortcutsEnabled && !document.trimActive && !document.moveActive
            && !!document.selectedAudioClip.clipId
        autoRepeat: false
        onActivated: {
            editor.audioInspectorOpen = true
            Qt.callLater(() => {
                if (editor.audioInspectorVisible && propertiesPanel.contentItem)
                    propertiesPanel.contentItem.focusNoiseReduction()
            })
        }
    }
    Shortcut {
        sequence: "Ctrl+Shift+M"
        context: Qt.WindowShortcut
        enabled: editor.timelineShortcutsEnabled && editor.audioInspectorVisible && !document.moveActive
            && !!document.selectedAudioClip.clipId
        autoRepeat: false
        onActivated: {
            if (propertiesPanel.contentItem)
                propertiesPanel.contentItem.toggleNoiseReduction()
        }
    }
    Shortcut {
        sequence: "Ctrl+Shift+D"
        context: Qt.WindowShortcut
        enabled: editor.timelineShortcutsEnabled && !document.trimActive && !document.moveActive
            && document.selectedAudioClip.track === ClipModel.Music
        autoRepeat: false
        onActivated: {
            editor.audioInspectorOpen = true
            Qt.callLater(() => {
                if (editor.audioInspectorVisible && propertiesPanel.contentItem)
                    propertiesPanel.contentItem.focusMusicDucking()
            })
        }
    }
    Shortcut {
        sequence: "Ctrl+C"
        context: Qt.WindowShortcut
        enabled: editor.clipClipboardEnabled && editor.timelineShortcutsEnabled && !document.hasClipGroup
            && (document.canRemoveSelectedClip || !!document.selectedVideoLayerClipId)
        autoRepeat: false
        onActivated: document.copySelectedClip()
    }

    Shortcut {
        sequence: "Ctrl+V"
        context: Qt.WindowShortcut
        enabled: editor.clipClipboardEnabled && editor.timelineShortcutsEnabled && document.hasCopiedClip
            && document.previewMode === EditorController.Film
        autoRepeat: false
        onActivated: document.pasteClip()
    }

    Shortcut {
        sequence: "Ctrl+D"
        context: Qt.WindowShortcut
        enabled: editor.clipClipboardEnabled && editor.timelineShortcutsEnabled && !document.hasClipGroup
            && (document.canRemoveSelectedClip || !!document.selectedVideoLayerClipId)
        autoRepeat: false
        onActivated: document.duplicateSelectedClip()
    }

    Shortcut {
        sequence: "Ctrl+S"
        context: Qt.WindowShortcut
        enabled: !editor.editorShortcutsBlocked && editor.shortcutsAvailable
            && !projectDocument.busy && !editor.closingAfterExport
        autoRepeat: false
        onActivated: projectDocument.save()
    }
    Shortcut {
        sequence: "Ctrl+Shift+E"
        context: Qt.WindowShortcut
        enabled: !editor.editorShortcutsBlocked && editor.shortcutsAvailable && queueButton.enabled
        autoRepeat: false
        onActivated: exportQueue.open()
    }
    Shortcut {
        sequence: "Space"
        context: Qt.WindowShortcut
        enabled: editor.transportShortcutsEnabled
        autoRepeat: false
        onActivated: {
            if (document.trimActive) {
                if (!editor.trimNumbersPending)
                    document.playAroundTrim()
            } else {
                document.togglePlayback()
            }
        }
    }
    Shortcut {
        sequence: "Left"
        context: Qt.WindowShortcut
        enabled: editor.transportShortcutsEnabled
        onActivated: document.stepFrame(-1)
    }
    Shortcut {
        sequence: "Right"
        context: Qt.WindowShortcut
        enabled: editor.transportShortcutsEnabled
        onActivated: document.stepFrame(1)
    }
    Shortcut {
        sequence: "Home"
        context: Qt.WindowShortcut
        enabled: editor.previewFullscreen && document.canPreview
        autoRepeat: false
        onActivated: document.jumpToPreviewEdge(false)
    }
    Shortcut {
        sequence: "End"
        context: Qt.WindowShortcut
        enabled: editor.previewFullscreen && document.canPreview
        autoRepeat: false
        onActivated: document.jumpToPreviewEdge(true)
    }
    Shortcut {
        sequence: "I"
        context: Qt.WindowShortcut
        enabled: editor.timelineShortcutsEnabled && !document.trimActive && !document.moveActive
            && document.canMarkSourceFrame
        autoRepeat: false
        onActivated: document.markSourceIn()
    }
    Shortcut {
        sequence: "O"
        context: Qt.WindowShortcut
        enabled: editor.timelineShortcutsEnabled && !document.trimActive && !document.moveActive
            && document.canMarkSourceFrame
        autoRepeat: false
        onActivated: document.markSourceOut()
    }
    Shortcut {
        sequence: "S"
        context: Qt.WindowShortcut
        enabled: editor.timelineShortcutsEnabled && !document.trimActive && !document.moveActive
                 && (document.canSplitSelectedClip || document.canSplitSelectedCue)
        autoRepeat: false
        onActivated: {
            if (document.selectedCueId)
                document.splitSelectedCue()
            else
                document.splitSelectedClip()
        }
    }
    Shortcut {
        sequence: "Q"
        context: Qt.WindowShortcut
        enabled: editor.rippleTrimShortcutsEnabled
        autoRepeat: false
        onActivated: document.rippleTrimToPlayhead(true)
    }
    Shortcut {
        sequence: "W"
        context: Qt.WindowShortcut
        enabled: editor.rippleTrimShortcutsEnabled
        autoRepeat: false
        onActivated: document.rippleTrimToPlayhead(false)
    }
    Shortcut {
        sequence: "Delete"
        context: Qt.WindowShortcut
        enabled: editor.timelineShortcutsEnabled
                 && (document.canRemoveSelectedClip
                     || ((!!document.selectedCueId || !!document.selectedVideoLayerClipId)
                         && !document.trimActive && !document.moveActive))
        autoRepeat: false
        onActivated: {
            if (document.selectedVideoLayerClipId)
                document.removeVideoLayerClip(document.selectedVideoLayerClipId)
            else if (document.selectedCueId)
                document.removeSelectedCue()
            else
                document.removeSelectedClip(false)
        }
    }
    Shortcut {
        sequence: "Shift+Delete"
        context: Qt.WindowShortcut
        enabled: editor.timelineShortcutsEnabled && document.canRemoveSelectedClip
        autoRepeat: false
        onActivated: document.removeSelectedClip(true)
    }
    Shortcut {
        sequence: "Ctrl+Z"
        context: Qt.WindowShortcut
        enabled: editor.timelineShortcutsEnabled && !document.trimActive && !document.moveActive && document.canUndo
        autoRepeat: false
        onActivated: document.undo()
    }
    Shortcut {
        sequence: "Ctrl+Y"
        context: Qt.WindowShortcut
        enabled: editor.timelineShortcutsEnabled && !document.trimActive && !document.moveActive && document.canRedo
        autoRepeat: false
        onActivated: document.redo()
    }
    Shortcut {
        sequences: ["Return", "Enter"]
        context: Qt.WindowShortcut
        enabled: !editor.editorShortcutsBlocked && editor.shortcutsAvailable
            && document.trimActive && !editor.trimNumbersPending
        autoRepeat: false
        onActivated: document.commitTrim()
    }
    Shortcut {
        sequence: "Escape"
        context: Qt.WindowShortcut
        enabled: !editor.editorShortcutsBlocked && editor.shortcutsAvailable
            && (editor.timelineGestureActive || (!exportDialog.detailsExpanded
                && (document.selectedClipIds.length > 0 || document.selectedVideoLayerClipId.length > 0)))
        autoRepeat: false
        onActivated: {
            if (timelinePanel.contentItem && timelinePanel.contentItem.cancelVideoLayerMove())
                return
            if (document.moveActive)
                document.cancelMove()
            else if (document.trimActive)
                document.cancelTrim()
            else
                document.selectClip("")
        }
    }

    onActiveChanged: {
        if (!active) {
            librarySplitter?.cancelResize()
            propertiesSplitter?.cancelResize()
            timelineSplitter?.cancelResize()
            if (document.moveActive)
                document.cancelMove()
            if (timelinePanel.contentItem)
                timelinePanel.contentItem.cancelCaptionGesture()
        }
    }

    onClosing: close => {
        if (previewFullscreen)
            leavePreviewFullscreen()
        if (queueCloseConfirmation.visible || exportQueue.fileDialogVisible) {
            close.accepted = false
            return
        }
        if (exportQueue.items.length > 0 && !editor.queueCloseApproved
                && !editor.documentCloseApproved && !editor.closingAfterExport) {
            close.accepted = false
            queueCloseConfirmation.open()
            return
        }
        if (timelinePanel.contentItem) {
            timelinePanel.contentItem.closeTranscriptionDialog()
            timelinePanel.contentItem.closeSilenceDialog()
            timelinePanel.contentItem.closeSceneDialog()
            timelinePanel.contentItem.closeTrackingDialog()
            timelinePanel.contentItem.closeVerticalDialog()
        }
        document.cancelTranscription()
        document.cancelSilence()
        document.cancelScenes()
        document.cancelTracking()
        if (editor.confirmUnsavedOnClose && !editor.documentCloseApproved) {
            close.accepted = false
            editor.queueCloseApproved = false
            projectDocument.requestClose()
        } else if (close.accepted) {
            if (exporter.busy) {
                close.accepted = false
                editor.closingAfterExport = true
            }
            exporter.cancelQueue()
            if (close.accepted) {
                if (saveLayoutTimer.running)
                    savePanelLayout()
                document.shutdown()
            } else {
                exporter.cancel()
            }
        }
    }

    title: !projectDocument.dirty && projectDocument.fileUrl.toString() === ""
           ? qsTr("Montaż Filmów")
           : qsTr("%1%2 — Montaż Filmów").arg(projectDocument.fileName).arg(projectDocument.dirty ? "*" : "")
    minimumWidth: 1100
    minimumHeight: 700
    // Qt reports the available desktop in logical pixels. Leave room for the native frame.
    width: Math.max(minimumWidth, Math.min(1200, Screen.desktopAvailableWidth - 24))
    height: Math.max(minimumHeight, Math.min(760, Screen.desktopAvailableHeight - 48))
    visible: true
    color: "#14171c"

    readonly property color surfaceColor: "#1d2128"
    readonly property color borderColor: "#343b45"
    readonly property color textColor: "#eef2f6"
    readonly property color mutedColor: "#a8b2bf"
    readonly property color accentColor: "#61d8c6"
    readonly property int toolbarControlHeight: 34

    ProjectSettings {
        id: projectSettings
        parent: Controls.Overlay.overlay
        controller: document
        textColor: editor.textColor
        surfaceColor: editor.surfaceColor
        borderColor: editor.borderColor
        accentColor: editor.accentColor
        onClosed: projectSettingsButton.forceActiveFocus()
    }

    Settings {
        id: cacheSettings
        parent: Controls.Overlay.overlay
        media: document.timelineMedia
        textColor: editor.textColor
        surfaceColor: editor.surfaceColor
        borderColor: editor.borderColor
        accentColor: editor.accentColor
        onClosed: cacheSettingsButton.forceActiveFocus()
    }

    component UiText: Text {
        font.family: "Segoe UI"
        font.pixelSize: 14
        color: editor.textColor
        textFormat: Text.PlainText
    }

    component ToolbarSelector: Templates.ComboBox {
        id: selector
        required property string caption
        property string unprefixedOption: ""
        readonly property int optionHorizontalPadding: 10

        function captionFor(option: string): string {
            return option === unprefixedOption ? option : caption.arg(option)
        }

        implicitWidth: {
            // Reserve room for every option so changing the selection keeps the toolbar stable.
            let widestCaption = 0
            for (const option of model)
                widestCaption = Math.max(widestCaption, labelMetrics.advanceWidth(captionFor(option)))
            // Text layout can need more space than the FontMetrics advance at different DPI scales.
            return Math.ceil(widestCaption + leftPadding + rightPadding) + 6
        }
        implicitHeight: editor.toolbarControlHeight
        leftPadding: 10
        rightPadding: 30
        hoverEnabled: true
        focusPolicy: Qt.StrongFocus
        enabled: !exporter.busy && !editor.closingAfterExport
        Controls.ToolTip.visible: !popup.visible && (hovered || visualFocus) && Accessible.description.length > 0
        Controls.ToolTip.delay: 450
        Controls.ToolTip.text: Accessible.description
        Keys.onShortcutOverride: event => {
            if (event.key === Qt.Key_Space || event.key === Qt.Key_Up || event.key === Qt.Key_Down
                    || event.key === Qt.Key_Left || event.key === Qt.Key_Right)
                event.accepted = true
        }

        FontMetrics {
            id: labelMetrics
            font: selectorLabel.font
        }

        contentItem: UiText {
            id: selectorLabel
            text: selector.captionFor(selector.displayText)
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
            color: selector.enabled ? editor.textColor : editor.mutedColor
        }

        indicator: UiText {
            x: selector.width - 22
            height: selector.height
            verticalAlignment: Text.AlignVCenter
            text: "▾"
            color: selector.enabled ? editor.textColor : editor.mutedColor
        }

        background: Rectangle {
            radius: 5
            color: selector.down ? "#2a4946" : selector.hovered ? "#293e3e" : "#242b33"
            border.width: selector.visualFocus ? 2 : 1
            border.color: selector.visualFocus ? editor.textColor : editor.borderColor
        }

        delegate: Templates.ItemDelegate {
            id: option
            required property int index
            required property string modelData
            width: ListView.view ? ListView.view.width : selector.width
            implicitHeight: editor.toolbarControlHeight
            leftPadding: selector.optionHorizontalPadding
            rightPadding: selector.optionHorizontalPadding
            hoverEnabled: true
            text: modelData
            highlighted: selector.highlightedIndex === index
            Accessible.name: text
            contentItem: UiText {
                text: option.text
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                color: option.highlighted || option.hovered ? "#2a4946" : "#242b33"
                border.color: option.highlighted ? editor.accentColor : "transparent"
            }
        }

        popup: Templates.Popup {
            id: selectorPopup
            y: selector.height + 4
            width: Math.max(selector.width, implicitWidth)
            implicitWidth: {
                let widestOption = 0
                for (const option of selector.model)
                    widestOption = Math.max(widestOption, labelMetrics.advanceWidth(option))
                return Math.ceil(widestOption + 2 * selector.optionHorizontalPadding
                                 + leftPadding + rightPadding) + 6
            }
            padding: 1
            implicitHeight: contentItem.implicitHeight + topPadding + bottomPadding
            contentItem: ListView {
                implicitHeight: contentHeight
                model: selector.popup.visible ? selector.delegateModel : null
                currentIndex: selector.highlightedIndex
                interactive: false
                clip: true
            }
            background: Rectangle {
                radius: 5
                color: "#242b33"
                border.color: editor.borderColor
            }
        }
    }

    component HistoryButton: Templates.Button {
        id: button
        property bool compact: false
        property bool spaceActivatesButton: true
        property bool emphasized: false
        property bool selected: false
        leftPadding: emphasized ? 12 : compact ? 8 : 10
        rightPadding: leftPadding
        implicitWidth: Math.max(compact ? 0 : 76, contentItem.implicitWidth + leftPadding + rightPadding)
        implicitHeight: editor.toolbarControlHeight
        hoverEnabled: true
        focusPolicy: Qt.StrongFocus
        Accessible.name: text
        Controls.ToolTip.visible: (hovered || visualFocus)
            && (Accessible.description.length > 0 || buttonLabel.truncated)
        Controls.ToolTip.delay: 450
        Controls.ToolTip.text: Accessible.description || button.text
        Keys.onShortcutOverride: event => {
            if (spaceActivatesButton && event.key === Qt.Key_Space)
                event.accepted = true
        }

        contentItem: UiText {
            id: buttonLabel
            text: button.text
            elide: Text.ElideRight
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            font.weight: Font.DemiBold
            color: !button.enabled ? editor.mutedColor : button.emphasized ? "#102421" : editor.textColor
        }

        background: Rectangle {
            radius: 5
            color: {
                if (!button.enabled)
                    return "#242b33"
                if (button.emphasized)
                    return button.down ? "#4cb8a9" : button.hovered ? "#84e5d7" : editor.accentColor
                return button.down || button.selected ? "#2a4946" : button.hovered ? "#293e3e" : "#242b33"
            }
            border.width: button.visualFocus ? 2 : button.emphasized && button.enabled ? 0 : 1
            border.color: button.visualFocus ? (button.emphasized && button.enabled ? "#102421" : editor.textColor)
                                            : button.enabled ? editor.accentColor : editor.borderColor
        }
    }

    component ProjectButton: HistoryButton {
        Keys.onReturnPressed: event => {
            if (!event.isAutoRepeat)
                clicked()
        }
        Keys.onEnterPressed: event => {
            if (!event.isAutoRepeat)
                clicked()
        }
    }

    component FullscreenButton: ProjectButton {
        focusPolicy: Qt.TabFocus
        spaceActivatesButton: false
    }

    component PropertyValue: ColumnLayout {
        property alias label: fieldLabel.text
        property alias value: fieldValue.text

        spacing: 2

        UiText {
            id: fieldLabel
            Layout.fillWidth: true
            font.pixelSize: 12
            color: editor.mutedColor
            wrapMode: Text.Wrap
        }

        UiText {
            id: fieldValue
            Layout.fillWidth: true
            wrapMode: Text.Wrap
        }
    }

    component Panel: Rectangle {
        id: panel

        property string heading
        property int headingHeight: 36
        property int headingGap: 6
        property alias content: body.sourceComponent
        readonly property alias headingArea: headingArea
        readonly property Item contentItem: body.item

        implicitHeight: body.anchors.topMargin + (contentItem ? contentItem.implicitHeight : 0)
                        + body.anchors.bottomMargin
        color: editor.surfaceColor
        border.color: editor.borderColor
        radius: 8

        UiText {
            id: panelHeading
            x: 16
            height: panel.headingHeight
            verticalAlignment: Text.AlignVCenter
            font.weight: Font.DemiBold
            text: panel.heading
        }

        Rectangle {
            id: divider
            anchors.top: panelHeading.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: 1
            anchors.rightMargin: 1
            height: 1
            color: editor.borderColor
        }

        Item {
            id: headingArea
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: 16
            anchors.rightMargin: 16
            height: panel.headingHeight
        }

        Loader {
            id: body
            anchors.fill: parent
            anchors.topMargin: divider.y + divider.height + panel.headingGap
            anchors.leftMargin: 16
            anchors.rightMargin: 16
            anchors.bottomMargin: 8
        }
    }

    component EmptyState: Item {
        property alias text: caption.text

        UiText {
            id: caption
            anchors.centerIn: parent
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            color: editor.mutedColor
        }
    }

    FocusScope {
        id: fullscreenStage
        anchors.fill: parent
        visible: editor.previewFullscreen
        z: 1
        Accessible.name: qsTr("Pełnoekranowy podgląd")
        Accessible.description: qsTr("Spacja steruje odtwarzaniem. Strzałki zmieniają klatkę. Home i End przechodzą na początek i koniec.")

        Keys.onPressed: event => {
            if (!fullscreenControls.activeFocus
                    && (event.key === Qt.Key_Tab || event.key === Qt.Key_Backtab)) {
                fullscreenControlsTimer.restart()
                exitFullscreenButton.forceActiveFocus(Qt.TabFocusReason)
                event.accepted = true
            }
        }

        Rectangle {
            anchors.fill: parent
            color: "black"
        }

        Item {
            id: fullscreenImage
            anchors.fill: parent
        }

        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: fullscreenControls.visible ? Qt.ArrowCursor : Qt.BlankCursor
            onPositionChanged: fullscreenControlsTimer.restart()
            onClicked: {
                fullscreenControls.focus = false
                fullscreenStage.forceActiveFocus(Qt.MouseFocusReason)
                fullscreenControlsTimer.restart()
            }
            onDoubleClicked: editor.leavePreviewFullscreen()
        }

        Timer {
            id: fullscreenControlsTimer
            interval: 2600
        }

        FocusScope {
            id: fullscreenControls
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 20
            width: fullscreenButtons.implicitWidth + 16
            height: fullscreenButtons.implicitHeight + 16
            visible: fullscreenControlsTimer.running || activeFocus || fullscreenControlsHover.hovered

            HoverHandler {
                id: fullscreenControlsHover
                onHoveredChanged: if (!hovered && editor.previewFullscreen) fullscreenControlsTimer.restart()
            }

            Rectangle {
                anchors.fill: parent
                radius: 8
                color: "#de171b21"
            }

            RowLayout {
                id: fullscreenButtons
                anchors.centerIn: parent
                spacing: 6

                FullscreenButton {
                    compact: true
                    text: qsTr("◀")
                    Accessible.name: qsTr("Poprzednia klatka")
                    enabled: document.canPreview
                    onClicked: document.stepFrame(-1)
                }

                FullscreenButton {
                    text: document.playing ? qsTr("Pauza") : qsTr("Odtwórz")
                    enabled: document.canPreview
                    onClicked: document.togglePlayback()
                }

                FullscreenButton {
                    compact: true
                    text: qsTr("▶")
                    Accessible.name: qsTr("Następna klatka")
                    enabled: document.canPreview
                    onClicked: document.stepFrame(1)
                }

                FullscreenButton {
                    id: exitFullscreenButton
                    objectName: "exitFullscreenButton"
                    text: qsTr("Wyjdź z pełnego ekranu")
                    Accessible.description: qsTr("Przywróć okno edytora. Enter, Esc lub F11.")
                    onClicked: editor.leavePreviewFullscreen()
                }
            }
        }
    }

    ColumnLayout {
        id: workspace
        width: editor.previewFullscreen ? editor.previewReturnSize.width : editor.width
        height: editor.previewFullscreen ? editor.previewReturnSize.height : editor.height
        visible: !editor.previewFullscreen
        spacing: 0
        Keys.onPressed: event => {
            if (!event.isAutoRepeat && timelinePanel.contentItem)
                timelinePanel.contentItem.modifierChanged(event.key, true)
        }
        Keys.onReleased: event => {
            if (!event.isAutoRepeat && timelinePanel.contentItem)
                timelinePanel.contentItem.modifierChanged(event.key, false)
        }

        Rectangle {
            id: projectToolbar
            readonly property bool compact: width <= 1140
            readonly property int horizontalMargin: 12
            readonly property int groupSpacing: compact ? 6 : 8
            readonly property int buttonSpacing: compact ? 4 : 6
            // Use implicit sizes so changing rows does not feed item positions back into layout.
            readonly property real singleRowProjectWidth: width - 2 * horizontalMargin - 3 * groupSpacing
                - historyActions.implicitWidth - utilityActions.implicitWidth - exportActions.implicitWidth
            readonly property bool split: singleRowProjectWidth < projectActions.implicitWidth
            readonly property real projectActionsWidth: Math.max(singleRowProjectWidth, projectActions.implicitWidth)
            readonly property real firstRowY: split ? 6 : Math.round((height - editor.toolbarControlHeight) / 2)

            Layout.fillWidth: true
            Layout.preferredHeight: split ? 86 : 62
            color: editor.surfaceColor
            Accessible.role: Accessible.ToolBar
            Accessible.name: qsTr("Projekt i eksport")

            RowLayout {
                id: projectActions
                anchors.left: parent.left
                anchors.leftMargin: projectToolbar.horizontalMargin
                width: projectToolbar.projectActionsWidth
                y: projectToolbar.firstRowY
                spacing: projectToolbar.buttonSpacing

                Rectangle {
                    Layout.preferredWidth: 34
                    Layout.preferredHeight: editor.toolbarControlHeight
                    radius: 8
                    color: "#203936"

                    Rectangle {
                        anchors.centerIn: parent
                        width: 20
                        height: 14
                        radius: 3
                        color: "transparent"
                        border.color: editor.accentColor
                        border.width: 2
                    }

                    Rectangle {
                        anchors.centerIn: parent
                        width: 2
                        height: 19
                        rotation: 28
                        color: editor.accentColor
                    }
                }

                ProjectButton {
                    objectName: "newProjectButton"
                    compact: true
                    text: qsTr("Nowy")
                    Accessible.name: qsTr("Nowy projekt")
                    enabled: !projectDocument.busy && !editor.closingAfterExport
                    onClicked: projectDocument.newDocument()
                }
                ProjectButton {
                    objectName: "openProjectButton"
                    compact: true
                    text: qsTr("Otwórz")
                    Accessible.name: qsTr("Otwórz projekt")
                    enabled: !projectDocument.busy && !editor.closingAfterExport
                    onClicked: projectDocument.open()
                }
                ProjectButton {
                    objectName: "saveProjectButton"
                    compact: true
                    text: qsTr("Zapisz")
                    Accessible.name: qsTr("Zapisz projekt")
                    Accessible.description: qsTr("Zapisz projekt (Ctrl+S).")
                    enabled: !projectDocument.busy && !editor.closingAfterExport
                    onClicked: projectDocument.save()
                }
                ProjectButton {
                    objectName: "saveProjectAsButton"
                    compact: true
                    text: qsTr("Zapisz jako")
                    Accessible.name: qsTr("Zapisz projekt jako")
                    enabled: !projectDocument.busy && !editor.closingAfterExport
                    onClicked: projectDocument.saveAs()
                }
                UiText {
                    id: projectName
                    objectName: "projectFileName"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.preferredWidth: 96
                    leftPadding: 6
                    text: projectDocument.fileName + (projectDocument.dirty ? "*" : "")
                    elide: Text.ElideMiddle
                    font.weight: Font.DemiBold
                    Accessible.name: text
                    HoverHandler { id: projectNameHover }
                    Controls.ToolTip.visible: projectName.truncated && projectNameHover.hovered
                    Controls.ToolTip.delay: 450
                    Controls.ToolTip.text: projectName.text
                }
                ProjectButton {
                    id: audioInspectorButton
                    objectName: "audioInspectorButton"
                    compact: true
                    text: qsTr("Dźwięk")
                    selected: editor.audioInspectorVisible
                    enabled: !document.trimActive
                    Accessible.name: qsTr("Panel dźwięku")
                    Accessible.checkable: true
                    Accessible.checked: selected
                    Accessible.description: editor.audioInspectorVisible
                        ? qsTr("Wróć do właściwości klipu.")
                        : qsTr("Pokaż ściszanie muzyki, redukcję szumów, głośność klipu, wyciszenia i miernik dźwięku.")
                    onClicked: {
                        editor.audioInspectorOpen = !editor.audioInspectorOpen
                        if (editor.audioInspectorVisible)
                            Qt.callLater(() => {
                                if (editor.audioInspectorVisible && propertiesPanel.contentItem)
                                    propertiesPanel.contentItem.focusAudioInspector()
                            })
                    }
                }
            }

            Row {
                id: historyActions
                x: projectToolbar.horizontalMargin + projectToolbar.projectActionsWidth + projectToolbar.groupSpacing
                y: projectToolbar.firstRowY
                spacing: projectToolbar.buttonSpacing

                HistoryButton {
                    objectName: "undoButton"
                    compact: true
                    text: qsTr("Cofnij")
                    enabled: document.canUndo && !document.trimActive && !document.moveActive
                    Accessible.description: qsTr("Cofnij zmianę dokumentu (Ctrl+Z).")
                    onClicked: document.undo()
                }

                HistoryButton {
                    objectName: "redoButton"
                    compact: true
                    text: qsTr("Ponów")
                    enabled: document.canRedo && !document.trimActive && !document.moveActive
                    Accessible.description: qsTr("Ponów zmianę dokumentu (Ctrl+Y).")
                    onClicked: document.redo()
                }
            }

            Row {
                id: utilityActions
                x: projectToolbar.width - projectToolbar.horizontalMargin - implicitWidth
                    - (projectToolbar.split ? 0 : exportActions.implicitWidth + projectToolbar.groupSpacing)
                y: projectToolbar.firstRowY
                spacing: projectToolbar.buttonSpacing

                ProjectButton {
                    objectName: "resetLayoutButton"
                    compact: true
                    text: qsTr("Resetuj układ")
                    Accessible.description: qsTr("Przywróć domyślne rozmiary biblioteki, właściwości i osi czasu.")
                    onClicked: editor.resetPanelLayout()
                }

                ProjectButton {
                    id: shortcutsHelpButton
                    objectName: "shortcutsHelpButton"
                    compact: true
                    focusPolicy: Qt.TabFocus
                    enabled: editor.canOpenShortcutsHelp
                    text: qsTr("Skróty")
                    Accessible.name: qsTr("Skróty klawiaturowe")
                    Accessible.description: qsTr("Pokaż skróty klawiaturowe i modyfikatory myszy (F1).")
                    onClicked: editor.openShortcutsHelp()
                }
            }

            Row {
                id: exportActions
                anchors.right: parent.right
                anchors.rightMargin: projectToolbar.horizontalMargin
                y: projectToolbar.split ? parent.height - height - 6 : projectToolbar.firstRowY
                spacing: projectToolbar.groupSpacing

                ProjectButton {
                    id: queueButton
                    objectName: "exportQueueButton"
                    implicitWidth: Math.max(130, contentItem.implicitWidth + leftPadding + rightPadding)
                    compact: true
                    enabled: !editor.closingAfterExport && !editor.documentCloseApproved
                    text: exportQueue.current ? qsTr("Kolejka · %1%").arg(exportQueue.current.progress)
                        : exportQueue.pendingCount ? qsTr("Kolejka · %1").arg(exportQueue.pendingCount)
                        : exportQueue.hasError ? qsTr("Kolejka · błąd")
                        : exportQueue.hasFinished ? qsTr("Kolejka · wynik") : qsTr("Kolejka")
                    Accessible.name: qsTr("Kolejka eksportów")
                    Accessible.description: qsTr("Otwórz kolejkę eksportów (Ctrl+Shift+E). %1").arg(exportQueue.status)
                    onClicked: exportQueue.open()
                }

                ToolbarSelector {
                    id: exportCodecSelector
                    objectName: "exportCodecSelector"
                    caption: qsTr("Kodek: %1")
                    model: [qsTr("H.264"), qsTr("HEVC"), qsTr("AV1"), qsTr("HEVC HDR")]
                    currentIndex: exporter.codecChoice
                    Accessible.name: qsTr("Kodek obrazu w MP4")
                    Accessible.description: currentIndex === ExportController.HevcHdr
                        ? qsTr("HEVC Main10 zachowuje PQ albo HLG. Wybierz Auto lub CPU.")
                        : qsTr("H.264, HEVC i AV1 zapisują SDR Rec.709.")
                    onActivated: index => { exporter.codecChoice = index }
                }

                ToolbarSelector {
                    id: exportEncoderSelector
                    objectName: "exportEncoderSelector"
                    caption: qsTr("Koder: %1")
                    readonly property string d3d11Option: qsTr("D3D11/NVENC")
                    unprefixedOption: projectToolbar.compact ? d3d11Option : ""
                    model: [qsTr("Auto"), qsTr("NVIDIA"), qsTr("CPU"), d3d11Option]
                    currentIndex: exporter.encoderChoice
                    Accessible.name: qsTr("Koder obrazu")
                    Accessible.description: qsTr("D3D11/NVENC uruchamia próbny pełny render na karcie NVIDIA.")
                    onActivated: index => { exporter.encoderChoice = index }
                }

                ToolbarSelector {
                    id: exportCaptionSelector
                    objectName: "exportCaptionModeSelector"
                    caption: qsTr("Napisy: %1")
                    model: [qsTr("Wtop"), qsTr("Osobny SRT"), qsTr("Pomiń")]
                    currentIndex: exporter.captionMode
                    Accessible.name: qsTr("Tryb eksportu napisów")
                    Accessible.description: qsTr("Wtopienie zachowuje wygląd. Osobny SRT zapisuje tekst i czasy obok filmu.")
                    onActivated: index => { exporter.captionMode = index }
                }

                ProjectButton {
                    objectName: "exportButton"
                    emphasized: true
                    text: qsTr("Eksportuj MP4")
                    enabled: !exporter.busy && !exporter.queueRunning && !projectDocument.busy
                             && !editor.closingAfterExport
                             && !document.relinking && document.timelineDurationUs > 0
                    onClicked: exportDialog.chooseFile()
                }
            }

            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: editor.borderColor
            }
        }

        ColumnLayout {
            id: workspaceBody
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            Layout.topMargin: 10
            Layout.bottomMargin: 10
            spacing: 0

            ColumnLayout {
                id: workspaceNotices
                readonly property int bottomGap: implicitHeight > 0 ? 8 : 0
                Layout.fillWidth: true
                Layout.fillHeight: false
                Layout.bottomMargin: bottomGap
                spacing: 8

                UiText {
                    id: projectStatus
                    objectName: "projectStatus"
                    Layout.fillWidth: true
                    visible: text.length > 0
                    text: projectDocument.busy ? qsTr("Trwa odczyt lub zapis projektu…")
                                               : (projectDocument.error || projectDocument.recoveryError)
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    color: projectDocument.busy ? editor.mutedColor : "#ffb9ab"
                    Accessible.role: Accessible.AlertMessage

                    HoverHandler { id: projectStatusHover }
                    Controls.ToolTip.visible: projectStatus.truncated && projectStatusHover.hovered
                    Controls.ToolTip.delay: 500
                    Controls.ToolTip.text: projectStatus.text
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: document.srtMessage.length > 0

                    UiText {
                        id: srtStatus
                        objectName: "srtStatus"
                        Layout.fillWidth: true
                        text: document.srtMessage
                        wrapMode: Text.Wrap
                        maximumLineCount: 2
                        elide: Text.ElideRight
                        Accessible.role: Accessible.AlertMessage
                        Accessible.name: text

                        HoverHandler { id: srtStatusHover }
                        Controls.ToolTip {
                            visible: srtStatus.truncated && srtStatusHover.hovered
                            delay: 500
                            text: srtStatus.text
                        }
                    }

                    ProjectButton {
                        objectName: "cancelSrtButton"
                        visible: document.srtBusy
                        text: qsTr("Anuluj")
                        Accessible.name: qsTr("Anuluj operację SRT")
                        onClicked: document.cancelSrt()
                    }
                }

                ExportDialog {
                    id: exportDialog
                    Layout.fillWidth: true
                    detailsHost: exportDetailsHost
                    shortcutsEnabled: !editor.editorShortcutsBlocked && editor.shortcutsAvailable
                        && !editor.timelineGestureActive
                    documentController: document
                    projectFile: projectDocument.fileUrl
                    recoveryFile: projectDocument.recoveryFileUrl
                    controller: exporter
                    textColor: editor.textColor
                    borderColor: editor.borderColor
                }
            }

            RowLayout {
                id: panelRow
                readonly property int minimumLibraryWidth: 242
                readonly property int minimumPropertiesWidth: 228
                readonly property int minimumPlayerWidth: 444
                // Reserve the preview and share the remaining width between both side panels.
                readonly property int sidePanelAllowance: Math.max(0, Math.floor(
                    (width - minimumPlayerWidth - minimumLibraryWidth - minimumPropertiesWidth
                        - librarySplitter.thickness - propertiesSplitter.thickness) / 2))

                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0

                Panel {
                    id: libraryPanel
                    Layout.minimumWidth: editor.libraryWidth
                    Layout.preferredWidth: editor.libraryWidth
                    Layout.maximumWidth: editor.libraryWidth
                    Layout.fillHeight: true
                    heading: qsTr("Biblioteka")
                    content: Library {
                        id: sourceLibrary
                        videoLayerEditsEnabled: editor.timelineEditsEnabled
                        controller: editor.editorController
                        relinkEnabled: !exporter.busy && !projectDocument.busy && !editor.closingAfterExport
                        textColor: editor.textColor
                        mutedColor: editor.mutedColor
                        accentColor: editor.accentColor
                        borderColor: editor.borderColor
                        onSourceMoveUpdated: position => timelinePanel.contentItem.updateMoveAt(position, true, 0,
                            (sourceLibrary.dragModifiers & Qt.ShiftModifier) !== 0,
                            (sourceLibrary.dragModifiers & Qt.AltModifier) !== 0)
                        onSourceMoveReleased: position => timelinePanel.contentItem.finishMoveAt(position, true, 0,
                            (sourceLibrary.dragModifiers & Qt.ShiftModifier) !== 0,
                            (sourceLibrary.dragModifiers & Qt.AltModifier) !== 0)
                    }
                }

                PanelSplitter {
                    id: librarySplitter
                    objectName: "librarySplitter"
                    Layout.preferredWidth: thickness
                    Layout.fillHeight: true
                    label: qsTr("Zmień szerokość biblioteki")
                    accentColor: editor.accentColor
                    idleColor: editor.mutedColor
                    minimumSize: panelRow.minimumLibraryWidth
                    maximumSize: minimumSize + panelRow.sidePanelAllowance
                    currentSize: limit(dragSize >= 0 ? dragSize : editor.preferredLibraryWidth)
                    onSizeRequested: size => {
                        editor.preferredLibraryWidth = size
                        editor.scheduleLayoutSave()
                    }
                }

                Panel {
                    id: playerPanel
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    heading: qsTr("Podgląd")

                    Row {
                        parent: playerPanel.headingArea
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.right: parent.right
                        spacing: 8
                        layoutDirection: Qt.RightToLeft

                        ProjectButton {
                            id: projectSettingsButton
                            objectName: "projectSettingsButton"
                            height: 28
                            text: qsTr("Format projektu")
                            Accessible.description: qsTr("Ustaw wymiary, proporcje i klatkaż projektu.")
                            enabled: !projectDocument.busy && !exporter.busy && !editor.documentActionPending
                                && !editor.closingAfterExport && !document.trimActive && !document.moveActive
                                && !editor.captionInteractionPending
                            onClicked: projectSettings.open()
                        }

                        ProjectButton {
                            id: cacheSettingsButton
                            objectName: "cacheSettingsButton"
                            height: 28
                            text: qsTr("Ustawienia")
                            Accessible.name: qsTr("Ustawienia pamięci podręcznej")
                            Accessible.description: qsTr("Otwórz ustawienia pamięci podręcznej podglądu.")
                            visible: document.timelineMedia.diskCacheEnabled
                            enabled: projectSettingsButton.enabled
                            onClicked: cacheSettings.open()
                        }

                        ProjectButton {
                            id: fullscreenPreviewButton
                            objectName: "fullscreenPreviewButton"
                            height: 28
                            text: qsTr("Pełny ekran")
                            focusPolicy: Qt.TabFocus
                            enabled: editor.canEnterPreviewFullscreen
                            Accessible.description: qsTr("Pokaż bieżący podgląd na pełnym ekranie. F11.")
                            onClicked: editor.enterPreviewFullscreen()
                        }
                    }

                    content: Item {
                        readonly property bool gpuDialogOpen: playerView.gpuDialogOpen
                        readonly property bool shortcutOverlayOpen: playerView.shortcutOverlayOpen
                        readonly property bool previewModeBlocked: playerView.previewModeBlocked

                        Player {
                            id: playerView
                            anchors.fill: parent
                            visible: !document.trimActive || document.playing || !!document.trimState.audio
                            controller: editor.editorController
                            fullscreenHost: editor.previewFullscreen ? fullscreenImage : null
                            textColor: editor.textColor
                            mutedColor: editor.mutedColor
                            borderColor: editor.borderColor
                            accentColor: editor.accentColor
                        }
                        Loader {
                            anchors.fill: parent
                            active: document.trimActive && !document.trimState.audio
                            visible: active && !document.playing
                            sourceComponent: TrimPanel {
                                controller: editor.editorController
                                textColor: editor.textColor
                                mutedColor: editor.mutedColor
                                borderColor: editor.borderColor
                                accentColor: editor.accentColor
                                onEditingNumbersChanged: editor.trimNumbersPending = editingNumbers
                                Component.onDestruction: editor.trimNumbersPending = false
                            }
                        }
                    }
                }

                PanelSplitter {
                    id: propertiesSplitter
                    objectName: "propertiesSplitter"
                    Layout.preferredWidth: thickness
                    Layout.fillHeight: true
                    label: qsTr("Zmień szerokość właściwości")
                    accentColor: editor.accentColor
                    idleColor: editor.mutedColor
                    direction: -1
                    minimumSize: panelRow.minimumPropertiesWidth
                    maximumSize: minimumSize + panelRow.sidePanelAllowance
                    currentSize: limit(dragSize >= 0 ? dragSize : editor.preferredPropertiesWidth)
                    onSizeRequested: size => {
                        editor.preferredPropertiesWidth = size
                        editor.scheduleLayoutSave()
                    }
                }

                Panel {
                    id: propertiesPanel
                    Layout.minimumWidth: editor.propertiesWidth
                    Layout.preferredWidth: editor.propertiesWidth
                    Layout.maximumWidth: editor.propertiesWidth
                    Layout.fillHeight: true
                    heading: editor.audioInspectorVisible ? qsTr("Dźwięk")
                        : document.selectedCueId.length ? qsTr("Styl napisu") : qsTr("Właściwości")
                    content: Item {
                        id: properties
                        objectName: "clipProperties"
                        readonly property bool previewModeBlocked: !!videoEffectsLoader.item?.fileDialogOpen
                        readonly property var videoTransform: document.selectedVideoTransform
                        readonly property bool layerSelected: !!document.selectedVideoLayerClipId
                        readonly property var clip: layerSelected ? videoTransform : document.selectedClip
                        readonly property var reverseClip: layerSelected ? videoTransform : document.selectedVideoClip
                        readonly property var draft: document.trimState
                        readonly property bool hasClip: !document.hasClipGroup
                            && (!!document.selectedClipId || layerSelected)
                        readonly property bool hasCue: document.selectedCueId.length > 0
                        readonly property bool sourceMode: document.previewMode === EditorController.Source && !layerSelected
                        readonly property bool editingTrim: hasClip && document.trimActive
                            && (draft.clipId === clip.clipId || (!!draft.linkId && draft.linkId === clip.linkId))
                        readonly property var startUs: editingTrim ? draft.startUs : clip.startUs
                        readonly property var endUs: editingTrim ? draft.endUs : clip.endUs

                        onEditingTrimChanged: if (editingTrim) Qt.callLater(clipScroll.revealTrim)

                        function focusAudioInspector() {
                            audioInspector.focusFirstControl()
                        }

                        function focusNoiseReduction() {
                            audioInspector.focusNoiseControl()
                        }

                        function toggleNoiseReduction() {
                            audioInspector.toggleNoise()
                        }

                        function focusMusicDucking() {
                            audioInspector.focusDuckingControl()
                        }

                        function seconds(timeUs) {
                            const precision = timeUs % 1000 !== 0 ? 6 : (timeUs % 1000000 !== 0 ? 3 : 0)
                            return qsTr("%1 s").arg((timeUs / 1000000).toLocaleString(
                                Qt.locale("pl_PL"), "f", precision))
                        }

                        Loader {
                            anchors.fill: parent
                            anchors.bottomMargin: stabilizationActivity.height
                            active: properties.sourceMode && !properties.hasCue
                            visible: !editor.audioInspectorVisible
                            sourceComponent: SourceRange {
                                controller: editor.editorController
                                textColor: editor.textColor
                                mutedColor: editor.mutedColor
                                borderColor: editor.borderColor
                                accentColor: editor.accentColor
                            }
                        }

                        EmptyState {
                            anchors.fill: parent
                            anchors.bottomMargin: stabilizationActivity.height
                            visible: !editor.audioInspectorVisible && !properties.sourceMode
                                && !properties.hasClip && !properties.hasCue
                            text: document.hasClipGroup ? qsTr("Zaznaczono grupę klipów.")
                                : qsTr("Zaznacz klip lub napis na osi czasu.")
                        }

                        Controls.ScrollView {
                            id: clipScroll
                            anchors.top: parent.top
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: trimReplay.visible ? trimReplay.top : stabilizationActivity.top
                            anchors.bottomMargin: trimReplay.visible ? spacing : 0
                            visible: !editor.audioInspectorVisible && !properties.sourceMode && properties.hasClip
                            clip: true
                            spacing: 4
                            // Keep the content width stable when the scrollbar appears or disappears.
                            rightPadding: 6 + (Controls.ScrollBar.vertical?.width ?? 0)
                            contentWidth: availableWidth
                            contentHeight: clipFields.implicitHeight
                            Controls.ScrollBar.horizontal.policy: Controls.ScrollBar.AlwaysOff

                            function revealTrim() {
                                if (!visible || (!trimReplay.visible && !properties.editingTrim))
                                    return
                                // The replay footer can become visible before the ScrollView has resized.
                                const bottom = trimReplay.visible ? trimReplay.y - spacing : stabilizationActivity.y
                                contentItem.cancelFlick()
                                clipFields.reveal(trimSection, bottom - y - topPadding - bottomPadding)
                            }

                            ColumnLayout {
                                id: clipFields
                                width: clipScroll.availableWidth
                                spacing: 4

                                function reveal(control, viewportHeight = clipScroll.availableHeight) {
                                    if (viewportHeight <= 0)
                                        return
                                    const flickable = clipScroll.contentItem
                                    const top = control.mapToItem(clipFields, 0, 0).y
                                    const bottomAlignedY = top + control.height - viewportHeight
                                    if (control.height >= viewportHeight || flickable.contentY < bottomAlignedY)
                                        flickable.contentY = bottomAlignedY
                                    else if (flickable.contentY > top)
                                        flickable.contentY = top
                                }

                                UiText {
                                    id: clipName
                                    Layout.fillWidth: true
                                    font.pixelSize: 16
                                    font.weight: Font.DemiBold
                                    wrapMode: Text.Wrap
                                    maximumLineCount: 2
                                    elide: Text.ElideRight
                                    text: properties.clip.name || ""

                                    HoverHandler { id: clipNameHover }
                                    Controls.ToolTip {
                                        visible: clipName.truncated && clipNameHover.hovered
                                        delay: 500
                                        text: clipName.text
                                    }
                                }

                                HistoryButton {
                                    id: backgroundButton
                                    objectName: "backgroundButton"
                                    Layout.fillWidth: true
                                    readonly property var shot: document.selectedVideoClip
                                    visible: !!shot.clipId
                                    enabled: editor.timelineEditsEnabled && !document.trimActive && !document.moveActive
                                    text: shot.backgroundMode === 1 ? qsTr("Tło: osoba…")
                                        : shot.backgroundMode === 2 ? qsTr("Tło: kolor…") : qsTr("Usuń tło…")
                                    Accessible.description: qsTr("Ustawienia usuwania tła. Skrót Ctrl+Shift+B.")
                                    onClicked: backgroundDialog.openFor(shot)
                                    onActiveFocusChanged: if (activeFocus) clipFields.reveal(backgroundButton)
                                }

                                ColumnLayout {
                                    id: stabilizationControls
                                    Layout.fillWidth: true
                                    spacing: 4
                                    readonly property var shot: document.selectedVideoClip
                                    readonly property string clipId: shot.clipId || ""
                                    readonly property real storedStrength: shot.stabilizationStrength ?? 0.75
                                    readonly property bool canAnalyze: !!clipId && !shot.isStill && !shot.isFreezeFrame
                                        && (properties.layerSelected || properties.clip.track === ClipModel.Video)
                                    readonly property bool canEdit: editor.timelineEditsEnabled
                                        && !document.trimActive && !document.moveActive && !document.relinking
                                    visible: canAnalyze || !!shot.hasStabilization
                                    onClipIdChanged: if (strengthSlider) strengthSlider.value = storedStrength
                                    onStoredStrengthChanged: if (strengthSlider) strengthSlider.value = storedStrength

                                    RowLayout {
                                        Layout.fillWidth: true
                                        visible: stabilizationControls.canAnalyze
                                        spacing: 6

                                        UiText {
                                            text: qsTr("Siła")
                                            color: editor.mutedColor
                                        }
                                        Controls.Slider {
                                            id: strengthSlider
                                            objectName: "stabilizationStrength"
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            from: 0
                                            to: 1
                                            value: 0.75
                                            stepSize: 0.01
                                            enabled: stabilizationControls.canEdit && !document.stabilizing
                                            Accessible.name: qsTr("Siła stabilizacji")
                                            Component.onCompleted: value = stabilizationControls.storedStrength
                                            onActiveFocusChanged: if (activeFocus) clipFields.reveal(strengthSlider)
                                            Keys.onShortcutOverride: event => {
                                                if (event.key === Qt.Key_Left || event.key === Qt.Key_Right)
                                                    event.accepted = true
                                            }
                                        }
                                        UiText {
                                            text: qsTr("%1%").arg(Math.round(100 * strengthSlider.value))
                                        }
                                    }

                                    ProjectButton {
                                        id: stabilizationButton
                                        objectName: "stabilizationButton"
                                        Layout.fillWidth: true
                                        visible: stabilizationControls.canAnalyze && !document.stabilizing
                                        enabled: stabilizationControls.canEdit
                                        text: stabilizationControls.shot.hasStabilization
                                            ? qsTr("Ponów stabilizację") : qsTr("Stabilizuj obraz")
                                        onClicked: {
                                            if (document.stabilizeClip(stabilizationControls.clipId, strengthSlider.value)
                                                && document.stabilizing)
                                                stabilizationCancel.forceActiveFocus()
                                        }
                                        onActiveFocusChanged: if (activeFocus) clipFields.reveal(stabilizationButton)
                                    }

                                    ProjectButton {
                                        id: stabilizationClear
                                        objectName: "stabilizationClear"
                                        Layout.fillWidth: true
                                        visible: !!stabilizationControls.shot.hasStabilization && !document.stabilizing
                                        enabled: stabilizationControls.canEdit
                                        text: qsTr("Usuń stabilizację")
                                        onClicked: document.clearClipStabilization(stabilizationControls.clipId)
                                        onActiveFocusChanged: if (activeFocus) clipFields.reveal(stabilizationClear)
                                    }
                                    UiText {
                                        Layout.fillWidth: true
                                        visible: text.length > 0
                                        wrapMode: Text.WordWrap
                                        color: "#f7ca78"
                                        text: stabilizationControls.shot.stabilizationWarning || ""
                                        Accessible.role: Accessible.AlertMessage
                                    }
                                    UiText {
                                        Layout.fillWidth: true
                                        visible: !document.stabilizing && text.length > 0
                                        wrapMode: Text.WordWrap
                                        color: "#ffb5ad"
                                        text: document.stabilizationError
                                        Accessible.role: Accessible.AlertMessage
                                    }
                                }

                                HistoryButton {
                                    id: freezeFrameButton
                                    objectName: "freezeFrameButton"
                                    Layout.fillWidth: true
                                    readonly property var shot: document.selectedVideoClip
                                    visible: !properties.layerSelected && properties.clip.track === ClipModel.Video
                                        && !!shot.clipId && !shot.isStill
                                    enabled: editor.timelineEditsEnabled && !document.trimActive && !document.moveActive
                                        && (shot.isFreezeFrame || !document.playing)
                                    text: shot.isFreezeFrame ? qsTr("Długość zamrożenia…") : qsTr("Zamroź klatkę…")
                                    onClicked: freezeFrameDialog.openFor(shot)
                                    onActiveFocusChanged: if (activeFocus) clipFields.reveal(freezeFrameButton)
                                }

                                ProjectButton {
                                    id: clipReverseButton
                                    objectName: "clipReverseButton"
                                    Layout.fillWidth: true
                                    visible: !!properties.reverseClip.clipId && !properties.reverseClip.isStill
                                        && !properties.reverseClip.isFreezeFrame
                                    enabled: editor.timelineEditsEnabled && !document.trimActive && !document.moveActive
                                    checked: !!properties.reverseClip.reversed
                                    text: checked ? qsTr("Wstecz: włączone") : qsTr("Wstecz: wyłączone")
                                    Accessible.role: Accessible.CheckBox
                                    Accessible.checkable: true
                                    Accessible.checked: checked
                                    Accessible.description: clipReverseDescription.text
                                    background: Rectangle {
                                        radius: 5
                                        color: clipReverseButton.checked || clipReverseButton.down ? "#2a4946" : "#242b33"
                                        border.width: clipReverseButton.visualFocus ? 2 : 1
                                        border.color: clipReverseButton.visualFocus ? editor.textColor : editor.borderColor
                                    }
                                    onClicked: document.setClipReversed(properties.reverseClip.clipId, !checked)
                                    onActiveFocusChanged: if (activeFocus) clipFields.reveal(clipReverseButton)
                                }

                                UiText {
                                    id: clipReverseDescription
                                    Layout.fillWidth: true
                                    visible: clipReverseButton.visible
                                    font.pixelSize: 12
                                    color: editor.mutedColor
                                    wrapMode: Text.WordWrap
                                    text: properties.reverseClip.linked ? qsTr("Odwraca obraz i połączony dźwięk filmu.")
                                        : properties.layerSelected ? qsTr("Odwraca obraz. Warstwa zawiera tylko wideo.")
                                        : qsTr("Odwraca obraz. Samodzielny dźwięk zachowuje kierunek.")
                                }

                                UiText {
                                    objectName: "clipReverseError"
                                    Layout.fillWidth: true
                                    visible: clipReverseButton.visible && text.length > 0
                                    font.pixelSize: 12
                                    color: "#ffb5ad"
                                    wrapMode: Text.WordWrap
                                    text: document.reverseEditError
                                    Accessible.role: Accessible.AlertMessage
                                }

                                HistoryButton {
                                    id: videoTransformButton
                                    objectName: "videoTransformButton"
                                    Layout.fillWidth: true
                                    visible: !!properties.videoTransform.clipId
                                    enabled: editor.timelineEditsEnabled && !document.trimActive && !document.moveActive
                                    text: qsTr("Pozycja, skala i obrót…")
                                    onClicked: videoTransformDialog.openFor(properties.videoTransform)
                                    onActiveFocusChanged: if (activeFocus) clipFields.reveal(videoTransformButton)
                                }

                                HistoryButton {
                                    id: transformKeyframesButton
                                    objectName: "transformKeyframesButton"
                                    Layout.fillWidth: true
                                    visible: !!properties.videoTransform.clipId && !properties.videoTransform.isFreezeFrame
                                    enabled: editor.timelineEditsEnabled && !document.trimActive && !document.moveActive
                                    text: properties.videoTransform.animated ? qsTr("Edytuj klatki kluczowe…")
                                                                              : qsTr("Klatki kluczowe…")
                                    onClicked: keyframesDialog.openFor(properties.videoTransform)
                                    onActiveFocusChanged: if (activeFocus) clipFields.reveal(transformKeyframesButton)
                                }

                                HistoryButton {
                                    id: videoTransitionButton
                                    objectName: "videoTransitionButton"
                                    Layout.fillWidth: true
                                    readonly property var clip: document.selectedVideoClip
                                    visible: !properties.layerSelected && !!clip.clipId
                                    enabled: editor.timelineEditsEnabled && !document.trimActive && !document.moveActive
                                        && (clip.transition?.maxDurationUs ?? 0) >= 100000
                                    text: clip.transition?.kind ? qsTr("Edytuj przejście…") : qsTr("Przejście…")
                                    onClicked: videoTransitionDialog.openFor(clip)
                                    onActiveFocusChanged: if (activeFocus) clipFields.reveal(videoTransitionButton)
                                }

                                VideoInspector {
                                    id: videoInspector
                                    Layout.fillWidth: true
                                    enabled: !editor.documentActionPending && !document.trimActive
                                        && !document.moveActive && !document.relinking
                                    controller: editor.editorController
                                    textColor: editor.textColor
                                    mutedColor: editor.mutedColor
                                    borderColor: editor.borderColor
                                    accentColor: editor.accentColor
                                    onRevealControl: control => clipFields.reveal(control)
                                }

                                UiText {
                                    objectName: "appendWarning"
                                    Layout.fillWidth: true
                                    font.pixelSize: 12
                                    color: "#f7ca78"
                                    wrapMode: Text.WordWrap
                                    visible: text.length > 0
                                    text: document.appendWarning
                                }

                                Loader {
                                    id: videoEffectsLoader
                                    Layout.fillWidth: true
                                    active: !!document.selectedVideoClip.clipId
                                        && (properties.layerSelected || properties.clip.track === ClipModel.Video)
                                    visible: active
                                    enabled: videoInspector.enabled
                                    sourceComponent: videoInspector.colorEffectsControls
                                }

                                ColumnLayout {
                                    id: trimSection
                                    Layout.fillWidth: true
                                    spacing: 4
                                    onHeightChanged: if (properties.editingTrim) clipScroll.revealTrim()

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8
                                        PropertyValue {
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 1
                                            label: qsTr("Ścieżka")
                                            value: properties.layerSelected ? "V" + properties.videoTransform.layer
                                                : properties.clip.track === ClipModel.Video ? qsTr("Obraz")
                                                : properties.clip.track === ClipModel.Music ? qsTr("Muzyka")
                                                : properties.clip.track === ClipModel.Voice ? qsTr("Lektor")
                                                : qsTr("Dźwięk filmu")
                                        }
                                        PropertyValue {
                                            objectName: "trimPropertyDuration"
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 1
                                            label: qsTr("Czas trwania")
                                            value: properties.hasClip ? properties.seconds(properties.endUs - properties.startUs) : ""
                                        }
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8
                                        PropertyValue {
                                            objectName: "trimPropertyStart"
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 1
                                            label: qsTr("Początek na osi")
                                            value: properties.hasClip ? properties.seconds(properties.startUs) : ""
                                        }
                                        PropertyValue {
                                            objectName: "trimPropertyEnd"
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 1
                                            label: qsTr("Koniec na osi")
                                            value: properties.hasClip ? properties.seconds(properties.endUs) : ""
                                        }
                                    }

                                    UiText {
                                        Layout.fillWidth: true
                                        font.pixelSize: 12
                                        color: editor.mutedColor
                                        wrapMode: Text.WordWrap
                                        visible: !!properties.clip.linkId
                                        text: properties.clip.track === ClipModel.Video
                                              ? qsTr("Powiązany z dźwiękiem filmu") : qsTr("Powiązany z obrazem")
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 6
                                        visible: document.canTrimSelectedClip
                                        HistoryButton {
                                            id: trimStart
                                            objectName: "trimStartButton"
                                            Layout.fillWidth: true
                                            text: qsTr("Początek")
                                            Accessible.description: qsTr("Przytnij początek zaznaczonego klipu.")
                                            enabled: !document.trimActive
                                            onClicked: document.beginTrim(properties.clip.clipId, EditorController.TrimStart)
                                            onActiveFocusChanged: if (activeFocus) clipFields.reveal(trimStart)
                                        }
                                        HistoryButton {
                                            id: trimEnd
                                            objectName: "trimEndButton"
                                            Layout.fillWidth: true
                                            text: qsTr("Koniec")
                                            Accessible.description: qsTr("Przytnij koniec zaznaczonego klipu.")
                                            enabled: !document.trimActive
                                            onClicked: document.beginTrim(properties.clip.clipId, EditorController.TrimEnd)
                                            onActiveFocusChanged: if (activeFocus) clipFields.reveal(trimEnd)
                                        }
                                    }

                                    HistoryButton {
                                        id: commitAudioTrim
                                        objectName: "commitAudioTrimButton"
                                        Layout.fillWidth: true
                                        visible: !!properties.draft.audio
                                        enabled: !!properties.draft.canCommit
                                        text: qsTr("Zatwierdź cięcie")
                                        Accessible.description: qsTr("Strzałki zmieniają brzeg o 10 ms. Escape anuluje.")
                                        onClicked: document.commitTrim()
                                        onActiveFocusChanged: if (activeFocus) clipFields.reveal(commitAudioTrim)
                                    }

                                    UiText {
                                        objectName: "audioTrimStatus"
                                        Layout.fillWidth: true
                                        visible: !!properties.draft.audio
                                        wrapMode: Text.WordWrap
                                        color: properties.draft.error ? "#ffb5ad" : editor.mutedColor
                                        text: properties.draft.audio
                                            ? (properties.draft.error || qsTr("← / → zmieniają brzeg o 10 ms. Esc anuluje."))
                                            : ""
                                    }
                                }
                            }
                        }

                        HistoryButton {
                            id: trimReplay
                            objectName: "trimReplayButton"
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.rightMargin: clipScroll.rightPadding
                            anchors.bottom: stabilizationActivity.top
                            visible: clipScroll.visible && !document.trimActive && !!document.trimState.canPlay
                            text: qsTr("Odtwórz wokół cięcia")
                            onClicked: document.playAroundTrim()
                            onVisibleChanged: {
                                if (visible) {
                                    clipScroll.revealTrim()
                                    Qt.callLater(clipScroll.revealTrim)
                                }
                            }
                        }

                        AudioInspector {
                            id: audioInspector
                            anchors.fill: parent
                            anchors.bottomMargin: stabilizationActivity.height
                            visible: editor.audioInspectorVisible
                            enabled: editor.timelineEditsEnabled
                            controller: editor.editorController
                            textColor: editor.textColor
                            mutedColor: editor.mutedColor
                            borderColor: editor.borderColor
                            accentColor: editor.accentColor
                        }

                        CaptionInspector {
                            anchors.fill: parent
                            anchors.bottomMargin: stabilizationActivity.height
                            visible: !editor.audioInspectorVisible && properties.hasCue
                            enabled: !editor.documentActionPending && !document.trimActive
                                && !document.moveActive && !document.relinking && !editor.captionInteractionPending
                            controller: editor.editorController
                            textColor: editor.textColor
                            mutedColor: editor.mutedColor
                            borderColor: editor.borderColor
                            accentColor: editor.accentColor
                        }

                        ColumnLayout {
                            id: stabilizationActivity
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            height: visible ? implicitHeight + 4 : 0
                            visible: document.stabilizing
                            spacing: 4

                            UiText {
                                Layout.fillWidth: true
                                wrapMode: Text.WordWrap
                                text: document.stabilizationError
                                    || qsTr("Analiza ruchu (%1%)").arg(document.stabilizationProgress)
                            }
                            Controls.ProgressBar {
                                Layout.fillWidth: true
                                from: 0
                                to: 100
                                value: document.stabilizationProgress
                                indeterminate: document.stabilizationProgress === 0
                                Accessible.name: qsTr("Postęp analizy ruchu")
                            }
                            ProjectButton {
                                id: stabilizationCancel
                                objectName: "stabilizationCancel"
                                Layout.fillWidth: true
                                text: qsTr("Anuluj analizę")
                                onClicked: document.cancelStabilization()
                            }
                        }
                    }
                }
            }

            PanelSplitter {
                id: timelineSplitter
                objectName: "timelineSplitter"
                Layout.fillWidth: true
                Layout.preferredHeight: thickness
                label: qsTr("Zmień wysokość osi czasu")
                accentColor: editor.accentColor
                idleColor: editor.mutedColor
                vertical: true
                direction: -1
                minimumSize: 267
                maximumSize: Math.max(minimumSize, Math.floor(workspaceBody.height
                    - workspaceNotices.height - workspaceNotices.bottomGap - thickness - 244))
                currentSize: limit(dragSize >= 0 ? dragSize : editor.preferredTimelineHeight)
                onSizeRequested: size => {
                    editor.preferredTimelineHeight = size
                    editor.scheduleLayoutSave()
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: false
                Layout.minimumHeight: editor.timelineHeight
                Layout.preferredHeight: editor.timelineHeight
                Layout.maximumHeight: editor.timelineHeight
                spacing: 12

                Panel {
                    id: timelinePanel
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    headingGap: 1
                    headingHeight: 30
                    heading: qsTr("Oś czasu")

                    content: Timeline {
                        controller: editor.editorController
                        fitTracksToHeight: true
                        headerHost: timelinePanel.headingArea
                        projectFile: projectDocument.fileUrl
                        recoveryFile: projectDocument.recoveryFileUrl
                        srtEnabled: !projectDocument.busy && !editor.documentActionPending && !editor.closingAfterExport
                        clipClipboardEnabled: editor.clipClipboardEnabled
                        editsEnabled: editor.timelineEditsEnabled
                        textColor: editor.textColor
                        mutedColor: editor.mutedColor
                        accentColor: editor.accentColor
                        borderColor: editor.borderColor
                    }
                }

                Item {
                    id: exportDetailsHost
                    Layout.preferredWidth: 320
                    Layout.fillHeight: true
                    visible: exportDialog.visible && exportDialog.detailsExpanded
                }
            }
        }
    }
}
