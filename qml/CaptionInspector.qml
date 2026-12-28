import QtQuick
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Basic.ScrollView {
    id: inspector
    objectName: "captionInspector"
    required property EditorController controller
    required property color textColor
    required property color mutedColor
    required property color borderColor
    required property color accentColor

    readonly property var cue: controller.selectedCue
    readonly property string styleKey: JSON.stringify([cue.cueId, cue.style])
    property bool fieldsReady: false
    property bool showError: false
    contentWidth: availableWidth
    contentHeight: fields.implicitHeight
    rightPadding: 10
    clip: true
    Basic.ScrollBar.horizontal.policy: Basic.ScrollBar.AlwaysOff

    function resetFields() {
        const style = cue.style
        if (!style)
            return
        familyField.text = style.fontFamily
        sizeField.text = formatPercent(style.sizeRelative)
        fillField.text = style.color
        outlineColorField.text = style.outlineColor
        outlineField.text = formatPercent(style.outlineRelative)
        xField.text = formatPercent(style.positionX)
        yField.text = formatPercent(style.positionY)
        showError = false
    }

    function formatPercent(value) {
        return (value * 100).toLocaleString(Qt.locale("pl_PL"), "f", 8).replace(/,?0+$/, "")
    }

    function readPercent(text, original) {
        if (text === formatPercent(original))
            return original
        if (!/^\d+([,.]\d+)?$/.test(text.trim()))
            return NaN
        return Number(text.trim().replace(",", ".")) / 100
    }

    function applyStyle() {
        if (!enabled || !cue.cueId)
            return
        const style = cue.style
        controller.setCueStyle(cue.cueId, {
            fontFamily: familyField.text,
            sizeRelative: readPercent(sizeField.text, style.sizeRelative),
            color: fillField.text,
            outlineColor: outlineColorField.text,
            outlineRelative: readPercent(outlineField.text, style.outlineRelative),
            positionX: readPercent(xField.text, style.positionX),
            positionY: readPercent(yField.text, style.positionY)
        })
        if (controller.cueError.length)
            showError = true
        else
            resetFields()
    }

    function reveal(control) {
        const flickable = contentItem
        const top = control.mapToItem(fields, 0, 0).y
        const bottom = top + control.height
        if (top < flickable.contentY)
            flickable.contentY = top
        else if (bottom > flickable.contentY + flickable.height)
            flickable.contentY = bottom - flickable.height
    }

    onStyleKeyChanged: if (fieldsReady) resetFields()
    Component.onCompleted: {
        fieldsReady = true
        resetFields()
    }

    component StyleField: ColumnLayout {
        id: field
        required property string label
        required property string fieldName
        property alias text: input.text
        property alias placeholderText: input.placeholderText
        property string help: ""
        spacing: 2
        Layout.fillWidth: true
        Layout.minimumWidth: 0

        Text {
            Layout.fillWidth: true
            text: field.label
            textFormat: Text.PlainText
            font.family: "Segoe UI"
            font.pixelSize: 12
            color: inspector.mutedColor
            wrapMode: Text.WordWrap
        }

        Basic.TextField {
            id: input
            objectName: field.fieldName
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            implicitHeight: 28
            leftPadding: 6
            rightPadding: 6
            selectByMouse: true
            color: inspector.textColor
            placeholderTextColor: inspector.mutedColor
            selectionColor: "#38635d"
            selectedTextColor: "#ffffff"
            font.family: "Segoe UI"
            font.pixelSize: 13
            Accessible.name: field.label
            Accessible.description: field.help
            onAccepted: inspector.applyStyle()
            onActiveFocusChanged: if (activeFocus) inspector.reveal(field)

            background: Rectangle {
                radius: 4
                color: "#171b21"
                border.color: input.activeFocus ? inspector.accentColor : inspector.borderColor
                border.width: input.activeFocus ? 2 : 1
            }
        }
    }

    ColumnLayout {
        id: fields
        width: inspector.availableWidth
        spacing: 5

        StyleField {
            id: familyField
            fieldName: "captionFontFamily"
            label: qsTr("Krój pisma")
            placeholderText: "Segoe UI"
            help: qsTr("Gdy pole jest puste lub krój jest niedostępny, używany jest domyślny krój.")
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            StyleField {
                id: sizeField
                Layout.preferredWidth: 1
                fieldName: "captionSize"
                label: qsTr("Wielkość (%)")
                help: qsTr("Procent wysokości kadru.")
            }
            StyleField {
                id: outlineField
                Layout.preferredWidth: 1
                fieldName: "captionOutlineWidth"
                label: qsTr("Obrys (%)")
                help: qsTr("Grubość obrysu w procentach wysokości kadru.")
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            StyleField {
                id: xField
                Layout.preferredWidth: 1
                fieldName: "captionPositionX"
                label: qsTr("Poziom (%)")
                help: qsTr("Środek napisu od lewej krawędzi kadru.")
            }
            StyleField {
                id: yField
                Layout.preferredWidth: 1
                fieldName: "captionPositionY"
                label: qsTr("Pion (%)")
                help: qsTr("Dolny brzeg napisu od góry kadru.")
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            StyleField {
                id: fillField
                Layout.preferredWidth: 1
                fieldName: "captionColor"
                label: qsTr("Kolor tekstu")
                help: qsTr("#AARRGGBB. Pierwsze dwie cyfry oznaczają krycie od 00 do FF.")
            }
            StyleField {
                id: outlineColorField
                Layout.preferredWidth: 1
                fieldName: "captionOutlineColor"
                label: qsTr("Kolor obrysu")
                help: fillField.help
            }
        }

        Basic.Button {
            id: applyButton
            objectName: "applyCaptionStyleButton"
            Layout.fillWidth: true
            implicitHeight: 30
            text: qsTr("Zastosuj styl")
            focusPolicy: Qt.StrongFocus
            onClicked: inspector.applyStyle()
            onActiveFocusChanged: if (activeFocus) inspector.reveal(applyButton)
            Keys.onShortcutOverride: event => {
                if (event.key === Qt.Key_Space)
                    event.accepted = true
            }
            Keys.onReturnPressed: inspector.applyStyle()
            Keys.onEnterPressed: inspector.applyStyle()

            contentItem: Text {
                color: inspector.textColor
                text: applyButton.text
                font.family: "Segoe UI"
                font.pixelSize: 13
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: 4
                color: applyButton.down ? "#2a4946" : applyButton.hovered ? "#293e3e" : "#242b33"
                border.color: applyButton.visualFocus ? inspector.textColor : inspector.accentColor
                border.width: applyButton.visualFocus ? 2 : 1
            }
        }

        Text {
            id: errorLabel
            objectName: "captionStyleError"
            Layout.fillWidth: true
            visible: inspector.showError && text.length > 0
            text: inspector.controller.cueError
            textFormat: Text.PlainText
            color: "#ffb5ad"
            font.family: "Segoe UI"
            font.pixelSize: 12
            wrapMode: Text.WordWrap
            Accessible.role: Accessible.StaticText
            onVisibleChanged: if (visible) Qt.callLater(() => inspector.reveal(errorLabel))
        }
    }
}
