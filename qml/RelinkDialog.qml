import QtQuick
import QtQuick.Dialogs
import Montaz

FileDialog {
    id: dialog
    objectName: "relinkDialog"
    required property EditorController controller
    property bool actionEnabled: true
    property string sourceId: ""

    title: qsTr("Wskaż plik źródła")
    fileMode: FileDialog.OpenFile
    acceptLabel: qsTr("Sprawdź plik")
    rejectLabel: qsTr("Anuluj")
    nameFilters: [qsTr("Wszystkie pliki (*)")]

    function choose(id) {
        if (actionEnabled && controller.canRelinkSource(id)) {
            sourceId = id
            open()
        }
    }

    onAccepted: {
        const id = sourceId
        sourceId = ""
        if (actionEnabled && id.length > 0)
            controller.relinkSource(id, selectedFile)
    }
    onRejected: sourceId = ""

    Connections {
        target: dialog.controller
        function onProjectChanged() {
            if (dialog.visible) {
                dialog.sourceId = ""
                dialog.close()
            }
        }
    }
}
