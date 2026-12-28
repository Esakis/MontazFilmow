import QtQuick
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Basic.Popup {
    id: settings
    objectName: "projectSettings"
    required property EditorController controller
    required property color textColor
    required property color surfaceColor
    required property color borderColor
    required property color accentColor

    anchors.centerIn: parent
    width: 410
    padding: 18
    modal: true
    focus: true
    closePolicy: Basic.Popup.CloseOnEscape
    font.family: "Segoe UI"
    palette.window: surfaceColor
    palette.base: "#242b33"
    palette.button: "#242b33"
    palette.text: textColor
    palette.windowText: textColor
    palette.buttonText: textColor
    palette.highlight: "#2a4946"
    palette.highlightedText: textColor

    readonly property var sizes: [[-1, -1], [1920, 1080], [1080, 1920],
                                   [3840, 2160], [2160, 3840], [0, 0]]
    readonly property var rates: [[0, 0], [24000, 1001], [24, 1], [25, 1],
                                   [30000, 1001], [30, 1], [50, 1], [60000, 1001], [60, 1]]
    property string errorText: ""

    onAboutToShow: {
        sizeSelector.currentIndex = 0
        rateSelector.currentIndex = 0
        fitSelector.currentIndex = controller.profileCover ? 1 : 0
        errorText = ""
    }
    onOpened: sizeSelector.forceActiveFocus()

    function applySettings() {
        const size = sizes[sizeSelector.currentIndex]
        const rate = rates[rateSelector.currentIndex]
        if (controller.setProjectProfile(size[0], size[1], rate[0], rate[1], fitSelector.currentIndex === 1))
            close()
        else
            errorText = controller.profileError
    }

    background: Rectangle {
        color: settings.surfaceColor
        border.color: settings.borderColor
        radius: 8
    }

    component FieldLabel: Basic.Label {
        Layout.fillWidth: true
        color: settings.textColor
        font.family: settings.font.family
        font.pixelSize: 14
        textFormat: Text.PlainText
        wrapMode: Text.WordWrap
    }

    component Selector: Basic.ComboBox {
        id: field
        Layout.fillWidth: true
        implicitHeight: 34
        focusPolicy: Qt.StrongFocus
        font.family: settings.font.family
        font.pixelSize: 14
        background: Rectangle {
            radius: 5
            color: field.down ? "#2a4946" : "#242b33"
            border.color: field.activeFocus ? settings.accentColor : settings.borderColor
        }
    }

    contentItem: ColumnLayout {
        spacing: 8

        FieldLabel {
            text: qsTr("Format projektu")
            font.pixelSize: 18
            font.weight: Font.DemiBold
        }

        FieldLabel {
            text: qsTr("Rozdzielczość")
        }
        Selector {
            id: sizeSelector
            objectName: "projectProfilePresetSelector"
            Accessible.name: qsTr("Rozdzielczość projektu")
            model: [qsTr("Bieżąca (%1 × %2)").arg(settings.controller.profileWidth).arg(settings.controller.profileHeight),
                    qsTr("1920 × 1080"), qsTr("1080 × 1920"), qsTr("3840 × 2160"), qsTr("2160 × 3840"),
                    qsTr("Zgodny z pierwszym plikiem")]
        }

        FieldLabel {
            text: qsTr("Klatkaż")
        }
        Selector {
            id: rateSelector
            objectName: "projectProfileFpsSelector"
            Accessible.name: qsTr("Klatkaż projektu")
            readonly property string currentRate: settings.controller.profileFpsDen === 1
                ? String(settings.controller.profileFpsNum)
                : qsTr("%1/%2").arg(settings.controller.profileFpsNum).arg(settings.controller.profileFpsDen)
            model: [sizeSelector.currentIndex === 5 ? qsTr("Klatkaż pierwszego pliku")
                                                    : qsTr("Bieżący (%1 kl./s)").arg(currentRate),
                    "24000/1001", "24", "25", "30000/1001", "30", "50", "60000/1001", "60"]
        }

        FieldLabel {
            text: qsTr("Dopasowanie obrazu")
        }
        Selector {
            id: fitSelector
            objectName: "projectProfileFitSelector"
            Accessible.name: qsTr("Dopasowanie obrazu")
            model: [qsTr("Cały obraz z pasami"), qsTr("Wypełnij płótno, kadrując od środka")]
        }

        FieldLabel {
            objectName: "projectProfileError"
            visible: text.length > 0
            text: settings.errorText
            color: "#ffb9ab"
            Accessible.role: Accessible.AlertMessage
        }

        RowLayout {
            Layout.alignment: Qt.AlignRight
            Basic.Button {
                objectName: "cancelProjectProfileButton"
                text: qsTr("Anuluj")
                onClicked: settings.close()
            }
            Basic.Button {
                objectName: "applyProjectProfileButton"
                text: qsTr("Zastosuj")
                onClicked: settings.applySettings()
            }
        }
    }
}
