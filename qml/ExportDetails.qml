import QtQuick
import QtQuick.Controls.Basic as Basic

FocusScope {
    id: view
    objectName: "exportDetails"
    required property string report
    required property color textColor
    required property color borderColor
    readonly property alias contentItem: reportFlick
    signal closeRequested()

    function resetPosition() {
        reportFlick.cancelFlick()
        reportText.deselect()
        reportText.cursorPosition = 0
        reportFlick.contentY = 0
    }

    function focusReport() {
        resetPosition()
        reportText.forceActiveFocus()
    }

    function isReportKey(event) {
        const modifiers = event.modifiers & ~Qt.KeypadModifier
        if (modifiers === Qt.ControlModifier)
            return event.key === Qt.Key_Home || event.key === Qt.Key_End
        return modifiers === Qt.NoModifier
            && (event.key === Qt.Key_Escape || event.key === Qt.Key_PageUp || event.key === Qt.Key_PageDown)
    }

    Rectangle {
        anchors.fill: parent
        radius: 5
        color: "#1d2128"
        border.width: reportText.activeFocus ? 2 : 1
        border.color: reportText.activeFocus ? view.textColor : view.borderColor
    }

    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onWheel: wheel => wheel.accepted = true
    }

    Flickable {
        id: reportFlick
        anchors.fill: parent
        anchors.margins: 3
        clip: true
        contentWidth: width
        contentHeight: reportText.height
        flickableDirection: Flickable.VerticalFlick
        boundsBehavior: Flickable.StopAtBounds
        readonly property real maximumY: Math.max(0, contentHeight - height)

        Basic.ScrollBar.vertical: Basic.ScrollBar {
            id: reportScrollBar
            z: 1
            width: 12
            padding: 2
            minimumSize: 0.12
            policy: reportFlick.maximumY > 0 ? Basic.ScrollBar.AlwaysOn : Basic.ScrollBar.AlwaysOff
            focusPolicy: Qt.NoFocus

            background: Rectangle {
                radius: 4
                color: "#242b33"
            }

            contentItem: Rectangle {
                radius: 4
                color: "#a8b2bf"
            }
        }

        Basic.TextArea {
            id: reportText
            objectName: "exportDetailsText"
            width: reportFlick.width
            height: contentHeight + topPadding + bottomPadding
            text: view.report
            readOnly: true
            selectByMouse: true
            activeFocusOnTab: true
            wrapMode: TextEdit.Wrap
            textFormat: TextEdit.PlainText
            font.family: "Segoe UI"
            font.pixelSize: 14
            leftPadding: 8
            rightPadding: reportScrollBar.width + 7
            topPadding: 4
            bottomPadding: 4
            color: view.textColor
            selectionColor: "#61d8c6"
            selectedTextColor: "#102421"
            background: null
            Accessible.name: qsTr("Pełne informacje o eksporcie")

            Keys.onShortcutOverride: event => {
                if (view.isReportKey(event))
                    event.accepted = true
            }

            Keys.onPressed: event => {
                if (!view.isReportKey(event))
                    return

                event.accepted = true
                if (event.key === Qt.Key_Escape) {
                    view.closeRequested()
                    return
                }

                reportFlick.cancelFlick()
                if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
                    const atEnd = event.key === Qt.Key_End
                    reportText.deselect()
                    reportText.cursorPosition = atEnd ? reportText.length : 0
                    reportFlick.contentY = atEnd ? reportFlick.maximumY : 0
                } else {
                    const page = Math.max(1, reportFlick.height - reportText.font.pixelSize * 2)
                    const offset = event.key === Qt.Key_PageDown ? page : -page
                    reportFlick.contentY = Math.max(0, Math.min(reportFlick.contentY + offset,
                                                                reportFlick.maximumY))
                }
            }
        }
    }
}
