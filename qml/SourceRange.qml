import QtQuick
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Basic.ScrollView {
    id: view
    objectName: "sourceRange"

    required property EditorController controller
    required property color textColor
    required property color mutedColor
    required property color borderColor
    property color accentColor: palette.highlight

    readonly property var selection: controller.sourceRange
    readonly property var first: selection.inIndex ?? -1
    readonly property var last: selection.outIndex ?? -1
    readonly property bool reversed: first >= 0 && last >= 0 && last < first

    clip: true
    rightPadding: 10
    contentWidth: availableWidth
    contentHeight: fields.implicitHeight
    Basic.ScrollBar.horizontal.policy: Basic.ScrollBar.AlwaysOff
    Basic.ScrollBar.vertical: Basic.ScrollBar {
        id: scrollBar
        policy: Basic.ScrollBar.AsNeeded
        padding: 2
        contentItem: Rectangle {
            implicitWidth: 6
            radius: 3
            color: scrollBar.pressed ? view.accentColor : view.mutedColor
        }
    }

    function seconds(timeUs, precision) {
        return timeUs === undefined ? "—" : qsTr("%1 s").arg(
            (timeUs / 1000000).toLocaleString(Qt.locale("pl_PL"), "f", precision))
    }

    function edgeSeconds(timeUs) {
        if (timeUs !== undefined)
            timeUs = Math.trunc(timeUs / 1000) * 1000
        return seconds(timeUs, 3)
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

    component RangeLabel: Text {
        Layout.fillWidth: true
        font.family: "Segoe UI"
        font.pixelSize: 13
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: view.textColor
    }

    component RangeButton: Basic.Button {
        id: button
        property bool emphasized: false

        Layout.fillWidth: true
        focusPolicy: Qt.StrongFocus
        hoverEnabled: true
        padding: 6
        font.family: "Segoe UI"
        font.pixelSize: 13
        font.weight: emphasized ? Font.DemiBold : Font.Normal
        Accessible.name: text
        Basic.ToolTip.visible: (hovered || visualFocus) && Accessible.description.length > 0
        Basic.ToolTip.delay: 450
        Basic.ToolTip.text: Accessible.description
        Keys.onShortcutOverride: event => {
            if (visualFocus && event.key === Qt.Key_Space)
                event.accepted = true
        }
        onActiveFocusChanged: if (activeFocus) view.reveal(button)

        contentItem: Text {
            text: button.text
            font: button.font
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            color: !button.enabled ? view.mutedColor
                   : button.emphasized ? "#102421" : view.textColor
        }

        background: Rectangle {
            implicitHeight: 30
            radius: 5
            color: {
                if (!button.enabled)
                    return "#1a1e24"
                if (button.emphasized)
                    return button.down ? "#4cb8a9" : (button.hovered ? "#84e5d7" : view.accentColor)
                return button.down ? "#293e3e" : (button.hovered ? "#303942" : "#242b33")
            }
            border.width: button.visualFocus ? 2 : 1
            border.color: button.visualFocus ? (button.emphasized ? "#102421" : view.textColor)
                          : button.emphasized && button.enabled ? color : view.borderColor
        }
    }

    component EdgeControls: ColumnLayout {
        id: edge
        required property bool lastEdge
        readonly property var frameIndex: lastEdge ? view.last : view.first

        Layout.fillWidth: true
        Layout.preferredWidth: 90
        spacing: 4

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 50
            color: "#101318"
            border.color: view.borderColor
            radius: 4

            PreviewItem {
                anchors.fill: parent
                anchors.margins: 2
                objectName: edge.lastEdge ? "sourceOutThumbnail" : "sourceInThumbnail"
                thumbnail: edge.lastEdge ? view.controller.sourceOutThumbnail : view.controller.sourceInThumbnail
            }
        }

        RangeLabel {
            font.weight: Font.DemiBold
            text: (edge.lastEdge ? "O" : "I") + " · "
                  + (edge.frameIndex < 0 ? "—" : (edge.frameIndex + 1).toString())
        }

        RangeLabel {
            color: view.mutedColor
            text: view.edgeSeconds(edge.lastEdge ? view.selection.outTimeUs : view.selection.inTimeUs)
        }

        RangeButton {
            objectName: edge.lastEdge ? "markSourceOut" : "markSourceIn"
            text: edge.lastEdge ? qsTr("Ustaw O") : qsTr("Ustaw I")
            enabled: view.controller.canMarkSourceFrame
            Accessible.name: edge.lastEdge ? qsTr("Ustaw koniec zakresu źródła")
                                           : qsTr("Ustaw początek zakresu źródła")
            Accessible.description: edge.lastEdge ? qsTr("Do tej klatki włącznie (O).") : qsTr("Od tej klatki (I).")
            onClicked: edge.lastEdge ? view.controller.markSourceOut() : view.controller.markSourceIn()
        }

        RangeButton {
            objectName: edge.lastEdge ? "goToSourceOut" : "goToSourceIn"
            text: edge.lastEdge ? qsTr("Idź do O") : qsTr("Idź do I")
            Accessible.name: edge.lastEdge ? qsTr("Przejdź do końca zakresu źródła")
                                           : qsTr("Przejdź do początku zakresu źródła")
            Accessible.description: Accessible.name
            enabled: edge.frameIndex >= 0
            onClicked: edge.lastEdge ? view.controller.goToSourceOut() : view.controller.goToSourceIn()
        }
    }

    ColumnLayout {
        id: fields
        width: view.availableWidth
        spacing: 4

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            EdgeControls { lastEdge: false }
            EdgeControls { lastEdge: true }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            RangeLabel {
                objectName: "sourceRangeSummary"
                Layout.minimumWidth: 0
                visible: view.selection.frameCount !== undefined
                text: qsTr("Klatki: %1 · %2").arg(view.selection.frameCount)
                      .arg(view.seconds(view.selection.durationUs, 6))
            }

            Item {
                Layout.fillWidth: true
                visible: view.selection.frameCount === undefined
            }

            RangeButton {
                objectName: "clearSourceRange"
                Layout.fillWidth: false
                text: qsTr("Wyczyść")
                enabled: view.controller.canPreview
                onClicked: view.controller.clearSourceRange()
            }
        }

        RangeButton {
            objectName: "appendSourceRange"
            text: qsTr("Dodaj zakres na oś")
            emphasized: true
            enabled: view.selection.valid === true && !view.reversed
            onClicked: view.controller.appendSourceRange()
        }

        RangeLabel {
            objectName: "sourceRangeMessage"
            visible: text.length > 0
            color: view.reversed || view.controller.appendWarning ? "#f7ca78" : view.mutedColor
            text: view.reversed ? view.selection.message
                  : view.controller.appendWarning
                    || (view.selection.message ?? qsTr("Wybierz nagranie wideo w bibliotece."))
        }
    }
}
