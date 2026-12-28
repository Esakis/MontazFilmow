import QtQuick
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Basic.Dialog {
    id: dialog
    objectName: "backgroundRemovalDialog"
    required property EditorController controller
    required property color surfaceColor
    required property color fieldColor
    required property color textColor
    required property color mutedColor
    required property color borderColor

    property string clipId
    property int previousMode
    property string editError

    anchors.centerIn: parent
    width: 440
    padding: 18
    title: qsTr("Usuwanie tła")
    modal: true
    focus: true
    closePolicy: Basic.Popup.CloseOnEscape
    header: null
    palette.window: surfaceColor
    palette.base: fieldColor
    palette.button: "#242b33"
    palette.text: textColor
    palette.windowText: textColor
    palette.buttonText: textColor
    palette.highlight: "#38635d"
    palette.highlightedText: textColor
    font.family: "Segoe UI"
    font.pixelSize: 14

    background: Rectangle {
        color: dialog.surfaceColor
        border.color: dialog.borderColor
        radius: 8
    }

    function openFor(clip) {
        controller.pause()
        clipId = clip.clipId
        previousMode = clip.backgroundMode
        mode.currentIndex = previousMode
        colorField.text = clip.backgroundColor
        const key = colorField.text.toUpperCase()
        paletteChoice.currentIndex = key === "#00FF00" ? 0 : key === "#0000FF" ? 1 : 2
        threshold.value = clip.backgroundThreshold
        softness.value = clip.backgroundSoftness
        editError = ""
        open()
    }

    function commit(clear) {
        const clip = controller.selectedVideoClip
        if (clip.clipId !== clipId) {
            editError = qsTr("Wybierz klip ponownie, aby zmienić usuwanie tła.")
            return
        }
        const selectedMode = clear ? 0 : mode.currentIndex
        if (selectedMode === 2 && !colorField.acceptableInput)
            return
        const key = clear ? "#00FF00" : selectedMode === 2 ? colorField.text : clip.backgroundColor
        const changed = controller.setBackgroundRemoval(clipId, selectedMode,
            key, clear ? 0.2 : threshold.value,
            clear ? 0.1 : softness.value)
        editError = controller.backgroundEditError
        if (changed || editError.length === 0)
            close()
    }

    onOpened: mode.forceActiveFocus()

    Shortcut {
        sequences: ["Ctrl+Return", "Ctrl+Enter"]
        enabled: dialog.opened
        autoRepeat: false
        onActivated: if (applyButton.enabled) dialog.commit(false)
    }

    contentItem: ColumnLayout {
        spacing: 9

        Text {
            text: dialog.title
            color: dialog.textColor
            font.pixelSize: 18
            font.weight: Font.DemiBold
        }

        Text {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: dialog.mutedColor
            text: qsTr("Maska odsłania niższe ścieżki. Na V1 przezroczyste miejsca w MP4 mają czarne tło.")
        }

        Basic.ComboBox {
            id: mode
            objectName: "backgroundMode"
            Layout.fillWidth: true
            model: [qsTr("Wyłączone"), qsTr("Osoba (lokalnie)"), qsTr("Kolor")]
            Accessible.name: qsTr("Tryb usuwania tła")
            onActivated: {
                if (threshold.value === (dialog.previousMode === 1 ? 0.5 : 0.2))
                    threshold.value = currentIndex === 1 ? 0.5 : 0.2
                dialog.previousMode = currentIndex
            }
        }

        RowLayout {
            Layout.fillWidth: true
            visible: mode.currentIndex === 2
            spacing: 8

            Basic.ComboBox {
                id: paletteChoice
                Layout.fillWidth: true
                model: [qsTr("Zielony"), qsTr("Niebieski"), qsTr("Własny")]
                Accessible.name: qsTr("Paleta koloru tła")
                onActivated: {
                    if (currentIndex === 0)
                        colorField.text = "#00FF00"
                    else if (currentIndex === 1)
                        colorField.text = "#0000FF"
                    else {
                        colorField.forceActiveFocus()
                        colorField.selectAll()
                    }
                }
            }

            Basic.TextField {
                id: colorField
                objectName: "backgroundColor"
                Layout.preferredWidth: 105
                placeholderText: "#RRGGBB"
                selectByMouse: true
                validator: RegularExpressionValidator { regularExpression: /^#[0-9A-Fa-f]{6}$/ }
                Accessible.name: qsTr("Kolor tła w formacie #RRGGBB")
                onTextEdited: paletteChoice.currentIndex = 2
                onAccepted: if (applyButton.enabled) dialog.commit(false)
            }
        }

        GridLayout {
            Layout.fillWidth: true
            visible: mode.currentIndex !== 0
            columns: 3
            columnSpacing: 8

            Text {
                text: qsTr("Próg")
                color: dialog.textColor
            }
            MaskSlider {
                id: threshold
                objectName: "backgroundThreshold"
                Accessible.name: qsTr("Próg maski")
            }
            ParameterValue { value: threshold.value }

            Text {
                text: qsTr("Miękkość")
                color: dialog.textColor
            }
            MaskSlider {
                id: softness
                objectName: "backgroundSoftness"
                Accessible.name: qsTr("Miękkość krawędzi maski")
            }
            ParameterValue { value: softness.value }
        }

        Text {
            Layout.fillWidth: true
            visible: text.length > 0
            text: mode.currentIndex === 2 && !colorField.acceptableInput
                ? qsTr("Wpisz kolor w formacie #RRGGBB.") : dialog.editError
            color: "#ffb5ad"
            wrapMode: Text.WordWrap
            Accessible.role: Accessible.AlertMessage
        }

        RowLayout {
            Layout.alignment: Qt.AlignRight
            ActionButton {
                objectName: "backgroundClear"
                text: qsTr("Wyczyść")
                onClicked: dialog.commit(true)
            }
            ActionButton {
                text: qsTr("Anuluj")
                onClicked: dialog.close()
            }
            ActionButton {
                id: applyButton
                objectName: "backgroundApply"
                text: qsTr("Zastosuj")
                enabled: mode.currentIndex !== 2 || colorField.acceptableInput
                Accessible.description: qsTr("Skrót Ctrl+Enter")
                onClicked: dialog.commit(false)
            }
        }
    }

    component MaskSlider: Basic.Slider {
        Layout.fillWidth: true
        from: 0
        to: 1
        stepSize: 0.01
        snapMode: Basic.Slider.SnapAlways
        focusPolicy: Qt.StrongFocus
    }

    component ParameterValue: Text {
        required property real value
        Layout.minimumWidth: 36
        text: value.toLocaleString(Qt.locale("pl_PL"), "f", 2)
        color: dialog.textColor
        horizontalAlignment: Text.AlignRight
    }

    component ActionButton: Basic.Button {
        id: action
        focusPolicy: Qt.StrongFocus
        Keys.onReturnPressed: event => {
            if (!event.isAutoRepeat)
                action.clicked()
        }
        Keys.onEnterPressed: event => {
            if (!event.isAutoRepeat)
                action.clicked()
        }
    }
}
