import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Basic.Dialog {
    id: dialog
    objectName: "verticalDialog"

    required property EditorController controller
    required property color textColor
    required property color mutedColor
    required property color accentColor
    required property color borderColor

    property string clipId
    readonly property bool running: controller.analyzingVertical
    readonly property var frames: controller.verticalPreview
    readonly property var frame: frames.length > 0 ? frames[Math.round(scrubber.value)] : null
    readonly property bool review: frames.length > 0

    parent: Controls.Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(720, parent ? Math.max(1, parent.width - 30) : 720)
    height: Math.min(536, parent ? Math.max(1, parent.height - 24) : 536)
    padding: 14
    title: qsTr("Kadruj do pionu")
    modal: true
    focus: true
    closePolicy: Basic.Popup.CloseOnEscape
    palette.window: "#1d2128"
    palette.windowText: textColor
    palette.base: "#262c34"
    palette.text: textColor
    palette.button: "#303943"
    palette.buttonText: textColor
    palette.highlight: accentColor

    function openFor(id) {
        clipId = id
        format.currentIndex = 1
        automatic.checked = true
        controller.discardVertical()
        open()
    }

    function invalidate() {
        if (opened)
            controller.discardVertical()
    }

    function focusStep() {
        if (!opened)
            return
        if (running)
            cancelButton.forceActiveFocus()
        else if (review)
            scrubber.forceActiveFocus()
        else
            analyzeButton.forceActiveFocus()
    }

    onOpened: format.forceActiveFocus()
    onRunningChanged: focusStep()
    onFramesChanged: {
        if (scrubber)
            scrubber.value = 0
    }
    onAboutToHide: controller.discardVertical()

    background: Rectangle {
        radius: 6
        color: "#1d2128"
        border.color: dialog.borderColor
    }

    contentItem: ColumnLayout {
        spacing: 8

        Basic.Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("Zatwierdzenie zmieni format całego projektu na 9:16. Ruch kadru dotyczy tylko zaznaczonego ujęcia V1. Pozostałe ujęcia zachowają swoje ustawienia.")
        }

        RowLayout {
            spacing: 10
            Basic.Label {
                text: qsTr("Rozmiar płótna")
            }
            Basic.ComboBox {
                id: format
                objectName: "verticalWidth"
                Accessible.name: qsTr("Rozmiar pionowego płótna")
                textRole: "label"
                valueRole: "width"
                model: [
                    {label: qsTr("720 × 1280"), width: 720},
                    {label: qsTr("1080 × 1920"), width: 1080},
                    {label: qsTr("2160 × 3840"), width: 2160}
                ]
                currentIndex: 1
                onCurrentIndexChanged: dialog.invalidate()
            }
            Basic.CheckBox {
                id: automatic
                objectName: "verticalAutomatic"
                checked: true
                text: qsTr("Automatyczny ruch kadru")
                Accessible.description: qsTr("Po wyłączeniu kadr pozostaje na środku obrazu.")
                onCheckedChanged: dialog.invalidate()
            }
            Item { Layout.fillWidth: true }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 100
            color: "#101216"
            border.color: dialog.borderColor
            clip: true

            Image {
                objectName: "verticalImage"
                anchors.fill: parent
                anchors.margins: 5
                fillMode: Image.PreserveAspectFit
                smooth: true
                cache: false
                source: dialog.frame ? dialog.frame.image : ""
            }
            Basic.Label {
                anchors.centerIn: parent
                width: parent.width - 20
                visible: !dialog.review
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                color: dialog.mutedColor
                text: dialog.running ? qsTr("Analizowanie ujęcia…")
                    : automatic.checked ? qsTr("Uruchom analizę, aby zobaczyć proponowany ruch kadru.")
                                        : qsTr("Stały środek. Uruchom analizę, aby zobaczyć proponowany kadr.")
            }
        }

        RowLayout {
            Layout.fillWidth: true
            visible: dialog.review

            Basic.Slider {
                id: scrubber
                objectName: "verticalPreview"
                Layout.fillWidth: true
                focusPolicy: Qt.StrongFocus
                Accessible.name: qsTr("Próbki pionowego kadru")
                from: 0
                to: Math.max(0, dialog.frames.length - 1)
                stepSize: 1
                snapMode: Basic.Slider.SnapAlways
            }
            Basic.Label {
                color: dialog.mutedColor
                text: dialog.frame ? qsTr("%1 s na osi").arg(
                    (dialog.frame.timeUs / 1000000).toLocaleString(Qt.locale("pl_PL"), "f", 3)) : ""
            }
        }

        Basic.ProgressBar {
            Layout.fillWidth: true
            visible: dialog.running
            from: 0
            to: 100
            value: dialog.controller.verticalProgress
            Accessible.name: qsTr("Postęp analizy kadru")
        }

        Basic.Label {
            Layout.fillWidth: true
            visible: text.length > 0
            wrapMode: Text.Wrap
            color: "#ffb5a7"
            text: dialog.controller.verticalError
        }

        RowLayout {
            Layout.fillWidth: true

            Basic.Button {
                id: analyzeButton
                objectName: "verticalAnalyze"
                text: qsTr("Analizuj")
                enabled: !dialog.running
                onClicked: dialog.controller.analyzeVertical(dialog.clipId, format.currentValue, automatic.checked)
            }
            Basic.Button {
                id: cancelButton
                objectName: "verticalCancel"
                text: qsTr("Anuluj analizę")
                visible: dialog.running
                onClicked: dialog.controller.cancelVertical()
            }
            Item { Layout.fillWidth: true }
            Basic.Button {
                objectName: "verticalDiscard"
                text: qsTr("Odrzuć")
                onClicked: dialog.close()
            }
            Basic.Button {
                objectName: "verticalApply"
                text: qsTr("Zastosuj kadr")
                enabled: dialog.review && !dialog.running
                highlighted: true
                onClicked: {
                    if (dialog.controller.applyVertical())
                        dialog.close()
                }
            }
        }
    }
}
