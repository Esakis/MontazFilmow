import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import Montaz

Basic.Dialog {
    id: view
    objectName: "exportQueueDialog"
    required property ExportController controller
    required property EditorController editorController
    required property url projectFile
    required property url recoveryFile
    required property bool canAdd
    required property color surfaceColor
    required property color fieldColor
    required property color textColor
    required property color mutedColor
    required property color borderColor
    required property color accentColor

    readonly property var items: controller.queueItems
    readonly property var current: items.find(item => item.state === "running")
    readonly property int pendingCount: items.filter(item => item.state === "pending").length
    readonly property bool hasFinished: items.some(item => item.state !== "pending" && item.state !== "running")
    readonly property bool hasError: items.some(item => item.state === "failed")
    readonly property var selected: items[list.currentIndex] || null
    readonly property bool selectedPending: !!selected && selected.state === "pending"
    readonly property bool canChangeChoices: !controller.busy || !!current
    readonly property var encoderOptions: [qsTr("Auto"), qsTr("NVIDIA"), qsTr("CPU"), qsTr("D3D11/NVENC")]
    readonly property var captionOptions: [qsTr("Wtop"), qsTr("Osobny SRT"), qsTr("Pomiń")]
    readonly property bool fileDialogVisible: outputDialog.visible
    readonly property string status: {
        if (current)
            return !controller.queueRunning && pendingCount > 0
                ? qsTr("Kolejka zatrzyma się po bieżącym eksporcie.") : qsTr("Trwa eksport z kolejki.")
        if (controller.queueRunning && controller.busy)
            return qsTr("Kolejka czeka na zakończenie trwającego eksportu.")
        if (pendingCount > 0)
            return controller.queueRunning ? qsTr("Rozpoczynanie kolejki…")
                : qsTr("Zadania czekają na uruchomienie.")
        return hasFinished ? qsTr("Wszystkie zadania zostały zakończone.") : qsTr("Kolejka jest pusta.")
    }

    anchors.centerIn: parent
    width: Math.min(780, parent ? parent.width - 40 : 780)
    height: Math.min(590, parent ? parent.height - 40 : 590)
    padding: 18
    modal: true
    focus: true
    closePolicy: Controls.Popup.CloseOnEscape
    title: qsTr("Kolejka eksportów MP4")
    font.family: "Segoe UI"
    font.pixelSize: 14
    palette.base: fieldColor
    palette.button: "#242b33"
    palette.buttonText: textColor
    palette.text: textColor
    palette.windowText: textColor
    palette.highlight: "#2a4946"
    palette.highlightedText: textColor
    header: null

    onOpened: focusListOrAction()

    function focusListOrAction() {
        if (list.count > 0)
            list.forceActiveFocus()
        else if (addButton.enabled)
            addButton.forceActiveFocus()
        else
            closeButton.forceActiveFocus()
    }

    function stateLabel(state) {
        switch (state) {
        case "pending": return qsTr("Oczekuje")
        case "running": return qsTr("W toku")
        case "succeeded": return qsTr("Zapisano")
        case "failed": return qsTr("Błąd")
        case "cancelled": return qsTr("Anulowano")
        }
        return ""
    }

    function nextPending(from, step) {
        for (let row = from + step; row >= 0 && row < items.length; row += step) {
            if (items[row].state === "pending")
                return row
        }
        return -1
    }

    function moveSelected(step) {
        const to = nextPending(list.currentIndex, step)
        if (to >= 0 && controller.moveQueued(list.currentIndex, to)) {
            list.currentIndex = to
            list.positionViewAtIndex(to, ListView.Contain)
            list.forceActiveFocus()
        }
    }

    background: Rectangle {
        color: view.surfaceColor
        border.color: view.borderColor
        radius: 8
    }

    component QueueLabel: Basic.Label {
        color: view.textColor
        textFormat: Text.PlainText
    }

    component QueueButton: Basic.Button {
        id: button
        focusPolicy: Qt.StrongFocus
        implicitHeight: 34
        leftPadding: 10
        rightPadding: 10
        Accessible.name: text
        Keys.onReturnPressed: event => {
            if (!event.isAutoRepeat)
                clicked()
        }
        Keys.onEnterPressed: event => {
            if (!event.isAutoRepeat)
                clicked()
        }
        background: Rectangle {
            color: button.down ? "#2a4946" : button.hovered && button.enabled ? "#293e3e" : "#242b33"
            border.color: button.visualFocus ? view.accentColor : view.borderColor
            border.width: button.visualFocus ? 2 : 1
            radius: 5
        }
    }

    component QueueSelector: Basic.ComboBox {
        id: box
        focusPolicy: Qt.StrongFocus
        enabled: view.canChangeChoices
        implicitHeight: 34
        implicitContentWidthPolicy: Basic.ComboBox.WidestText
        background: Rectangle {
            color: "#242b33"
            border.color: box.visualFocus ? view.accentColor : view.borderColor
            border.width: box.visualFocus ? 2 : 1
            radius: 5
        }
    }

    FileDialog {
        id: outputDialog
        objectName: "queueFileDialog"
        title: view.controller.codecChoice === ExportController.HevcHdr
            ? qsTr("Wybierz nową nazwę pliku HEVC HDR") : qsTr("Wybierz nową nazwę pliku MP4")
        fileMode: FileDialog.SaveFile
        options: FileDialog.DontConfirmOverwrite
        nameFilters: [qsTr("Film MP4 (*.mp4)")]
        defaultSuffix: "mp4"
        acceptLabel: qsTr("Dodaj do kolejki")
        rejectLabel: qsTr("Anuluj")
        onAccepted: {
            if (view.canAdd && view.controller.enqueue(view.editorController, selectedFile,
                                                       view.projectFile, view.recoveryFile)) {
                list.currentIndex = list.count - 1
                list.positionViewAtIndex(list.currentIndex, ListView.Contain)
                list.forceActiveFocus()
            }
        }
    }

    contentItem: ColumnLayout {
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            QueueLabel {
                Layout.fillWidth: true
                text: view.title
                font.pixelSize: 19
                font.weight: Font.DemiBold
            }
            QueueLabel {
                text: qsTr("%1 / %2 zadań").arg(view.items.length).arg(view.controller.queueLimit)
                color: view.mutedColor
            }
        }
        QueueLabel {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: view.mutedColor
            text: qsTr("Kolejka działa po zamknięciu panelu. Po zamknięciu programu lista nie będzie zachowana.")
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            QueueLabel { text: qsTr("Kodek") }
            QueueSelector {
                objectName: "queueCodecSelector"
                Accessible.name: qsTr("Kodek obrazu w kolejce")
                model: [qsTr("H.264"), qsTr("HEVC"), qsTr("AV1"), qsTr("HEVC HDR")]
                Accessible.description: currentIndex === ExportController.HevcHdr
                    ? qsTr("HEVC Main10 zachowuje PQ albo HLG. Wybierz Auto lub CPU.")
                    : qsTr("H.264, HEVC i AV1 zapisują SDR Rec.709.")
                currentIndex: view.controller.codecChoice
                onActivated: index => { view.controller.codecChoice = index }
            }
            QueueLabel { text: qsTr("Koder") }
            QueueSelector {
                objectName: "queueEncoderSelector"
                Accessible.name: qsTr("Koder obrazu w kolejce")
                model: view.encoderOptions
                currentIndex: view.controller.encoderChoice
                onActivated: index => { view.controller.encoderChoice = index }
            }
            QueueLabel { text: qsTr("Napisy") }
            QueueSelector {
                objectName: "queueCaptionSelector"
                Accessible.name: qsTr("Tryb eksportu napisów w kolejce")
                model: view.captionOptions
                currentIndex: view.controller.captionMode
                onActivated: index => { view.controller.captionMode = index }
            }
            Item { Layout.fillWidth: true }
            QueueButton {
                id: addButton
                objectName: "queueAdd"
                text: qsTr("Dodaj MP4…")
                enabled: view.canAdd
                Accessible.description: qsTr("Wybierz nową nazwę i dodaj kopię bieżącego projektu do kolejki.")
                onClicked: outputDialog.open()
            }
        }

        QueueLabel {
            Layout.fillWidth: true
            text: view.status
            Accessible.role: Accessible.StaticText
        }

        QueueLabel {
            visible: view.controller.codecChoice === ExportController.HevcHdr
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: view.mutedColor
            text: qsTr("HEVC HDR wymaga Auto lub CPU i jednego transferu na V1. Do napisów wybierz Osobny SRT albo Pomiń.")
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 82
            color: view.fieldColor
            border.color: list.activeFocus ? view.accentColor : view.borderColor
            radius: 5

            ListView {
                id: list
                objectName: "queueList"
                anchors.fill: parent
                anchors.margins: 2
                clip: true
                model: view.items.length
                keyNavigationEnabled: true
                activeFocusOnTab: true
                Accessible.role: Accessible.List
                Accessible.name: qsTr("Zadania eksportu")
                Controls.ScrollBar.vertical: Basic.ScrollBar { id: scrollbar }

                delegate: Basic.ItemDelegate {
                    id: entry
                    required property int index
                    readonly property var job: view.items[index] || null
                    width: list.width - (scrollbar.visible ? scrollbar.width : 0)
                    topPadding: 4
                    bottomPadding: 4
                    height: Math.max(52, implicitContentHeight + topPadding + bottomPadding)
                    highlighted: ListView.isCurrentItem
                    focusPolicy: Qt.NoFocus
                    text: job ? job.name : ""
                    Accessible.role: Accessible.ListItem
                    Accessible.name: job ? qsTr("%1. %2. %3%. %4").arg(job.name)
                        .arg(view.stateLabel(job.state)).arg(job.progress).arg(job.codec) : ""
                    Accessible.description: job ? [job.message, job.path].filter(part => part.length > 0).join("\n") : ""
                    onClicked: {
                        list.currentIndex = index
                        list.forceActiveFocus()
                    }
                    background: Rectangle {
                        color: entry.highlighted ? "#2a4946" : entry.hovered ? "#242b33" : view.fieldColor
                        border.color: entry.highlighted && list.activeFocus ? view.accentColor : "transparent"
                        radius: 4
                    }
                    contentItem: RowLayout {
                        spacing: 12
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 0
                            QueueLabel {
                                Layout.fillWidth: true
                                elide: Text.ElideMiddle
                                text: entry.text
                                font.weight: Font.DemiBold
                            }
                            QueueLabel {
                                Layout.fillWidth: true
                                elide: Text.ElideMiddle
                                text: entry.job ? entry.job.path : ""
                                color: view.mutedColor
                            }
                        }
                        QueueLabel {
                            id: codecLabel
                            readonly property int columnWidth: Math.max(66,
                                Math.ceil(Math.max(codecMetrics.advanceWidth, codecMetrics.boundingRect.width)) + 2)
                            Layout.minimumWidth: columnWidth
                            Layout.preferredWidth: columnWidth
                            Layout.maximumWidth: columnWidth
                            text: entry.job ? entry.job.codec : ""

                            TextMetrics {
                                id: codecMetrics
                                font: codecLabel.font
                                text: "HEVC HDR"
                            }
                        }
                        QueueLabel {
                            Layout.preferredWidth: 95
                            text: entry.job ? view.stateLabel(entry.job.state) : ""
                            color: entry.job && entry.job.state === "failed" ? "#ffb5ad" : view.textColor
                        }
                        Basic.ProgressBar {
                            Layout.preferredWidth: 72
                            from: 0
                            to: 100
                            value: entry.job ? entry.job.progress : 0
                            Accessible.name: qsTr("Postęp eksportu")
                        }
                        QueueLabel {
                            Layout.preferredWidth: 45
                            horizontalAlignment: Text.AlignRight
                            text: entry.job ? qsTr("%1%").arg(entry.job.progress) : ""
                        }
                    }
                }
            }
        }

        Basic.ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: 76
            clip: true
            contentWidth: availableWidth
            Basic.TextArea {
                objectName: "queueMessage"
                text: [view.controller.queueError, view.selected
                    ? qsTr("%1 · %2 · %3\n%4").arg(view.selected.codec).arg(view.encoderOptions[view.selected.encoder])
                        .arg(view.captionOptions[view.selected.captionMode]).arg(view.selected.message)
                        + "\n" + view.selected.path : ""]
                    .filter(message => message.length > 0).join("\n\n")
                textFormat: TextEdit.PlainText
                color: view.controller.queueError || (view.selected && view.selected.state === "failed")
                    ? "#ffb5ad" : view.textColor
                readOnly: true
                wrapMode: TextEdit.Wrap
                selectByMouse: true
                Accessible.name: qsTr("Komunikat kolejki i szczegóły zaznaczonego zadania")
                Accessible.description: view.selected ? view.selected.path : ""
                background: Rectangle {
                    color: view.fieldColor
                    border.color: view.borderColor
                    radius: 5
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            QueueButton {
                objectName: "queueMoveUp"
                text: qsTr("Wyżej")
                enabled: view.selectedPending && view.nextPending(list.currentIndex, -1) >= 0
                Accessible.description: qsTr("Przenieś zaznaczone zadanie przed poprzednie oczekujące.")
                onClicked: view.moveSelected(-1)
            }
            QueueButton {
                objectName: "queueMoveDown"
                text: qsTr("Niżej")
                enabled: view.selectedPending && view.nextPending(list.currentIndex, 1) >= 0
                Accessible.description: qsTr("Przenieś zaznaczone zadanie za następne oczekujące.")
                onClicked: view.moveSelected(1)
            }
            QueueButton {
                objectName: "queueRemove"
                text: qsTr("Usuń oczekujące")
                enabled: view.selectedPending
                onClicked: {
                    const row = list.currentIndex
                    if (view.controller.removeQueued(row)) {
                        list.currentIndex = Math.min(row, list.count - 1)
                        view.focusListOrAction()
                    }
                }
            }
            Item { Layout.fillWidth: true }
            QueueButton {
                objectName: "queueClear"
                text: qsTr("Wyczyść zakończone")
                enabled: view.hasFinished
                onClicked: {
                    const selectedId = view.selected ? view.selected.id : -1
                    view.controller.clearFinished()
                    list.currentIndex = Math.max(0, view.items.findIndex(item => item.id === selectedId))
                    view.focusListOrAction()
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            QueueButton {
                objectName: "queueStart"
                text: qsTr("Uruchom")
                enabled: view.pendingCount > 0 && !view.controller.queueRunning
                onClicked: view.controller.startQueue()
            }
            QueueButton {
                objectName: "queuePause"
                text: qsTr("Wstrzymaj po bieżącym")
                enabled: view.controller.queueRunning
                onClicked: view.controller.pauseQueue()
            }
            QueueButton {
                objectName: "queueCancelCurrent"
                text: qsTr("Anuluj bieżący")
                enabled: !!view.current && view.controller.state !== ExportController.Cancelling
                onClicked: view.controller.cancelCurrent()
            }
            QueueButton {
                objectName: "queueCancelAll"
                text: qsTr("Anuluj całą kolejkę")
                enabled: view.pendingCount > 0 || (!!view.current && view.controller.state !== ExportController.Cancelling)
                onClicked: view.controller.cancelQueue()
            }
            Item { Layout.fillWidth: true }
            QueueButton {
                id: closeButton
                objectName: "queueClose"
                text: qsTr("Zamknij panel")
                onClicked: view.close()
            }
        }
    }
}
