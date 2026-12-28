import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Templates as Templates
import Montaz

Item {
    id: library
    objectName: "library"

    required property EditorController controller
    required property color textColor
    required property color mutedColor
    required property color accentColor
    required property color borderColor
    property Item transportKeys
    property bool relinkEnabled: true
    property bool videoLayerEditsEnabled: true
    readonly property bool shortcutOverlayOpen: importDialog.visible || relinkDialog.visible
        || addLayerMenu.visible || proxyMenu.visible
    readonly property bool previewModeBlocked: shortcutOverlayOpen || sourceList.dragging || dropArea.containsDrag

    function addToVideoLayer(layer) {
        const timeUs = Math.max(0, controller.cursorTimeUs)
        controller.showFilm()
        controller.addVideoLayerClip(controller.selectedSourceId, layer, timeUs)
    }
    readonly property color errorColor: "#ffb5ad"
    property string lastVideoClickId: ""
    property double lastVideoClickTime: 0
    property point lastVideoClickPosition
    property int dragModifiers: Qt.NoModifier
    readonly property bool hasSelectedAudio: {
        const source = controller.selectedSourceId
        // Ponownie przelicz po zakończeniu sprawdzania dostępności pliku.
        return !controller.checkingSources && !controller.relinking
            && controller.canAddAudioSource(source)
    }
    readonly property bool canAddAudio: hasSelectedAudio && !controller.moveActive
                                        && !controller.trimActive

    signal sourceMoveUpdated(point scenePosition)
    signal sourceMoveReleased(point scenePosition)

    function durationLabel(durationUs) {
        if (durationUs <= 0)
            return qsTr("Czas nieznany")
        const totalMs = Math.floor(durationUs / 1000)
        const hours = Math.floor(totalMs / 3600000)
        const minutes = Math.floor(totalMs / 60000) % 60
        const seconds = Math.floor(totalMs / 1000) % 60
        const milliseconds = totalMs % 1000
        const clock = String(minutes).padStart(2, "0") + ":" + String(seconds).padStart(2, "0")
        return (hours > 0 ? hours + ":" : "") + clock
                + (milliseconds > 0 ? "," + String(milliseconds).padStart(3, "0") : "")
    }

    function canDrop(event) {
        return event.hasUrls && (event.supportedActions & Qt.CopyAction) !== 0
                && controller.canImportUrls(event.urls)
    }

    component LibraryText: Text {
        color: library.textColor
        font.family: "Segoe UI"
        font.pixelSize: 13
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
    }

    component AddAudioButton: Templates.Button {
        id: button
        required property int track
        Layout.fillWidth: true
        implicitHeight: 28
        hoverEnabled: true
        focusPolicy: Qt.StrongFocus
        Accessible.name: text
        Accessible.description: qsTr("Dodaje dźwięk z zaznaczonego nagrania w pozycji kursora filmu.")
        enabled: library.canAddAudio
        onClicked: {
            library.controller.showFilm()
            library.controller.addAudioSource(library.controller.selectedSourceId, track,
                                              Math.max(0, library.controller.cursorTimeUs))
        }
        Keys.onShortcutOverride: event => {
            if (event.key === Qt.Key_Space)
                event.accepted = true
        }
        Keys.onReturnPressed: clicked()
        Keys.onEnterPressed: clicked()

        contentItem: LibraryText {
            text: button.text
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.NoWrap
            color: button.enabled ? library.textColor : library.mutedColor
        }

        background: Rectangle {
            radius: 5
            color: button.down ? "#293e3e" : button.hovered ? "#303942" : "#242b33"
            border.width: button.visualFocus ? 2 : 1
            border.color: button.visualFocus ? library.textColor : library.borderColor
        }
    }

    FileDialog {
        id: importDialog
        objectName: "importDialog"
        title: qsTr("Wybierz multimedia do importu")
        fileMode: FileDialog.OpenFiles
        acceptLabel: qsTr("Importuj")
        rejectLabel: qsTr("Anuluj")
        nameFilters: [
            qsTr("Obraz i dźwięk (*.jpg *.jpeg *.png *.mp4 *.mov *.m4a *.mkv *.webm *.avi *.mpg *.mpeg *.ts *.m2ts *.3gp *.3g2 *.wav *.mp3 *.aac *.flac *.ogg)"),
            qsTr("Wszystkie pliki (*)")
        ]
        onAccepted: library.controller.importUrls(selectedFiles)
    }

    RelinkDialog {
        id: relinkDialog
        controller: library.controller
        actionEnabled: library.relinkEnabled
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 8

        RowLayout {
            id: libraryActions
            Layout.fillWidth: true
            spacing: 8

            TextMetrics {
                id: fullAppendLabel
                font: appendLabel.font
                text: qsTr("Dodaj na koniec")
            }

            Templates.Button {
                id: importButton
                objectName: "importButton"
                Layout.fillWidth: true
                implicitWidth: contentItem.implicitWidth + 8
                Layout.minimumWidth: implicitWidth
                implicitHeight: 34
                text: qsTr("Importuj")
                hoverEnabled: true
                focusPolicy: Qt.StrongFocus
                Accessible.name: qsTr("Importuj pliki do biblioteki")
                Keys.onShortcutOverride: event => {
                    if (visualFocus && event.key === Qt.Key_Space)
                        event.accepted = true
                }
                onClicked: importDialog.open()

                contentItem: LibraryText {
                    text: importButton.text
                    wrapMode: Text.NoWrap
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    color: "#102421"
                    font.weight: Font.DemiBold
                }

                background: Rectangle {
                    radius: 5
                    color: importButton.down ? "#4cb8a9"
                                            : (importButton.hovered ? "#84e5d7" : library.accentColor)
                    border.width: importButton.visualFocus ? 2 : 0
                    border.color: library.textColor
                }
            }

            Item {
                Layout.fillWidth: true
                Layout.minimumWidth: implicitWidth
                implicitWidth: appendButton.implicitWidth
                implicitHeight: appendButton.implicitHeight

                Templates.Button {
                    id: appendButton
                    objectName: "appendButton"
                    anchors.fill: parent
                    leftPadding: 4
                    rightPadding: 4
                    implicitWidth: contentItem.implicitWidth + leftPadding + rightPadding
                    implicitHeight: 34
                    text: library.width >= importButton.implicitWidth + Math.ceil(fullAppendLabel.advanceWidth)
                        + leftPadding + rightPadding + addLayerButton.implicitWidth + 2 * libraryActions.spacing
                        ? fullAppendLabel.text : qsTr("Na koniec")
                    Accessible.name: fullAppendLabel.text
                    Accessible.description: qsTr("Dołącz całe nagranie na końcu obrazu.")
                    enabled: library.controller.canAppendSelectedSource && !library.controller.moveActive
                             && !library.controller.relinking
                    hoverEnabled: true
                    focusPolicy: Qt.StrongFocus
                    Keys.onShortcutOverride: event => {
                        if (visualFocus && event.key === Qt.Key_Space)
                            event.accepted = true
                    }
                    onClicked: library.controller.appendSelectedSource()

                    contentItem: LibraryText {
                        id: appendLabel
                        text: appendButton.text
                        wrapMode: Text.NoWrap
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        color: appendButton.enabled ? library.textColor : library.mutedColor
                        font.weight: Font.DemiBold
                    }

                    background: Rectangle {
                        radius: 5
                        color: appendButton.down ? "#2a4946"
                                                 : (appendButton.hovered ? "#293e3e" : "#242b33")
                        border.width: appendButton.visualFocus ? 2 : 1
                        border.color: appendButton.visualFocus ? library.textColor
                                      : (appendButton.enabled ? library.accentColor : library.borderColor)
                    }
                }

                HoverHandler { id: appendHover }
                Controls.ToolTip {
                    visible: appendHover.hovered || appendButton.visualFocus
                    delay: 500
                    text: appendButton.enabled ? appendButton.Accessible.description
                                               : qsTr("Zaznacz w bibliotece nagranie z obrazem.")
                }
            }
            Basic.Button {
                id: addLayerButton
                objectName: "addVideoLayerButton"
                implicitWidth: contentItem.implicitWidth + 8
                implicitHeight: 34
                padding: 4
                text: qsTr("V2/V3 ▾")
                hoverEnabled: true
                focusPolicy: Qt.StrongFocus
                Accessible.name: qsTr("Dodaj obraz na V2 lub V3")
                Accessible.description: qsTr("Otwiera menu wyboru warstwy obrazu w pozycji kursora filmu.")
                Basic.ToolTip.visible: !addLayerMenu.visible && (hovered || visualFocus)
                Basic.ToolTip.delay: 500
                Basic.ToolTip.text: Accessible.description
                enabled: library.videoLayerEditsEnabled && appendButton.enabled && !library.controller.trimActive
                onClicked: addLayerMenu.open()
                Keys.onShortcutOverride: event => {
                    if (visualFocus && event.key === Qt.Key_Space)
                        event.accepted = true
                }
                Keys.onReturnPressed: addLayerMenu.open()
                Keys.onEnterPressed: addLayerMenu.open()

                contentItem: LibraryText {
                    text: addLayerButton.text
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    wrapMode: Text.NoWrap
                    color: addLayerButton.enabled ? library.textColor : library.mutedColor
                    font.weight: Font.DemiBold
                }

                background: Rectangle {
                    radius: 5
                    color: addLayerButton.down ? "#293e3e" : addLayerButton.hovered ? "#303942" : "#242b33"
                    border.width: addLayerButton.visualFocus ? 2 : 1
                    border.color: addLayerButton.visualFocus ? library.textColor : library.borderColor
                }

                Basic.Menu {
                    id: addLayerMenu
                    popupType: Basic.Popup.Item
                    focus: true
                    x: addLayerButton.width - width
                    y: addLayerButton.height
                    width: Math.min(240, library.width)
                    padding: 4
                    palette.window: "#1d2128"
                    palette.base: "#242b33"
                    palette.windowText: library.textColor
                    palette.text: library.textColor
                    palette.highlight: "#2a4946"
                    palette.highlightedText: library.textColor

                    background: Rectangle {
                        radius: 5
                        color: addLayerMenu.palette.window
                        border.color: library.borderColor
                    }

                    Basic.MenuItem {
                        objectName: "addVideoLayer2"
                        text: qsTr("V2 w pozycji kursora")
                        onTriggered: library.addToVideoLayer(2)
                    }
                    Basic.MenuItem {
                        objectName: "addVideoLayer3"
                        text: qsTr("V3 w pozycji kursora")
                        onTriggered: library.addToVideoLayer(3)
                    }
                }
            }
        }

        LibraryText {
            objectName: "importProgress"
            Layout.fillWidth: true
            visible: library.controller.importing
            color: library.accentColor
            text: qsTr("Sprawdzanie plików: %1 z %2")
                         .arg(library.controller.importCompleted).arg(library.controller.importTotal)
        }

        LibraryText {
            Layout.fillWidth: true
            visible: text.length > 0
            color: library.errorColor
            text: library.controller.importNotice
        }

        LibraryText {
            objectName: "appendError"
            Layout.fillWidth: true
            visible: text.length > 0
            color: library.errorColor
            wrapMode: Text.Wrap
            text: library.controller.appendError
        }

        LibraryText {
            objectName: "relinkStatus"
            Layout.fillWidth: true
            visible: library.controller.relinking || library.controller.checkingSources
            color: library.accentColor
            text: library.controller.relinking ? qsTr("Sprawdzanie wskazanego pliku…")
                                              : qsTr("Sprawdzanie źródeł projektu…")
        }

        LibraryText {
            id: relinkNotice
            objectName: "relinkError"
            Layout.fillWidth: true
            visible: text.length > 0
            color: library.errorColor
            text: library.controller.relinkError
            maximumLineCount: 4
            elide: Text.ElideRight
            HoverHandler { id: relinkErrorHover }
            Controls.ToolTip.visible: relinkErrorHover.hovered
            Controls.ToolTip.text: relinkNotice.text
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            LibraryText {
                anchors.centerIn: parent
                width: Math.max(0, parent.width - 16)
                visible: sourceList.count === 0
                color: library.mutedColor
                horizontalAlignment: Text.AlignHCenter
                text: qsTr("Upuść tutaj pliki z nagraniami lub wybierz Importuj.")
            }

            ListView {
                id: sourceList
                objectName: "sourceList"
                anchors.fill: parent
                clip: true
                spacing: 6
                boundsBehavior: Flickable.StopAtBounds
                model: library.controller.sourceModel

                Basic.ScrollBar.vertical: Basic.ScrollBar {
                    width: 10
                    padding: 2
                    policy: Basic.ScrollBar.AsNeeded
                    visible: size < 1
                    minimumSize: 0.1
                    background: Rectangle {
                        color: "#20242b"
                        radius: 5
                    }
                    contentItem: Rectangle {
                        implicitWidth: 6
                        implicitHeight: 18
                        radius: 3
                        color: "#596776"
                    }
                }

                delegate: Rectangle {
                    id: sourceRow
                    objectName: "sourceRow"

                    required property int index
                    required property string sourceId
                    required property string name
                    required property string path
                    required property real durationUs
                    required property bool isStill
                    required property int videoWidth
                    required property int videoHeight
                    required property bool hasVideo
                    required property bool hasAudio
                    required property int status
                    required property string error
                    required property string warning
                    required property int availability
                    readonly property bool unavailable: availability === SourceModel.Missing
                                                       || availability === SourceModel.Unreadable

                    readonly property bool selected: status === SourceModel.Ready
                        && sourceId === library.controller.selectedSourceId
                    readonly property bool selectedSourceHasRelinkError: selected && unavailable
                        && library.controller.relinkError.length > 0
                    readonly property string metadata: {
                        if (status === SourceModel.Pending)
                            return qsTr("Oczekuje na odczyt…")
                        if (status === SourceModel.Failed)
                            return ""
                        let format = qsTr("Dźwięk")
                        if (hasVideo) {
                            format = videoWidth > 0 && videoHeight > 0
                                    ? qsTr("%1 × %2").arg(videoWidth).arg(videoHeight)
                                    : qsTr("Obraz · nieznana rozdzielczość")
                        }
                        return (isStill ? qsTr("Zdjęcie") : library.durationLabel(durationUs)) + "  ·  " + format
                    }

                    width: Math.max(0, sourceList.width - 14)
                    height: rowText.implicitHeight + 16
                    radius: 5
                    color: selected ? "#253f3e"
                                    : (status === SourceModel.Failed || unavailable ? "#312529" : "#232a32")
                    border.color: selected ? library.accentColor
                                  : (activeFocus ? library.textColor
                                                 : (status === SourceModel.Failed ? "#765053" : library.borderColor))
                    activeFocusOnTab: status === SourceModel.Ready
                    function revealRelinkRow() {
                        if (unavailable && (selectedSourceHasRelinkError || relinkButton.activeFocus))
                            sourceList.positionViewAtIndex(index, ListView.Contain)
                    }
                    onSelectedSourceHasRelinkErrorChanged: {
                        if (selectedSourceHasRelinkError)
                            Qt.callLater(revealRelinkRow)
                    }
                    Keys.forwardTo: library.transportKeys && !importDialog.visible
                                    ? [library.transportKeys] : []
                    Keys.onSpacePressed: event => {
                        if (!importDialog.visible && !library.controller.canPreview)
                            library.controller.selectSource(sourceId)
                        else
                            event.accepted = false
                    }
                    Keys.onReturnPressed: {
                        library.controller.selectSource(sourceId)
                        if (unavailable)
                            relinkDialog.choose(sourceId)
                    }

                    ColumnLayout {
                        id: rowText
                        anchors.top: parent.top
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.margins: 8
                        spacing: 4

                        LibraryText {
                            Layout.fillWidth: true
                            text: sourceRow.name
                            font.weight: Font.DemiBold
                            maximumLineCount: 2
                            elide: Text.ElideRight
                        }

                        LibraryText {
                            Layout.fillWidth: true
                            visible: text.length > 0
                            color: library.mutedColor
                            text: sourceRow.metadata
                        }

                        LibraryText {
                            objectName: "sourceError"
                            Layout.fillWidth: true
                            visible: text.length > 0
                            color: library.errorColor
                            text: sourceRow.status === SourceModel.Failed
                                  ? qsTr("Nie udało się otworzyć pliku. Sprawdź go lub wybierz inną kopię.")
                                  : ""
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            visible: sourceRow.unavailable
                            spacing: 8

                            LibraryText {
                                objectName: "sourceMissing"
                                Layout.fillWidth: true
                                color: library.errorColor
                                text: sourceRow.availability === SourceModel.Missing ? qsTr("Brak pliku")
                                                                                     : qsTr("Plik niedostępny")
                            }

                            Templates.Button {
                                id: relinkButton
                                objectName: "relinkButton"
                                enabled: library.relinkEnabled && !library.controller.relinking
                                         && !library.controller.importing && !library.controller.moveActive
                                         && !library.controller.trimActive
                                text: qsTr("Wskaż plik")
                                implicitWidth: contentItem.implicitWidth + 18
                                implicitHeight: 30
                                hoverEnabled: true
                                focusPolicy: Qt.StrongFocus
                                Accessible.name: text
                                onActiveFocusChanged: {
                                    if (activeFocus)
                                        Qt.callLater(sourceRow.revealRelinkRow)
                                }
                                Keys.onShortcutOverride: event => {
                                    if (event.key === Qt.Key_Space)
                                        event.accepted = true
                                }
                                onClicked: {
                                    sourceRow.forceActiveFocus(Qt.OtherFocusReason)
                                    library.controller.selectSource(sourceRow.sourceId)
                                    relinkDialog.choose(sourceRow.sourceId)
                                }
                                contentItem: LibraryText {
                                    text: relinkButton.text
                                    color: relinkButton.enabled ? library.textColor : library.mutedColor
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                    wrapMode: Text.NoWrap
                                }
                                background: Rectangle {
                                    radius: 5
                                    color: relinkButton.down ? "#2a4946" : relinkButton.hovered ? "#293e3e" : "#242b33"
                                    border.color: relinkButton.visualFocus ? library.textColor : library.borderColor
                                    border.width: relinkButton.visualFocus ? 2 : 1
                                }
                            }
                        }

                        LibraryText {
                            Layout.fillWidth: true
                            visible: text.length > 0
                            color: "#f4d395"
                            maximumLineCount: 2
                            elide: Text.ElideRight
                            text: sourceRow.warning
                        }
                    }

                    TapHandler {
                        id: sourceTap
                        enabled: sourceRow.status === SourceModel.Ready
                        acceptedDevices: sourceDrag.enabled ? PointerDevice.AllDevices & ~PointerDevice.Mouse
                                                            : PointerDevice.AllDevices
                        onTapped: {
                            library.lastVideoClickId = ""
                            sourceRow.forceActiveFocus(Qt.MouseFocusReason)
                            library.controller.selectSource(sourceRow.sourceId)
                        }
                        onDoubleTapped: {
                            if (!sourceRow.unavailable && sourceRow.hasVideo)
                                library.controller.openSource(sourceRow.sourceId)
                        }
                    }

                    MouseArea {
                        id: sourceDrag
                        objectName: "sourceDragHandler"
                        anchors.fill: parent
                        enabled: sourceRow.status === SourceModel.Ready && (sourceRow.hasVideo || sourceRow.hasAudio)
                                 && !sourceRow.unavailable && !library.controller.trimActive
                        acceptedButtons: Qt.LeftButton
                        scrollGestureEnabled: false
                        cursorShape: ownsMove && library.controller.moveActive
                                     ? Qt.ClosedHandCursor : Qt.ArrowCursor
                        property point pressPosition
                        property bool crossedThreshold: false
                        property bool ownsMove: false

                        onPressed: mouse => {
                            // Leave synthesized touch presses available to the list and the tap handler.
                            if (mouse.source !== Qt.MouseEventNotSynthesized) {
                                mouse.accepted = false
                                return
                            }
                            // Keep the grab before a vertical move can start flicking the list.
                            preventStealing = true
                            pressPosition = mapToItem(null, mouse.x, mouse.y)
                            crossedThreshold = false
                        }
                        onPositionChanged: mouse => {
                            if (!pressed)
                                return
                            const point = mapToItem(null, mouse.x, mouse.y)
                            const distance = Math.max(Math.abs(point.x - pressPosition.x),
                                                      Math.abs(point.y - pressPosition.y))
                            if (!crossedThreshold && distance > sourceTap.dragThreshold) {
                                crossedThreshold = true
                                library.lastVideoClickId = ""
                                ownsMove = sourceRow.hasVideo ? library.controller.beginMove(sourceRow.sourceId, true)
                                    : library.controller.beginAudioDrop(sourceRow.sourceId, ClipModel.Music)
                                if (ownsMove)
                                    sourceRow.forceActiveFocus(Qt.MouseFocusReason)
                            }
                            if (ownsMove && library.controller.moveActive) {
                                library.dragModifiers = mouse.modifiers
                                library.sourceMoveUpdated(point)
                            }
                        }
                        onReleased: mouse => {
                            const finishMove = ownsMove && library.controller.moveActive
                            ownsMove = false
                            preventStealing = false
                            if (finishMove) {
                                library.dragModifiers = mouse.modifiers
                                library.sourceMoveReleased(mapToItem(null, mouse.x, mouse.y))
                            }
                        }
                        onCanceled: {
                            library.lastVideoClickId = ""
                            if (ownsMove && library.controller.moveActive)
                                library.controller.cancelMove()
                            ownsMove = false
                            preventStealing = false
                        }
                        onClicked: mouse => {
                            if (crossedThreshold || mouse.source !== Qt.MouseEventNotSynthesized)
                                return

                            // Count completed clicks here for both native and separate click events.
                            const now = Date.now()
                            const elapsed = now - library.lastVideoClickTime
                            const previous = library.lastVideoClickPosition
                            const distance = Math.max(Math.abs(pressPosition.x - previous.x),
                                                      Math.abs(pressPosition.y - previous.y))
                            const doubleClick = library.lastVideoClickId === sourceRow.sourceId
                                && elapsed >= 0
                                && elapsed <= Application.styleHints.mouseDoubleClickInterval
                                && distance <= Application.styleHints.mouseDoubleClickDistance

                            sourceRow.forceActiveFocus(Qt.MouseFocusReason)
                            if (doubleClick && sourceRow.hasVideo) {
                                library.lastVideoClickId = ""
                                library.controller.openSource(sourceRow.sourceId)
                            } else {
                                library.lastVideoClickId = sourceRow.sourceId
                                library.lastVideoClickTime = now
                                library.lastVideoClickPosition = pressPosition
                                library.controller.selectSource(sourceRow.sourceId)
                            }
                        }
                    }

                    HoverHandler { id: rowHover }

                    Controls.ToolTip {
                        id: descriptionTip
                        visible: rowHover.hovered && !dropArea.containsDrag && !library.controller.moveActive
                        delay: 500
                        width: 360
                        padding: 10
                        text: [sourceRow.name, sourceRow.path, sourceRow.metadata,
                               sourceRow.error, sourceRow.warning].filter(line => line.length > 0).join("\n")
                        contentItem: LibraryText { text: descriptionTip.text }
                        background: Rectangle {
                            color: "#14171c"
                            border.color: library.borderColor
                            radius: 5
                        }
                    }
                }
            }
        }
        Templates.Button {
            id: proxyButton
            objectName: "proxyMenuButton"
            Layout.fillWidth: true
            implicitHeight: 28
            visible: library.controller.proxyState !== EditorController.ProxyUnavailable
            focusPolicy: Qt.StrongFocus
            hoverEnabled: true
            Accessible.name: text
            Accessible.description: library.controller.proxyError
            text: {
                const state = library.controller.proxyState
                if (state === EditorController.ProxyChecking)
                    return qsTr("Sprawdzanie kopii…")
                if (state === EditorController.ProxyBuilding) {
                    const done = library.controller.proxyCompleted
                    const total = library.controller.proxyTotal
                    return total > 0 ? qsTr("Kopia robocza · %1%").arg(Math.floor(100 * done / total))
                                     : qsTr("Kopia robocza · %1 kl.").arg(done)
                }
                if (state === EditorController.ProxyReady) {
                    switch (library.controller.proxyChoice) {
                    case EditorController.PreferProxy: return qsTr("Podgląd · kopia robocza")
                    case EditorController.PreferOriginal: return qsTr("Podgląd · oryginał")
                    default: return qsTr("Kopia robocza · Auto")
                    }
                }
                return qsTr("Kopia robocza")
            }
            onClicked: proxyMenu.open()
            Keys.onShortcutOverride: event => {
                if (event.key === Qt.Key_Space)
                    event.accepted = true
            }
            Keys.onReturnPressed: clicked()
            Keys.onEnterPressed: clicked()

            contentItem: LibraryText {
                objectName: "proxyStatus"
                text: proxyButton.text
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                wrapMode: Text.NoWrap
                elide: Text.ElideRight
                color: library.controller.proxyError.length > 0 ? library.errorColor : library.textColor
            }
            background: Rectangle {
                radius: 5
                color: proxyButton.down ? "#293e3e" : proxyButton.hovered ? "#303942" : "#242b33"
                border.width: proxyButton.visualFocus ? 2 : 1
                border.color: proxyButton.visualFocus ? library.textColor : library.borderColor
            }

            Controls.ToolTip.visible: proxyButton.hovered && library.controller.proxyError.length > 0
            Controls.ToolTip.text: library.controller.proxyError
            Controls.ToolTip.delay: 400

            Basic.Menu {
                id: proxyMenu
                objectName: "proxyMenu"
                y: -height
                width: Math.max(proxyButton.width, 190)
                palette.window: "#242b33"
                palette.base: "#242b33"
                palette.windowText: library.textColor
                palette.text: library.textColor
                palette.highlight: "#2a4946"
                palette.highlightedText: library.textColor

                Basic.MenuItem {
                    objectName: "createProxyButton"
                    text: qsTr("Utwórz kopię roboczą")
                    enabled: library.controller.proxyState === EditorController.ProxyMissing
                          || library.controller.proxyState === EditorController.ProxyFailed
                    onTriggered: library.controller.createProxy()
                }
                Basic.MenuItem {
                    objectName: "cancelProxyButton"
                    text: qsTr("Anuluj tworzenie kopii")
                    enabled: library.controller.proxyState === EditorController.ProxyBuilding
                    onTriggered: library.controller.cancelProxy()
                }
                Basic.MenuItem {
                    objectName: "useProxyButton"
                    text: qsTr("Używaj kopii w odtwarzaniu")
                    enabled: library.controller.proxyState === EditorController.ProxyReady
                    checkable: true
                    checked: library.controller.proxyChoice === EditorController.PreferProxy
                    onTriggered: library.controller.useProxy()
                }
                Basic.MenuItem {
                    objectName: "useOriginalButton"
                    text: qsTr("Używaj oryginału")
                    checkable: true
                    checked: library.controller.proxyChoice === EditorController.PreferOriginal
                    onTriggered: library.controller.useOriginal()
                }
                Basic.MenuItem {
                    objectName: "useAutomaticProxyButton"
                    text: qsTr("Wybieraj automatycznie")
                    checkable: true
                    checked: library.controller.proxyChoice === EditorController.PreferAutomatic
                    onTriggered: library.controller.useAutomaticProxy()
                }
            }
        }

        // Keep the list's top edge in place when the first click selects an audio source.
        RowLayout {
            Layout.fillWidth: true
            visible: library.hasSelectedAudio
            AddAudioButton {
                objectName: "addMusicButton"
                track: ClipModel.Music
                text: qsTr("Dodaj muzykę")
            }
            AddAudioButton {
                objectName: "addVoiceButton"
                track: ClipModel.Voice
                text: qsTr("Dodaj lektora")
            }
        }
    }

    DropArea {
        id: dropArea
        objectName: "libraryDropArea"
        anchors.fill: parent
        onEntered: drag => drag.accepted = library.canDrop(drag)
        onDropped: drop => {
            if (library.canDrop(drop)) {
                library.controller.importUrls(drop.urls)
                drop.accept(Qt.CopyAction)
            }
        }
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: -5
        visible: dropArea.containsDrag
        color: "transparent"
        border.color: library.accentColor
        border.width: 2
        radius: 7
    }
}
