import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Basic.Popup {
    id: dialog
    objectName: "recoveryDialog"
    required property DocumentController controller
    required property color surfaceColor
    required property color textColor
    required property color mutedColor
    required property color borderColor
    required property color accentColor

    parent: Controls.Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(640, parent ? parent.width - 40 : 640)
    padding: 20
    modal: true
    focus: true
    closePolicy: controller.recoveryBusy ? Basic.Popup.NoAutoClose : Basic.Popup.CloseOnEscape
    onOpened: copies.forceActiveFocus()
    onClosed: controller.postponeRecovery()

    Connections {
        target: dialog.controller
        function onRecoveryRequested() {
            copies.currentIndex = 0
            dialog.open()
        }
        function onRecoveryChanged() {
            if (dialog.visible && dialog.controller.recoveryCandidates.length === 0)
                dialog.close()
            else if (copies.count > 0 && (copies.currentIndex < 0 || copies.currentIndex >= copies.count))
                copies.currentIndex = 0
        }
    }

    background: Rectangle {
        color: dialog.surfaceColor
        border.color: dialog.borderColor
        radius: 8
    }

    component RecoveryButton: Basic.Button {
        id: button
        padding: 9
        focusPolicy: Qt.StrongFocus
        Keys.onReturnPressed: event => {
            if (!event.isAutoRepeat)
                button.clicked()
        }
        Keys.onEnterPressed: event => {
            if (!event.isAutoRepeat)
                button.clicked()
        }
        contentItem: Controls.Label {
            text: button.text
            horizontalAlignment: Text.AlignHCenter
            color: button.enabled ? dialog.textColor : dialog.mutedColor
        }
        background: Rectangle {
            radius: 4
            color: button.down || button.hovered ? "#273a40" : "#202a32"
            border.color: button.activeFocus ? dialog.accentColor : dialog.borderColor
            border.width: button.activeFocus ? 2 : 1
        }
    }

    contentItem: ColumnLayout {
        spacing: 12

        Controls.Label {
            Layout.fillWidth: true
            text: qsTr("Odzyskaj projekt")
            color: dialog.textColor
            font.pixelSize: 18
            font.weight: Font.DemiBold
        }

        Controls.Label {
            Layout.fillWidth: true
            text: qsTr("Wybierz kopię z niezapisanymi zmianami. Możesz ją odtworzyć, usunąć albo zachować na później.")
            color: dialog.mutedColor
            wrapMode: Text.WordWrap
        }

        ListView {
            id: copies
            objectName: "recoveryList"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(72, Math.min(240, contentHeight))
            Accessible.name: qsTr("Kopie odzyskiwania")
            activeFocusOnTab: true
            keyNavigationEnabled: true
            clip: true
            model: dialog.controller.recoveryCandidates
            Controls.ScrollBar.vertical: Controls.ScrollBar {}

            delegate: Basic.ItemDelegate {
                id: row
                required property var modelData
                required property int index
                width: copies.width - 14
                height: 72
                highlighted: ListView.isCurrentItem
                focusPolicy: Qt.NoFocus
                enabled: !dialog.controller.recoveryBusy
                text: modelData.name
                Accessible.name: modelData.originalPath || text
                readonly property string dateText: Qt.formatDateTime(modelData.savedAt, "dd.MM.yyyy, HH:mm:ss")
                Accessible.description: dateText
                onClicked: {
                    copies.currentIndex = index
                    copies.forceActiveFocus()
                }
                background: Rectangle {
                    color: row.highlighted || row.hovered ? "#273a40" : dialog.surfaceColor
                    border.color: row.highlighted && copies.activeFocus ? dialog.accentColor : dialog.borderColor
                    border.width: row.highlighted && copies.activeFocus ? 2 : 1
                    radius: 4
                }
                contentItem: Column {
                    spacing: 2
                    Controls.Label {
                        width: parent.width
                        color: dialog.textColor
                        text: row.text
                        elide: Text.ElideRight
                    }
                    Controls.Label {
                        width: parent.width
                        color: dialog.mutedColor
                        text: row.modelData.originalPath || qsTr("Projekt bez zapisu ręcznego")
                        elide: Text.ElideMiddle
                    }
                    Controls.Label {
                        width: parent.width
                        color: dialog.mutedColor
                        text: row.dateText
                    }
                }
            }
        }

        Controls.Label {
            Layout.fillWidth: true
            visible: text.length > 0
            text: dialog.controller.recoveryError
            color: "#ffb9ab"
            wrapMode: Text.Wrap
            Accessible.role: Accessible.AlertMessage
        }

        RowLayout {
            Layout.alignment: Qt.AlignRight
            spacing: 8
            RecoveryButton {
                objectName: "recoveryRestoreButton"
                text: qsTr("Odzyskaj")
                enabled: !!copies.currentItem && !dialog.controller.recoveryBusy
                onClicked: dialog.controller.restoreRecovery(copies.currentItem.modelData.projectId)
            }
            RecoveryButton {
                objectName: "recoveryDiscardButton"
                text: qsTr("Odrzuć kopię")
                enabled: !!copies.currentItem && !dialog.controller.recoveryBusy
                onClicked: dialog.controller.discardRecovery(copies.currentItem.modelData.projectId)
            }
            RecoveryButton {
                objectName: "recoveryLaterButton"
                text: qsTr("Później")
                enabled: !dialog.controller.recoveryBusy
                onClicked: dialog.close()
            }
        }
    }
}
