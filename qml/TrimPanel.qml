import QtQuick
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Item {
    id: view
    objectName: "trimPanel"

    required property EditorController controller
    required property color textColor
    required property color mutedColor
    required property color borderColor
    required property color accentColor
    readonly property var trimInfo: controller.trimState
    readonly property string edgeName: trimInfo.edge === EditorController.TrimStart
        ? qsTr("Początek") : qsTr("Koniec")
    property bool editingNumbers: false

    function syncFields() {
        if (first && last && !editingNumbers) {
            first.text = trimInfo.firstFrame > 0 ? String(trimInfo.firstFrame) : ""
            last.text = trimInfo.lastFrame > 0 ? String(trimInfo.lastFrame) : ""
        }
    }

    function submitNumbers() {
        if (controller.setTrimFrames(first.text, last.text)) {
            editingNumbers = false
            view.forceActiveFocus(Qt.OtherFocusReason)
        }
    }

    function seconds(timeUs) {
        const precision = timeUs % 1000 !== 0 ? 6 : (timeUs % 1000000 !== 0 ? 3 : 0)
        return qsTr("%1 s").arg((timeUs / 1000000).toLocaleString(Qt.locale("pl_PL"), "f", precision))
    }

    function sign(value) {
        return value < 0 ? "−" : value > 0 ? "+" : ""
    }

    function stepHint() {
        let hint = qsTr("← / → o klatkę")
        const edgeDelta = trimInfo.deltaUs || 0
        const frameDelta = trimInfo.frameDelta || 0
        if (edgeDelta)
            hint += qsTr(" · %1 %2").arg(edgeName).arg(sign(edgeDelta) + seconds(Math.abs(edgeDelta)))
        if (edgeDelta || frameDelta)
            hint += qsTr(" · Długość %1 kl.").arg(sign(frameDelta) + Math.abs(frameDelta))
        return hint
    }

    onTrimInfoChanged: syncFields()
    Component.onCompleted: syncFields()
    onVisibleChanged: {
        if (visible) {
            syncFields()
            forceActiveFocus(Qt.OtherFocusReason)
        }
    }

    component TrimLabel: Text {
        color: view.textColor
        font.family: "Segoe UI"
        font.pixelSize: 13
        textFormat: Text.PlainText
    }

    component TrimButton: Basic.Button {
        id: button
        implicitHeight: 32
        leftPadding: 9
        rightPadding: 9
        focusPolicy: Qt.StrongFocus
        hoverEnabled: true
        Accessible.name: text
        Keys.onShortcutOverride: event => {
            if (event.key === Qt.Key_Space)
                event.accepted = true
        }
        contentItem: TrimLabel {
            text: button.text
            color: button.enabled ? view.textColor : view.mutedColor
            font.weight: Font.DemiBold
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: 5
            color: button.down ? "#293e3e" : button.hovered && button.enabled ? "#303942" : "#242b33"
            border.width: button.visualFocus ? 2 : 1
            border.color: button.visualFocus ? view.textColor : view.borderColor
        }
    }

    component FrameField: Basic.TextField {
        id: field
        Layout.fillWidth: true
        Layout.preferredWidth: 90
        implicitHeight: 32
        leftPadding: 8
        rightPadding: 8
        font.family: "Segoe UI"
        font.pixelSize: 13
        color: view.textColor
        selectionColor: "#38635d"
        selectedTextColor: "#ffffff"
        inputMethodHints: Qt.ImhDigitsOnly
        selectByMouse: true
        maximumLength: 19
        readOnly: !!view.trimInfo.loading
        onTextEdited: view.editingNumbers = true
        onAccepted: view.submitNumbers()
        Keys.onEscapePressed: view.controller.cancelTrim()
        background: Rectangle {
            radius: 5
            color: "#171b21"
            border.width: field.activeFocus ? 2 : 1
            border.color: field.activeFocus ? view.accentColor : view.borderColor
        }
    }

    component CutImage: ColumnLayout {
        id: side
        required property bool before
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.preferredWidth: 1
        spacing: 3

        TrimLabel {
            text: side.before ? qsTr("Przed cięciem") : qsTr("Po cięciu")
            font.weight: Font.DemiBold
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 50
            color: "#000000"
            radius: 4
            border.color: view.borderColor

            PreviewItem {
                objectName: side.before ? "trimBeforeImage" : "trimAfterImage"
                anchors.fill: parent
                anchors.margins: 2
                thumbnail: side.before ? view.controller.trimBeforeImage : view.controller.trimAfterImage
                Accessible.name: side.before ? qsTr("Obraz przed cięciem") : qsTr("Obraz po cięciu")
            }
        }
        TrimLabel {
            Layout.fillWidth: true
            elide: Text.ElideRight
            color: view.mutedColor
            text: view.trimInfo.loading ? qsTr("Wczytywanie…")
                : ((side.before ? view.trimInfo.beforeLabel : view.trimInfo.afterLabel) || "—")
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 4

        TrimLabel {
            objectName: "trimCutPosition"
            Layout.fillWidth: true
            font.weight: Font.DemiBold
            text: qsTr("%1 · %2 na osi · %3 kl.").arg(view.edgeName)
                .arg(view.seconds(view.trimInfo.cutUs || 0)).arg(view.trimInfo.frameCount || 0)
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 10
            CutImage { before: true }
            CutImage { before: false }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                TrimLabel { text: qsTr("Pierwsza kl. źródła") }
                FrameField {
                    id: first
                    objectName: "trimFirstFrame"
                    Accessible.name: qsTr("Pierwsza klatka źródła, numer od 1")
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                TrimLabel { text: qsTr("Ostatnia kl. źródła") }
                FrameField {
                    id: last
                    objectName: "trimLastFrame"
                    Accessible.name: qsTr("Ostatnia klatka źródła włącznie, numer od 1")
                }
            }
            TrimButton {
                objectName: "trimSetFrames"
                Layout.alignment: Qt.AlignBottom
                text: qsTr("Ustaw zakres")
                enabled: !view.trimInfo.loading
                onClicked: view.submitNumbers()
            }
        }

        TrimLabel {
            objectName: "trimNotice"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: view.trimInfo.error || view.trimInfo.warning ? "#ffd285" : view.mutedColor
            text: view.trimInfo.error || view.trimInfo.warning || view.stepHint()
        }

        RowLayout {
            spacing: 8
            TrimButton {
                objectName: "trimPlayAround"
                text: qsTr("Odtwórz wokół cięcia")
                enabled: !!view.trimInfo.canPlay && !view.editingNumbers
                onClicked: view.controller.playAroundTrim()
            }
            Item { Layout.fillWidth: true }
            TrimButton {
                objectName: "trimCancel"
                text: qsTr("Anuluj")
                onClicked: view.controller.cancelTrim()
            }
            TrimButton {
                objectName: "trimCommit"
                text: qsTr("Zatwierdź")
                enabled: !!view.trimInfo.canCommit && !view.editingNumbers
                onClicked: view.controller.commitTrim()
            }
        }
    }
}
