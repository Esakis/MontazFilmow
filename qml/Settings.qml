import QtQuick
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Basic.Popup {
    id: settings
    objectName: "cacheSettings"
    required property TimelineMedia media
    required property color textColor
    required property color surfaceColor
    required property color borderColor
    required property color accentColor

    anchors.centerIn: parent
    width: 400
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

    onAboutToShow: limit.value = Math.round(media.diskCacheLimitBytes / 1000000)
    onOpened: limit.forceActiveFocus()

    function applyLimit() {
        media.diskCacheLimitBytes = limit.value * 1000000
        close()
    }

    background: Rectangle {
        color: settings.surfaceColor
        border.color: settings.borderColor
        radius: 8
    }

    contentItem: ColumnLayout {
        spacing: 10

        Basic.Label {
            text: qsTr("Pamięć podręczna osi czasu")
            font.pixelSize: 18
            font.weight: Font.DemiBold
        }

        Basic.Label {
            Layout.fillWidth: true
            text: qsTr("Limit na dysku (MB). Wartość 0 wyłącza pamięć podręczną na dysku.")
            wrapMode: Text.WordWrap
        }

        Basic.SpinBox {
            id: limit
            objectName: "diskCacheLimitSpinBox"
            Layout.fillWidth: true
            Accessible.name: qsTr("Limit pamięci podręcznej osi czasu w megabajtach")
            from: 0
            to: 1000000
            editable: true
            focusPolicy: Qt.StrongFocus
            background: Rectangle {
                radius: 5
                color: "#242b33"
                border.color: limit.activeFocus ? settings.accentColor : settings.borderColor
            }
        }

        Basic.Label {
            objectName: "diskCacheStatus"
            Layout.fillWidth: true
            visible: settings.media.diskCacheWriteDisabled
            text: qsTr("Brak miejsca na dysku. Zapis pamięci podręcznej wstrzymano do ponownego uruchomienia edytora.")
            color: "#ffb9ab"
            wrapMode: Text.WordWrap
            Accessible.role: Accessible.AlertMessage
        }

        RowLayout {
            Layout.alignment: Qt.AlignRight
            Basic.Button {
                objectName: "cancelCacheSettingsButton"
                text: qsTr("Anuluj")
                onClicked: settings.close()
            }
            Basic.Button {
                objectName: "applyCacheSettingsButton"
                text: qsTr("Zastosuj")
                onClicked: settings.applyLimit()
                Keys.onReturnPressed: settings.applyLimit()
                Keys.onEnterPressed: settings.applyLimit()
            }
        }
    }
}
