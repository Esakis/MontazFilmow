import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Basic.Dialog {
    id: dialog
    objectName: "silenceDialog"

    required property EditorController controller
    required property color textColor
    required property color mutedColor
    required property color accentColor
    required property color borderColor
    property string clipId
    property bool paired: false
    property var selected: []
    readonly property var ranges: controller.silenceRanges
    readonly property bool running: controller.detectingSilence
    readonly property bool hasResults: ranges.length > 0
    readonly property var summary: {
        const indices = []
        let duration = 0
        for (let i = 0; i < ranges.length; ++i) {
            if (selected[i]) {
                indices.push(i)
                duration += ranges[i].endUs - ranges[i].startUs
            }
        }
        return { indices: indices, duration: duration }
    }

    parent: Controls.Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(620, parent ? parent.width - 32 : 620)
    title: qsTr("Wykryj ciszę")
    modal: true
    focus: true
    padding: 16
    closePolicy: Basic.Popup.CloseOnEscape
    palette.window: "#1d2128"
    palette.windowText: textColor
    palette.base: "#262c34"
    palette.text: textColor
    palette.button: "#303943"
    palette.buttonText: textColor
    palette.highlight: accentColor

    function openFor(id, pair) {
        clipId = id
        paired = pair
        closeGaps.checked = true
        controller.discardSilence()
        open()
    }

    function seconds(us) {
        return Number(us / 1000000).toLocaleString(Qt.locale("pl_PL"), "f", 3)
    }

    function setSelected(index, checked) {
        if (index >= 0 && index < ranges.length) {
            const next = selected.slice()
            next[index] = checked
            selected = next
        }
    }

    onAboutToHide: controller.discardSilence()
    onOpened: threshold.forceActiveFocus()
    onRangesChanged: {
        selected = Array(ranges.length).fill(true)
        if (hasResults && rangeList)
            rangeList.currentIndex = 0
    }
    onRunningChanged: {
        if (!visible)
            return
        if (running)
            cancelButton.forceActiveFocus()
        else if (hasResults)
            rangeList.forceActiveFocus()
        else
            analyzeButton.forceActiveFocus()
    }

    background: Rectangle {
        radius: 6
        color: "#1d2128"
        border.color: dialog.borderColor
    }

    component ParameterLabel: Basic.Label {
        color: dialog.textColor
        Layout.fillWidth: true
    }

    component ParameterBox: Basic.SpinBox {
        Layout.preferredWidth: 140
        enabled: !dialog.running
        editable: true
        activeFocusOnTab: true
        onValueModified: {
            if (dialog.controller.silenceProgress === 100)
                dialog.controller.discardSilence()
        }
    }

    contentItem: ColumnLayout {
        spacing: 10

        GridLayout {
            columns: 2
            Layout.fillWidth: true

            ParameterLabel { text: qsTr("Próg ciszy (dBFS)") }
            ParameterBox {
                id: threshold
                objectName: "silenceThreshold"
                Accessible.name: qsTr("Próg ciszy w dBFS")
                from: -100
                to: 0
                value: -40
            }
            ParameterLabel { text: qsTr("Minimalny czas ciszy (ms)") }
            ParameterBox {
                id: minimum
                objectName: "silenceMinimum"
                Accessible.name: qsTr("Minimalny czas ciszy w milisekundach")
                from: 10
                to: 60000
                value: 500
                stepSize: 50
            }
            ParameterLabel { text: qsTr("Zachowaj z każdej strony (ms)") }
            ParameterBox {
                id: paddingBox
                objectName: "silencePadding"
                Accessible.name: qsTr("Margines zachowany z każdej strony w milisekundach")
                from: 0
                to: 10000
                value: 100
                stepSize: 10
            }
        }

        Basic.Label {
            Layout.fillWidth: true
            visible: dialog.running
            color: dialog.textColor
            text: qsTr("Analiza lokalna (%1%)").arg(dialog.controller.silenceProgress)
        }
        Basic.ProgressBar {
            objectName: "silenceProgress"
            Layout.fillWidth: true
            visible: dialog.running
            from: 0
            to: 100
            value: dialog.controller.silenceProgress
            Accessible.name: qsTr("Postęp wykrywania ciszy")
        }
        Basic.Label {
            Layout.fillWidth: true
            visible: dialog.hasResults
            color: dialog.textColor
            wrapMode: Text.Wrap
            text: qsTr("Czasy na osi projektu. Wybrano %1 z %2 fragmentów, łącznie %3 s.")
                .arg(dialog.summary.indices.length).arg(dialog.ranges.length).arg(dialog.seconds(dialog.summary.duration))
        }
        ListView {
            id: rangeList
            objectName: "silenceResults"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(180, count * 34)
            visible: dialog.hasResults
            activeFocusOnTab: visible
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            keyNavigationEnabled: true
            model: dialog.ranges
            Accessible.name: qsTr("Fragmenty ciszy. Strzałki zmieniają pozycję, spacja przełącza wybór.")
            Keys.onSpacePressed: event => {
                dialog.setSelected(currentIndex, !dialog.selected[currentIndex])
                event.accepted = true
            }
            Basic.ScrollBar.vertical: Basic.ScrollBar {}

            delegate: Basic.CheckBox {
                id: choice
                required property int index
                required property var modelData
                width: ListView.view.width - 16
                height: 34
                focusPolicy: Qt.NoFocus
                checked: !!dialog.selected[index]
                text: qsTr("%1–%2 s (%3 s)").arg(dialog.seconds(modelData.startUs))
                    .arg(dialog.seconds(modelData.endUs)).arg(dialog.seconds(modelData.endUs - modelData.startUs))
                onToggled: {
                    rangeList.currentIndex = index
                    rangeList.forceActiveFocus()
                    dialog.setSelected(index, checked)
                }
                background: Rectangle {
                    radius: 4
                    color: choice.ListView.isCurrentItem && rangeList.activeFocus ? "#36434e" : "transparent"
                }
            }
        }

        Basic.CheckBox {
            id: closeGaps
            objectName: "silenceCloseGaps"
            visible: dialog.hasResults
            text: qsTr("Domknij luki")
            checked: true
        }
        Basic.Label {
            Layout.fillWidth: true
            visible: dialog.hasResults
            color: dialog.mutedColor
            wrapMode: Text.Wrap
            text: !closeGaps.checked
                ? (dialog.paired
                    ? qsTr("Pozostałe klipy zachowają położenie. Cięcie zostanie odrzucone, jeśli naruszy napis lub warstwę V2/V3.")
                    : qsTr("Pozostałe klipy zachowają położenie na osi."))
                : dialog.paired
                    ? qsTr("Późniejsze ujęcia V1 przesuną się razem z powiązanym dźwiękiem i przypiętymi napisami. Inne ścieżki zachowają położenie. Cięcie zostanie odrzucone, jeśli zakłóci synchronizację napisów lub warstw V2/V3.")
                    : qsTr("Późniejsze klipy na tej samej ścieżce audio przesuną się. Inne ścieżki zachowają położenie.")
        }
        Basic.Label {
            Layout.fillWidth: true
            visible: !dialog.running && text.length > 0
            color: dialog.controller.silenceError.length ? "#ffb5ad" : dialog.mutedColor
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            Accessible.role: dialog.controller.silenceError.length ? Accessible.AlertMessage : Accessible.StaticText
            text: dialog.controller.silenceError || (dialog.controller.silenceProgress === 100 && !dialog.hasResults
                ? qsTr("Brak fragmentów ciszy do wycięcia dla tych parametrów.") : "")
        }

        RowLayout {
            Layout.alignment: Qt.AlignRight
            Basic.Button {
                id: analyzeButton
                objectName: "silenceAnalyze"
                visible: !dialog.running
                text: qsTr("Analizuj")
                onClicked: dialog.controller.detectSilence(dialog.clipId, threshold.value, minimum.value, paddingBox.value)
            }
            Basic.Button {
                id: cancelButton
                objectName: "silenceCancel"
                visible: dialog.running
                text: qsTr("Anuluj")
                onClicked: dialog.controller.cancelSilence()
            }
            Basic.Button {
                objectName: "silenceDiscard"
                visible: !dialog.running
                text: qsTr("Odrzuć")
                onClicked: dialog.close()
            }
            Basic.Button {
                objectName: "silenceApply"
                visible: dialog.hasResults
                enabled: dialog.summary.indices.length > 0
                text: qsTr("Wytnij")
                onClicked: {
                    if (dialog.controller.applySilenceCuts(dialog.summary.indices, closeGaps.checked))
                        dialog.close()
                }
            }
        }
    }
}
