import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Templates as Templates
import Montaz

Item {
    id: view
    objectName: "exportStatus"
    required property EditorController documentController
    required property ExportController controller
    required property Item detailsHost
    property url projectFile
    property url recoveryFile
    required property color textColor
    required property color borderColor
    property bool detailsExpanded: false
    property bool shortcutsEnabled: true
    readonly property bool fileDialogVisible: fileDialog.visible
    readonly property color accentColor: "#61d8c6"
    readonly property string destinationPath: {
        const path = controller.destination.toString().replace(/^file:\/\/\/(?=[A-Za-z]:)|^file:/i, "")
        try {
            return decodeURIComponent(path)
        } catch (error) {
            return path
        }
    }
    readonly property string compactMessage: controller.state === ExportController.Succeeded
        ? (controller.srtDestination.toString().length ? controller.message
            : qsTr("Zapisano film „%1”.").arg(destinationPath.slice(destinationPath.lastIndexOf("/") + 1)))
        : controller.message
    readonly property string modeSummary: {
        if (!controller.exportMode.length)
            return ""
        if (controller.state === ExportController.Succeeded && controller.fallbackReason.length)
            return qsTr("Zapisano po ponowieniu: %1").arg(controller.exportMode)
        if (controller.state === ExportController.Succeeded)
            return qsTr("Zapisano w trybie: %1").arg(controller.exportMode)
        if (controller.state === ExportController.Cancelled)
            return qsTr("Anulowana próba: %1").arg(controller.exportMode)
        if (controller.state === ExportController.Failed)
            return qsTr("Nieudana próba: %1").arg(controller.exportMode)
        return qsTr("Tryb bieżącej próby: %1").arg(controller.exportMode)
    }
    readonly property string videoSummary: controller.videoPlan.length
        ? qsTr("Obraz: %1").arg(controller.videoPlan) : ""
    readonly property string audioSummary: controller.audioPlan.length
        ? qsTr("Dźwięk: %1").arg(controller.audioPlan) : ""

    implicitHeight: statusDivider.y + statusDivider.height
    visible: controller.state !== ExportController.Idle

    Shortcut {
        sequence: "Esc"
        enabled: view.visible && view.detailsExpanded && view.shortcutsEnabled
        onActivated: view.closeDetails(true)
    }

    component StatusText: Text {
        color: view.textColor
        font.family: "Segoe UI"
        font.pixelSize: 14
        textFormat: Text.PlainText
    }

    component StatusButton: Templates.Button {
        id: button
        implicitWidth: contentItem.implicitWidth + 20
        implicitHeight: 34
        hoverEnabled: true
        focusPolicy: Qt.StrongFocus
        Accessible.name: text
        Keys.onShortcutOverride: event => {
            if (event.key === Qt.Key_Space)
                event.accepted = true
        }

        contentItem: StatusText {
            text: button.text
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            font.weight: Font.DemiBold
            color: button.enabled ? view.textColor : "#a8b2bf"
        }

        background: Rectangle {
            radius: 5
            color: button.down ? "#2a4946" : button.hovered && button.enabled ? "#293e3e" : "#242b33"
            border.width: button.visualFocus ? 2 : 1
            border.color: button.visualFocus ? view.textColor
                                            : button.enabled ? view.accentColor : view.borderColor
        }
    }

    function chooseFile() {
        fileDialog.open()
    }

    function planMethod(plan) {
        // ExportController oddziela metodę od przyczyny kropką i spacją.
        const separator = plan.indexOf(". ")
        return separator < 0 ? plan : plan.slice(0, separator)
    }

    function closeDetails(restoreFocus) {
        if (!detailsExpanded)
            return
        exportDetails.resetPosition()
        detailsExpanded = false
        if (restoreFocus)
            detailsButton.forceActiveFocus()
    }

    Connections {
        target: view.controller
        function onChanged() {
            if (view.controller.state === ExportController.Rendering
                    && !view.controller.exportMode.length)
                view.closeDetails(exportDetails.activeFocus)
        }
    }

    FileDialog {
        id: fileDialog
        objectName: "exportFileDialog"
        title: view.controller.codecChoice === ExportController.HevcHdr
            ? (view.controller.separateSrt ? qsTr("Zapisz film HEVC HDR i osobne napisy SRT")
                                          : qsTr("Zapisz film HEVC HDR"))
            : (view.controller.separateSrt ? qsTr("Wybierz nową nazwę filmu z osobnymi napisami SRT")
                                          : qsTr("Wybierz nową nazwę filmu"))
        fileMode: FileDialog.SaveFile
        options: FileDialog.DontConfirmOverwrite
        nameFilters: [qsTr("Film MP4 (*.mp4)")]
        defaultSuffix: "mp4"
        acceptLabel: qsTr("Eksportuj")
        rejectLabel: qsTr("Anuluj")
        onAccepted: {
            view.closeDetails(exportDetails.activeFocus)
            if (view.recoveryFile.toString().length)
                view.controller.startWithRecovery(view.documentController, selectedFile,
                                                  view.projectFile, view.recoveryFile)
            else
                view.controller.start(view.documentController, selectedFile, view.projectFile)
        }
    }

    RowLayout {
        id: statusRow
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: 46
        spacing: 8

        Templates.ProgressBar {
            id: exportProgress
            objectName: "exportProgress"
            Layout.preferredWidth: 82
            implicitHeight: 12
            padding: 2
            from: 0
            to: 100
            value: view.controller.progress
            visible: view.controller.busy || view.controller.state === ExportController.Succeeded
            Accessible.name: qsTr("Postęp eksportu")

            background: Rectangle {
                radius: 5
                color: "#242b33"
                border.color: "#596776"
            }

            contentItem: Item {
                Rectangle {
                    width: parent.width * exportProgress.position
                    height: parent.height
                    x: exportProgress.mirrored ? parent.width - width : 0
                    visible: width > 0
                    radius: 3
                    color: view.accentColor
                }
            }
        }

        StatusText {
            visible: view.controller.busy || view.controller.state === ExportController.Succeeded
            text: qsTr("%1%").arg(view.controller.progress)
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            spacing: 2

            StatusText {
                objectName: "exportMessage"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                elide: Text.ElideMiddle
                text: view.compactMessage
                Accessible.name: text
                Accessible.role: Accessible.StaticText
            }

            RowLayout {
                Layout.fillWidth: true
                visible: view.controller.exportMode.length > 0
                spacing: 12

                StatusText {
                    objectName: "exportMode"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    elide: Text.ElideRight
                    color: view.accentColor
                    text: view.controller.state === ExportController.Succeeded && view.controller.fallbackReason.length
                        ? qsTr("%1 (po ponowieniu)").arg(view.controller.exportMode)
                        : view.controller.exportMode
                    Accessible.name: text
                    Accessible.role: Accessible.StaticText
                }

                StatusText {
                    objectName: "exportVideoPlan"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    elide: Text.ElideRight
                    text: qsTr("Obraz: %1").arg(view.planMethod(view.controller.videoPlan))
                    Accessible.name: text
                    Accessible.role: Accessible.StaticText
                }

                StatusText {
                    objectName: "exportAudioPlan"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    elide: Text.ElideRight
                    text: qsTr("Dźwięk: %1").arg(view.planMethod(view.controller.audioPlan))
                    Accessible.name: text
                    Accessible.role: Accessible.StaticText
                }

                StatusText {
                    objectName: "exportEncoderFallback"
                    visible: view.controller.encoderFallbackReason.length > 0
                    color: view.accentColor
                    text: view.controller.videoEncoderName.endsWith("_nvenc") ? qsTr("Auto → NVENC z RAM")
                        : view.controller.videoEncoderName === "libx265" ? qsTr("Auto → CPU HEVC")
                        : view.controller.videoEncoderName === "libaom-av1" ? qsTr("Auto → CPU AV1") : qsTr("Auto → CPU")
                    Accessible.name: qsTr("%1. %2").arg(text).arg(view.controller.encoderFallbackReason)
                    Accessible.role: Accessible.StaticText
                }
            }
        }

        StatusButton {
            id: detailsButton
            objectName: "exportDetailsButton"
            text: view.detailsExpanded ? qsTr("Zwiń") : qsTr("Szczegóły")
            Accessible.name: view.detailsExpanded ? qsTr("Zwiń szczegóły eksportu")
                                                  : qsTr("Pokaż szczegóły eksportu")
            onClicked: {
                if (view.detailsExpanded) {
                    view.closeDetails(true)
                } else {
                    view.detailsExpanded = true
                    exportDetails.focusReport()
                }
            }
        }

        StatusButton {
            id: cancelExportButton
            objectName: "cancelExportButton"
            visible: view.controller.busy
            enabled: view.controller.state !== ExportController.Cancelling
            text: qsTr("Anuluj")
            Accessible.name: qsTr("Anuluj eksport")
            onClicked: view.controller.cancel()
        }
    }

    Rectangle {
        id: statusDivider
        anchors.top: statusRow.bottom
        anchors.topMargin: 3
        width: parent.width
        height: 1
        color: view.borderColor
    }

    ExportDetails {
        id: exportDetails
        parent: view.detailsHost
        anchors.fill: parent
        visible: view.detailsExpanded
        textColor: view.textColor
        borderColor: view.borderColor
        report: [view.controller.message, view.modeSummary, view.videoSummary, view.audioSummary,
                 view.controller.videoEncoderName.length
                     ? qsTr("Koder obrazu: %1 (%2)").arg(view.controller.videoEncoderName)
                         .arg(view.controller.videoEncoderParameters) : "",
                 view.controller.videoGpuReport,
                 view.controller.encoderFallbackReason.length
                     ? qsTr("Zmiana trasy kodowania. %1").arg(view.controller.encoderFallbackReason) : "",
                 view.controller.state !== ExportController.Succeeded && view.destinationPath.length
                     ? qsTr("Ścieżka docelowa: %1").arg(view.destinationPath) : "",
                 view.controller.fallbackReason.length
                     ? qsTr("Powód ponowienia: %1").arg(view.controller.fallbackReason) : "",
                 view.controller.details.length && view.controller.details !== view.controller.message
                     ? qsTr("Szczegóły błędu: %1").arg(view.controller.details) : ""]
            .filter(line => line.length > 0).join("\n")
        onCloseRequested: view.closeDetails(true)
    }
}
