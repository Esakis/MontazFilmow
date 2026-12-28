import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Basic.Dialog {
    id: dialog
    objectName: "sceneDialog"

    required property EditorController controller
    required property color textColor
    required property color mutedColor
    required property color accentColor
    required property color borderColor
    property string clipId
    property var selected: []
    readonly property var cuts: controller.sceneCuts
    readonly property bool running: controller.detectingScenes
    readonly property bool hasResults: cuts.length > 0
    readonly property var selectedIndices: {
        const indices = []
        for (let i = 0; i < cuts.length; ++i) {
            if (selected[i])
                indices.push(i)
        }
        return indices
    }

    parent: Controls.Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(560, parent ? parent.width - 32 : 560)
    padding: 14
    title: qsTr("Wykryj sceny")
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
        controller.discardScenes()
        open()
    }

    function seconds(us) {
        return Number(us / 1000000).toLocaleString(Qt.locale("pl_PL"), "f", 6)
    }

    function setSelected(index, checked) {
        if (index >= 0 && index < cuts.length) {
            const next = selected.slice()
            next[index] = checked
            selected = next
        }
    }

    onAboutToHide: controller.discardScenes()
    onOpened: sensitivity.forceActiveFocus()
    onCutsChanged: {
        selected = Array(cuts.length).fill(true)
        if (hasResults && resultList)
            resultList.currentIndex = 0
    }
    onRunningChanged: {
        if (!visible)
            return
        if (running)
            cancelButton.forceActiveFocus()
        else if (hasResults)
            resultList.forceActiveFocus()
        else
            analyzeButton.forceActiveFocus()
    }

    background: Rectangle {
        radius: 6
        color: "#1d2128"
        border.color: dialog.borderColor
    }

    component ParameterBox: Basic.SpinBox {
        Layout.preferredWidth: 140
        enabled: !dialog.running
        editable: true
        activeFocusOnTab: true
        onValueChanged: {
            if (dialog.visible && !dialog.running)
                dialog.controller.discardScenes()
        }
    }

    component SceneThumbnail: Image {
        Layout.preferredWidth: 76
        Layout.preferredHeight: 44
        fillMode: Image.PreserveAspectFit
        cache: false
    }

    contentItem: ColumnLayout {
        spacing: 8
        GridLayout {
            columns: 2
            Layout.fillWidth: true
            Basic.Label {
                Layout.fillWidth: true
                text: qsTr("Czułość (1–100)")
            }
            ParameterBox {
                id: sensitivity
                objectName: "sceneSensitivity"
                Accessible.name: qsTr("Czułość wykrywania scen")
                from: 1
                to: 100
                value: 50
            }
            Basic.Label {
                Layout.fillWidth: true
                text: qsTr("Minimalna długość ujęcia (ms)")
            }
            ParameterBox {
                id: minimum
                objectName: "sceneMinimum"
                Accessible.name: qsTr("Minimalna długość ujęcia na osi w milisekundach")
                from: 1
                to: 60000
                value: 500
                stepSize: 50
            }
        }
        Basic.Label {
            Layout.fillWidth: true
            color: dialog.mutedColor
            wrapMode: Text.Wrap
            text: qsTr("Większa czułość wykrywa słabsze zmiany. Minimalna długość dotyczy odstępu między cięciami oraz od brzegów ujęcia na osi.")
        }
        Basic.Label {
            Layout.fillWidth: true
            visible: dialog.running
            text: qsTr("Analiza lokalna (%1%)").arg(dialog.controller.sceneProgress)
        }
        Basic.ProgressBar {
            objectName: "sceneProgress"
            Layout.fillWidth: true
            visible: dialog.running
            from: 0
            to: 100
            value: dialog.controller.sceneProgress
            indeterminate: value === 0
            Accessible.name: qsTr("Postęp wykrywania scen")
        }
        RowLayout {
            Layout.fillWidth: true
            visible: dialog.hasResults
            Basic.Label {
                Layout.fillWidth: true
                text: qsTr("Czas na osi · Wybrano %1 z %2")
                    .arg(dialog.selectedIndices.length).arg(dialog.cuts.length)
            }
            Basic.Label {
                Layout.preferredWidth: 76
                horizontalAlignment: Text.AlignHCenter
                color: dialog.mutedColor
                text: qsTr("Przed")
            }
            Basic.Label {
                Layout.preferredWidth: 76
                Layout.rightMargin: 16
                horizontalAlignment: Text.AlignHCenter
                color: dialog.mutedColor
                text: qsTr("Po")
            }
        }
        ListView {
            id: resultList
            objectName: "sceneResults"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(192, count * 48)
            visible: dialog.hasResults
            activeFocusOnTab: visible
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            keyNavigationEnabled: true
            model: dialog.cuts
            Accessible.name: qsTr("Granice scen. Strzałki zmieniają pozycję, spacja przełącza wybór.")
            Keys.onSpacePressed: event => {
                dialog.setSelected(currentIndex, !dialog.selected[currentIndex])
                event.accepted = true
            }
            Basic.ScrollBar.vertical: Basic.ScrollBar {}

            delegate: Rectangle {
                id: resultRow
                required property int index
                required property var modelData
                width: ListView.view.width - 16
                height: 48
                radius: 4
                color: ListView.isCurrentItem && resultList.activeFocus ? "#36434e" : "transparent"

                RowLayout {
                    anchors.fill: parent
                    Basic.CheckBox {
                        Layout.fillWidth: true
                        focusPolicy: Qt.NoFocus
                        checked: !!dialog.selected[resultRow.index]
                        text: qsTr("%1 s").arg(dialog.seconds(resultRow.modelData.timeUs))
                        onToggled: {
                            resultList.currentIndex = resultRow.index
                            resultList.forceActiveFocus()
                            dialog.setSelected(resultRow.index, checked)
                        }
                    }
                    SceneThumbnail { source: resultRow.modelData.beforeImage }
                    SceneThumbnail { source: resultRow.modelData.afterImage }
                }
            }
        }
        RowLayout {
            visible: dialog.hasResults
            Basic.Button {
                objectName: "sceneSelectAll"
                text: qsTr("Zaznacz wszystkie")
                enabled: dialog.selectedIndices.length < dialog.cuts.length
                onClicked: {
                    dialog.selected = Array(dialog.cuts.length).fill(true)
                    resultList.forceActiveFocus()
                }
            }
            Basic.Button {
                objectName: "sceneDeselectAll"
                text: qsTr("Odznacz wszystkie")
                enabled: dialog.selectedIndices.length > 0
                onClicked: {
                    dialog.selected = Array(dialog.cuts.length).fill(false)
                    resultList.forceActiveFocus()
                }
            }
        }
        Basic.Label {
            Layout.fillWidth: true
            visible: !dialog.running && text.length > 0
            color: dialog.controller.sceneError.length ? "#ffb5ad" : dialog.mutedColor
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            Accessible.role: dialog.controller.sceneError.length ? Accessible.AlertMessage : Accessible.StaticText
            text: dialog.controller.sceneError || (dialog.controller.sceneProgress === 100 && !dialog.hasResults
                ? qsTr("Brak ostrych zmian scen dla tych parametrów.") : "")
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            Basic.Button {
                id: analyzeButton
                objectName: "sceneAnalyze"
                visible: !dialog.running
                text: qsTr("Analizuj")
                onClicked: dialog.controller.detectScenes(dialog.clipId, sensitivity.value, minimum.value)
            }
            Basic.Button {
                id: cancelButton
                objectName: "sceneCancel"
                visible: dialog.running
                text: qsTr("Anuluj")
                onClicked: dialog.controller.cancelScenes()
            }
            Basic.Button {
                objectName: "sceneDiscard"
                visible: !dialog.running
                text: qsTr("Odrzuć")
                onClicked: dialog.close()
            }
            Basic.Button {
                objectName: "sceneApply"
                visible: dialog.hasResults
                enabled: dialog.selectedIndices.length > 0
                text: qsTr("Podziel")
                onClicked: {
                    if (dialog.controller.applySceneCuts(dialog.selectedIndices))
                        dialog.close()
                }
            }
        }
    }
}
