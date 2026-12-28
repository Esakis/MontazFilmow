import QtQuick
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Basic.Dialog {
    id: dialog
    objectName: "transformKeyframesDialog"
    required property EditorController controller
    required property color surfaceColor
    required property color fieldColor
    required property color textColor
    required property color mutedColor
    required property color borderColor
    required property color accentColor

    property string clipId
    property real durationUs: 0
    property real cursorOffset: -1
    property real offsetUs: 0
    property var points: []
    property string editError

    anchors.centerIn: parent
    width: 580
    padding: 18
    modal: true
    focus: true
    title: qsTr("Klatki kluczowe transformacji")
    font.family: "Segoe UI"
    font.pixelSize: 14
    palette.window: surfaceColor
    palette.base: fieldColor
    palette.button: "#242b33"
    palette.text: textColor
    palette.windowText: textColor
    palette.buttonText: textColor
    palette.highlight: "#2a4946"
    palette.highlightedText: textColor
    header: null

    background: Rectangle {
        color: dialog.surfaceColor
        border.color: dialog.borderColor
        radius: 8
    }

    onOpened: xField.forceActiveFocus()
    onClosed: points = []

    function openFor(clip) {
        controller.pause()
        clipId = clip.clipId
        durationUs = clip.durationUs
        const cursor = controller.cursorTimeUs - clip.startUs
        cursorOffset = cursor >= 0 && cursor <= durationUs ? cursor : -1
        reload(cursorOffset >= 0 ? cursorOffset : 0)
        open()
    }

    function decimal(field) {
        const value = field.text.trim().replace(",", ".").replace("−", "-")
        return /^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?$/.test(value) ? Number(value) : NaN
    }

    function seconds(timeUs) {
        const precision = timeUs % 1000 !== 0 ? 6 : (timeUs % 1000000 !== 0 ? 3 : 0)
        return qsTr("%1 s").arg((timeUs / 1000000).toLocaleString(Qt.locale("pl_PL"), "f", precision))
    }

    function loadPosition(timeUs) {
        offsetUs = timeUs
        const values = controller.transformAtOffset(clipId, timeUs)
        xField.text = String(values.x).replace(".", ",")
        yField.text = String(values.y).replace(".", ",")
        scaleField.text = String(values.scale).replace(".", ",")
        rotationField.text = String(values.rotation).replace(".", ",")
        pointList.currentIndex = points.findIndex(point => point.offsetUs === timeUs)
        if (pointList.currentIndex >= 0)
            pointList.positionViewAtIndex(pointList.currentIndex, ListView.Contain)
        editError = ""
    }

    function reload(timeUs) {
        points = controller.transformKeyframes(clipId)
        loadPosition(timeUs)
    }

    function isCurrentClip() {
        return controller.selectedVideoTransform.clipId === clipId
    }

    function save() {
        const currentClip = isCurrentClip()
        if (currentClip && controller.setTransformKeyframe(clipId, offsetUs,
                decimal(xField), decimal(yField), decimal(scaleField), decimal(rotationField))) {
            reload(offsetUs)
        } else {
            editError = (currentClip && controller.transformKeyframeError)
                || qsTr("Nie udało się zapisać punktu. Sprawdź wartości i zaznaczenie klipu.")
        }
    }

    component Field: Basic.TextField {
        id: field
        required property string label
        Layout.fillWidth: true
        implicitHeight: 34
        leftPadding: 10
        rightPadding: 10
        selectByMouse: true
        inputMethodHints: Qt.ImhFormattedNumbersOnly
        Accessible.name: label
        onAccepted: dialog.save()
        background: Rectangle {
            radius: 5
            color: dialog.fieldColor
            border.color: field.activeFocus ? dialog.accentColor : dialog.borderColor
            border.width: field.activeFocus ? 2 : 1
        }
    }

    component ActionButton: Basic.Button {
        id: button
        implicitHeight: 34
        leftPadding: 8
        rightPadding: 8
        focusPolicy: Qt.StrongFocus
        Keys.onReturnPressed: event => { if (!event.isAutoRepeat) clicked() }
        Keys.onEnterPressed: event => { if (!event.isAutoRepeat) clicked() }
        background: Rectangle {
            radius: 5
            color: button.down || button.highlighted ? "#2a4946" : "#242b33"
            border.color: button.visualFocus ? dialog.textColor : dialog.borderColor
            border.width: button.visualFocus ? 2 : 1
        }
    }

    contentItem: ColumnLayout {
        spacing: 8

        Basic.Label {
            text: dialog.title
            font.pixelSize: 19
            font.bold: true
        }

        Basic.Label {
            Layout.fillWidth: true
            color: dialog.mutedColor
            wrapMode: Text.WordWrap
            text: qsTr("Punkty zastępują ustawienia bazowe. Po wyczyszczeniu wrócą wartości bazowe.")
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 104
            color: dialog.fieldColor
            border.color: dialog.borderColor
            radius: 5

            ListView {
                id: pointList
                objectName: "transformKeyframeList"
                anchors.fill: parent
                anchors.margins: 2
                clip: true
                keyNavigationEnabled: false
                model: dialog.points
                Accessible.name: qsTr("Punkty transformacji")
                Basic.ScrollBar.vertical: Basic.ScrollBar {}

                delegate: Basic.ItemDelegate {
                    required property var modelData
                    width: pointList.width - 12
                    height: 32
                    focusPolicy: Qt.StrongFocus
                    highlighted: ListView.isCurrentItem
                    text: qsTr("%1     X %2   Y %3   Skala %4   Obrót %5°").arg(dialog.seconds(modelData.offsetUs))
                        .arg(String(modelData.x).replace(".", ",")).arg(String(modelData.y).replace(".", ","))
                        .arg(String(modelData.scale).replace(".", ",")).arg(String(modelData.rotation).replace(".", ","))
                    onClicked: dialog.loadPosition(modelData.offsetUs)
                    Keys.onReturnPressed: event => { if (!event.isAutoRepeat) clicked() }
                    Keys.onEnterPressed: event => { if (!event.isAutoRepeat) clicked() }
                }
            }

            Basic.Label {
                anchors.centerIn: parent
                color: dialog.mutedColor
                visible: pointList.count === 0
                text: qsTr("Brak punktów")
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Basic.Label {
                Layout.fillWidth: true
                text: qsTr("%1 od początku klipu").arg(dialog.seconds(dialog.offsetUs))
            }
            ActionButton {
                text: qsTr("Kursor")
                enabled: dialog.cursorOffset >= 0
                Accessible.description: enabled ? qsTr("Wybierz pozycję kursora na osi.")
                    : qsTr("Ustaw kursor wewnątrz klipu przed otwarciem dialogu.")
                onClicked: dialog.loadPosition(dialog.cursorOffset)
            }
            ActionButton {
                text: qsTr("Początek")
                onClicked: dialog.loadPosition(0)
            }
            ActionButton {
                text: qsTr("Koniec")
                onClicked: dialog.loadPosition(dialog.durationUs)
            }
        }

        GridLayout {
            Layout.fillWidth: true
            columns: 4
            columnSpacing: 8
            rowSpacing: 4

            Basic.Label { text: xField.label }
            Basic.Label { text: yField.label }
            Basic.Label { text: scaleField.label }
            Basic.Label { text: rotationField.label }
            Field { id: xField; objectName: "keyframeX"; label: qsTr("X (−2 do 2)") }
            Field { id: yField; objectName: "keyframeY"; label: qsTr("Y (−2 do 2)") }
            Field { id: scaleField; objectName: "keyframeScale"; label: qsTr("Skala (0,05–8)") }
            Field { id: rotationField; objectName: "keyframeRotation"; label: qsTr("Obrót (−360° do 360°)") }
        }

        Basic.Label {
            Layout.fillWidth: true
            Layout.minimumHeight: 18
            text: dialog.editError || qsTr("Zoom ustawia skalę od 1 do 1,3 przez cały klip i zastępuje punkty.")
            wrapMode: Text.WordWrap
            color: dialog.editError ? "#ffb5ad" : dialog.mutedColor
            Accessible.role: dialog.editError ? Accessible.AlertMessage : Accessible.StaticText
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            ActionButton {
                objectName: "keyframeSave"
                text: qsTr("Zapisz punkt")
                highlighted: true
                onClicked: dialog.save()
            }
            ActionButton {
                objectName: "keyframeRemove"
                text: qsTr("Usuń punkt")
                enabled: pointList.currentIndex >= 0
                onClicked: {
                    if (dialog.isCurrentClip()
                            && dialog.controller.removeTransformKeyframe(dialog.clipId, dialog.offsetUs))
                        dialog.reload(dialog.offsetUs)
                    else
                        dialog.editError = qsTr("Nie udało się usunąć punktu.")
                }
            }
            ActionButton {
                objectName: "keyframeClear"
                text: qsTr("Wyczyść")
                enabled: pointList.count > 0
                onClicked: {
                    if (dialog.isCurrentClip() && dialog.controller.clearTransformKeyframes(dialog.clipId))
                        dialog.reload(dialog.offsetUs)
                    else
                        dialog.editError = qsTr("Nie udało się wyczyścić punktów.")
                }
            }
            ActionButton {
                objectName: "keyframeZoom"
                text: qsTr("Płynny zoom")
                onClicked: {
                    const currentClip = dialog.isCurrentClip()
                    if (currentClip && dialog.controller.applyTransformZoom(dialog.clipId))
                        dialog.reload(dialog.offsetUs)
                    else
                        dialog.editError = (currentClip && dialog.controller.transformKeyframeError)
                            || qsTr("Nie udało się zastosować płynnego zoomu.")
                }
            }
            Item { Layout.fillWidth: true }
            ActionButton {
                objectName: "keyframeClose"
                text: qsTr("Zamknij")
                onClicked: dialog.close()
            }
        }
    }
}
