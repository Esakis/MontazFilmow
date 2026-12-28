import QtQuick
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import QtQuick.Window
import Montaz

Item {
    id: player
    objectName: "player"

    required property EditorController controller
    required property color textColor
    required property color mutedColor
    required property color borderColor
    required property color accentColor
    property Item transportKeys
    property Item fullscreenHost
    readonly property bool gpuDialogOpen: gpuDialog.visible
    readonly property bool shortcutOverlayOpen: gpuDialogOpen || qualitySelector.popup.visible
    readonly property bool previewModeBlocked: shortcutOverlayOpen || viewport.dragging
    property bool nativeZoom: false
    readonly property bool sourceView: controller.previewMode === EditorController.Source
    readonly property bool hasFrame: preview.imageWidth > 0
    readonly property bool compact: width < 470
    readonly property int controlHeight: 34
    readonly property real displayScale: Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
    readonly property real nativeWidth: preview.imageWidth / displayScale
    readonly property real nativeHeight: preview.imageHeight / displayScale

    component PlayerText: Text {
        color: player.mutedColor
        font.family: "Segoe UI"
        font.pixelSize: 13
        textFormat: Text.PlainText
    }

    component TransportButton: Basic.Button {
        id: button
        property bool selected: false
        property bool alwaysHandleSpace: false

        focusPolicy: Qt.StrongFocus
        hoverEnabled: true
        padding: 8
        Accessible.name: text
        Basic.ToolTip.visible: (hovered || visualFocus) && Accessible.description.length > 0
        Basic.ToolTip.delay: 450
        Basic.ToolTip.text: Accessible.description
        Keys.onShortcutOverride: event => {
            if ((visualFocus || alwaysHandleSpace) && event.key === Qt.Key_Space)
                event.accepted = true
        }

        contentItem: PlayerText {
            text: button.text
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            color: button.enabled ? player.textColor : player.mutedColor
        }

        background: Rectangle {
            implicitHeight: player.controlHeight
            radius: 5
            color: !button.enabled ? "#242b33" : button.down || button.selected ? "#2a4946"
                   : button.hovered ? "#293e3e" : "#242b33"
            border.width: button.visualFocus ? 2 : 1
            border.color: button.visualFocus ? player.textColor
                          : button.selected && button.enabled ? player.accentColor : player.borderColor
        }
    }

    component PreviewTab: Basic.TabButton {
        id: tab

        hoverEnabled: true
        padding: 8
        Accessible.name: text
        Keys.onShortcutOverride: event => {
            if (visualFocus && event.key === Qt.Key_Space)
                event.accepted = true
        }

        contentItem: PlayerText {
            text: tab.text
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            color: tab.checked ? "#102421" : player.textColor
        }

        background: Rectangle {
            implicitHeight: player.controlHeight
            radius: 5
            color: tab.checked ? player.accentColor
                   : tab.down ? "#293e3e" : (tab.hovered ? "#303942" : "#242b33")
            border.width: tab.visualFocus ? 2 : 1
            border.color: tab.visualFocus ? (tab.checked ? "#102421" : player.textColor)
                          : tab.checked ? player.accentColor : player.borderColor
        }
    }

    component PreviewScrollBar: Basic.ScrollBar {
        id: bar

        contentItem: Rectangle {
            radius: 3
            color: bar.pressed ? player.accentColor : player.mutedColor
        }
    }

    Basic.Dialog {
        id: gpuDialog
        objectName: "previewGpuDialog"
        parent: Basic.Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(540, parent.width - 32)
        height: Math.min(440, parent.height - 32)
        modal: true
        focus: true
        title: qsTr("Diagnostyka podglądu")
        palette.window: "#1d2128"
        palette.windowText: player.textColor

        onOpened: forceCpuButton.forceActiveFocus()
        onClosed: gpuButton.forceActiveFocus()

        background: Rectangle {
            color: "#1d2128"
            border.color: player.borderColor
            radius: 5
        }

        contentItem: ColumnLayout {
            spacing: 8

            TransportButton {
                id: forceCpuButton
                objectName: "previewForceCpu"
                checkable: true
                checked: preview.forceCpu
                selected: checked
                text: qsTr("Wymuś podgląd CPU")
                onToggled: preview.forceCpu = checked
            }

            Basic.ScrollView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: availableWidth
                Basic.ScrollBar.horizontal.policy: Basic.ScrollBar.AlwaysOff

                Basic.TextArea {
                    objectName: "previewGpuReport"
                    readOnly: true
                    selectByMouse: true
                    activeFocusOnTab: true
                    wrapMode: TextEdit.Wrap
                    textFormat: TextEdit.PlainText
                    color: player.textColor
                    Accessible.name: qsTr("Raport sprzętowy podglądu")
                    background: Rectangle {
                        color: "#14171c"
                        border.color: player.borderColor
                    }
                    text: {
                        if (!gpuDialog.visible)
                            return ""
                        const status = preview.gpuStatus
                        const unknown = qsTr("Nieustalony")
                        const adapters = status.adapters
                        return qsTr("Przetwarzanie podglądu: %1").arg(status.previewPath)
                            + "\n" + status.reason
                            + "\n" + qsTr("Wyświetlone powierzchnie GPU: %1").arg(status.presentedSurfaces)
                            + "\n" + qsTr("Pełne odczyty do RAM: %1").arg(status.fullReadbacks)
                            + "\n\n" + qsTr("Backend Qt Quick: %1").arg(status.backend || unknown)
                            + "\n" + qsTr("Obsługa renderera D3D11: %1").arg(status.rendererSupport)
                            + "\n" + qsTr("Adapter Qt: %1").arg(status.rendererAdapter || unknown)
                            + "\n" + qsTr("Adapter dekodera: %1").arg(status.decoderAdapter || unknown)
                            + "\n\n" + qsTr("Obsługa dekodera D3D11VA: %1").arg(status.decoderSupport)
                            + (status.decoderReason ? "\n" + status.decoderReason : "")
                            + "\n\n" + qsTr("Obsługa H.264 NVENC: %1").arg(status.nvencSupport)
                            + (status.nvencReason ? "\n" + status.nvencReason : "")
                            + "\n\n" + qsTr("Adaptery DXGI:") + "\n"
                            + (adapters.length ? adapters.join("\n") : qsTr("Brak wyników"))
                    }
                }
            }

            TransportButton {
                objectName: "previewGpuCloseButton"
                Layout.alignment: Qt.AlignRight
                text: qsTr("Zamknij")
                onClicked: gpuDialog.close()
            }
        }
    }

    RowLayout {
        id: header
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        spacing: 6
        Accessible.role: Accessible.ToolBar
        Accessible.name: qsTr("Ustawienia podglądu")

        Basic.TabBar {
            objectName: "previewTabs"
            Layout.fillWidth: true
            Layout.preferredWidth: 200
            Layout.maximumWidth: Layout.preferredWidth
            Layout.minimumWidth: 136
            currentIndex: player.sourceView ? 0 : 1
            spacing: 6
            background: Item {}

            PreviewTab {
                objectName: "sourceTab"
                text: qsTr("Źródło")
                onClicked: player.controller.showSource()
            }

            PreviewTab {
                objectName: "filmTab"
                text: qsTr("Film")
                onClicked: player.controller.showFilm()
            }
        }

        Basic.ComboBox {
            id: qualitySelector
            objectName: "previewQualitySelector"
            Layout.preferredWidth: player.compact ? 84 : 105
            leftPadding: 8
            rightPadding: 24
            focusPolicy: Qt.StrongFocus
            model: [qsTr("Pełna"), "½", "¼", qsTr("Auto")]
            currentIndex: player.controller.previewQuality
            onActivated: function(index) {
                player.controller.previewQuality = index
            }
            Accessible.name: qsTr("Jakość podglądu")
            Accessible.description: qsTr("Wybierz rozdzielczość roboczą podglądu.")
            Basic.ToolTip.visible: !popup.visible && (hovered || visualFocus)
            Basic.ToolTip.delay: 450
            Basic.ToolTip.text: Accessible.description
            Keys.onShortcutOverride: event => {
                if (event.key === Qt.Key_Space)
                    event.accepted = true
            }
            palette.window: "#242b33"
            palette.mid: player.borderColor

            contentItem: PlayerText {
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
                color: player.textColor
                text: qualitySelector.displayText
            }

            indicator: PlayerText {
                x: qualitySelector.width - width - 8
                anchors.verticalCenter: parent.verticalCenter
                text: "▾"
            }

            background: Rectangle {
                implicitHeight: player.controlHeight
                radius: 5
                color: qualitySelector.down || qualitySelector.hovered ? "#303942" : "#242b33"
                border.width: qualitySelector.visualFocus ? 2 : 1
                border.color: qualitySelector.visualFocus ? player.textColor : player.borderColor
            }

            delegate: Basic.ItemDelegate {
                id: qualityOption
                required property int index
                required property string modelData
                objectName: "previewQualityOption" + index
                width: qualitySelector.width
                highlighted: qualitySelector.highlightedIndex === index
                text: modelData
                Accessible.name: text === "½" ? qsTr("Połowa rozdzielczości")
                    : text === "¼" ? qsTr("Jedna czwarta rozdzielczości") : text
                contentItem: PlayerText {
                    text: qualityOption.text
                    color: player.textColor
                    verticalAlignment: Text.AlignVCenter
                }
                background: Rectangle {
                    color: qualityOption.highlighted ? "#293e3e" : "#242b33"
                }
            }

        }

        Item { Layout.fillWidth: true }

        TransportButton {
            objectName: "fitButton"
            text: qsTr("Dopasuj")
            selected: !player.nativeZoom
            Accessible.description: qsTr("Dopasuj obraz do obszaru podglądu.")
            Accessible.checkable: true
            Accessible.checked: selected
            onClicked: player.nativeZoom = false
        }

        TransportButton {
            objectName: "actualSizeButton"
            text: "100%"
            selected: player.nativeZoom
            Accessible.name: qsTr("Rzeczywisty rozmiar obrazu")
            Accessible.description: qsTr("Pokaż obraz w skali 100%.")
            Accessible.checkable: true
            Accessible.checked: selected
            onClicked: {
                player.nativeZoom = true
                Qt.callLater(viewport.centerImage)
            }
        }
    }

    Rectangle {
        id: screen
        readonly property int frameMargin: 2
        readonly property int scrollBarThickness: 10
        readonly property real availableWidth: width - 2 * frameMargin
        readonly property real availableHeight: height - 2 * frameMargin
        readonly property bool needsHorizontal: player.nativeWidth > availableWidth
        readonly property bool needsVertical: player.nativeHeight > availableHeight
        // A scrollbar can reduce the space enough to require the other one.
        readonly property bool showHorizontal: player.nativeZoom && (needsHorizontal
            || (needsVertical && player.nativeWidth > availableWidth - scrollBarThickness))
        readonly property bool showVertical: player.nativeZoom && (needsVertical
            || (needsHorizontal && player.nativeHeight > availableHeight - scrollBarThickness))

        anchors.top: header.bottom
        anchors.topMargin: 8
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: transport.top
        anchors.bottomMargin: 8
        radius: 4
        color: "#101216"
        border.color: player.borderColor

        Item {
            id: previewClip
            anchors.fill: viewport
            clip: player.nativeZoom
            // Snap the painted texture origin in window coordinates, then pan by whole device pixels.
            readonly property point sceneOrigin: player.parent.mapToItem(null,
                player.x + screen.x + x, player.y + screen.y + y)

            PreviewItem {
                id: preview
                objectName: "previewItem"
                // Keep the frame, rendering device and controller on the same item and window.
                parent: player.fullscreenHost || previewClip
                width: parent.width
                height: parent.height
                x: nativeSize ? previewClip.pixelOffset(previewClip.sceneOrigin.x) : 0
                y: nativeSize ? previewClip.pixelOffset(previewClip.sceneOrigin.y) : 0
                smooth: !nativeSize
                nativeSize: player.nativeZoom && !player.fullscreenHost
                nativeRect: {
                    if (!nativeSize)
                        return Qt.rect(0, 0, player.nativeWidth, player.nativeHeight)
                    const scale = player.displayScale
                    const left = (viewport.contentWidth - player.nativeWidth) / 2 - viewport.contentX - x
                    const top = (viewport.contentHeight - player.nativeHeight) / 2 - viewport.contentY - y
                    return Qt.rect(Math.round(left * scale) / scale, Math.round(top * scale) / scale,
                                   player.nativeWidth, player.nativeHeight)
                }
                controller: player.controller
            }

            function pixelOffset(coordinate) {
                const scale = player.displayScale
                return Math.round(coordinate * scale) / scale - coordinate
            }
        }

        Flickable {
            id: viewport
            objectName: "previewViewport"
            anchors.fill: parent
            anchors.margins: screen.frameMargin
            anchors.rightMargin: screen.frameMargin + (screen.showVertical ? screen.scrollBarThickness : 0)
            anchors.bottomMargin: screen.frameMargin + (screen.showHorizontal ? screen.scrollBarThickness : 0)
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            interactive: player.nativeZoom && (contentWidth > width || contentHeight > height)
            contentWidth: player.nativeZoom ? Math.max(width, player.nativeWidth) : width
            contentHeight: player.nativeZoom ? Math.max(height, player.nativeHeight) : height

            function centerImage() {
                if (player.nativeZoom) {
                    contentX = (contentWidth - width) / 2
                    contentY = (contentHeight - height) / 2
                }
            }

            onContentWidthChanged: returnToBounds()
            onContentHeightChanged: returnToBounds()

            Basic.ScrollBar.horizontal: PreviewScrollBar {
                parent: screen
                anchors.left: viewport.left
                anchors.right: viewport.right
                anchors.top: viewport.bottom
                height: screen.scrollBarThickness
                policy: screen.showHorizontal ? Basic.ScrollBar.AlwaysOn : Basic.ScrollBar.AlwaysOff
            }

            Basic.ScrollBar.vertical: PreviewScrollBar {
                parent: screen
                anchors.left: viewport.right
                anchors.top: viewport.top
                anchors.bottom: viewport.bottom
                width: screen.scrollBarThickness
                policy: screen.showVertical ? Basic.ScrollBar.AlwaysOn : Basic.ScrollBar.AlwaysOff
            }
        }

        Rectangle {
            anchors.centerIn: parent
            width: Math.min(parent.width - 16, status.implicitWidth + 24)
            height: status.height + 16
            visible: status.text.length > 0
            color: "#e6171b21"
            radius: 4

            PlayerText {
                id: status
                objectName: "previewStatus"
                anchors.centerIn: parent
                width: parent.width - 24
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                maximumLineCount: 4
                elide: Text.ElideRight
                color: player.controller.previewError.length || player.controller.backgroundPreviewWarning.length
                    ? "#ffd0c9" : player.mutedColor
                text: player.controller.previewLoading ? qsTr("Wczytywanie klatki…")
                      : player.controller.previewError.length ? player.controller.previewError
                      : player.controller.backgroundPreviewWarning.length ? player.controller.backgroundPreviewWarning
                      : player.hasFrame ? ""
                      : player.sourceView ? qsTr("Kliknij dwukrotnie nagranie w bibliotece.")
                      : qsTr("Kliknij oś czasu, aby wyświetlić klatkę.")
            }
        }
    }

    ColumnLayout {
        id: transport
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        spacing: 5
        Accessible.role: Accessible.ToolBar
        Accessible.name: qsTr("Sterowanie podglądem")

        RowLayout {
            Layout.fillWidth: true
            spacing: player.compact ? 6 : 8

            TransportButton {
                objectName: "stepBackwardButton"
                enabled: player.controller.canPreview
                text: player.compact ? qsTr("← Klatka") : Accessible.name
                Accessible.name: qsTr("Poprzednia klatka")
                Accessible.description: qsTr("Poprzednia klatka (strzałka w lewo).")
                onClicked: player.controller.stepFrame(-1)
            }

            TransportButton {
                objectName: "playPauseButton"
                Layout.minimumWidth: 86
                enabled: player.controller.canPreview
                text: player.controller.playing ? qsTr("Pauza") : qsTr("Odtwórz")
                Accessible.description: qsTr("Wznów lub wstrzymaj odtwarzanie (Spacja).")
                onClicked: player.controller.togglePlayback()
            }

            TransportButton {
                objectName: "stepForwardButton"
                enabled: player.controller.canPreview
                text: player.compact ? qsTr("Klatka →") : Accessible.name
                Accessible.name: qsTr("Następna klatka")
                Accessible.description: qsTr("Następna klatka (strzałka w prawo).")
                onClicked: player.controller.stepFrame(1)
            }

            Item {
                Layout.fillWidth: true
                visible: !player.hasFrame
            }

            PlayerText {
                id: qualityStatus
                objectName: "previewQualityStatus"
                visible: player.hasFrame
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                horizontalAlignment: Text.AlignRight
                elide: Text.ElideRight
                text: qsTr("%1 · %2 × %3")
                    .arg(player.controller.previewUsesProxy ? qsTr("Kopia")
                         : qualitySelector.model[player.controller.presentedPreviewQuality])
                    .arg(preview.imageWidth).arg(preview.imageHeight)
                Accessible.name: qsTr("Jakość i wymiary wyświetlanej klatki: %1").arg(text)

                HoverHandler { id: qualityStatusHover }
                Basic.ToolTip {
                    visible: qualityStatus.truncated && qualityStatusHover.hovered
                    delay: 500
                    text: qualityStatus.text
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: player.compact ? 6 : 10

            PlayerText {
                objectName: "previewTimecode"
                font.family: "Consolas"
                font.pixelSize: player.compact ? 16 : 18
                color: player.textColor
                text: player.controller.previewTimecode
                Accessible.name: qsTr("Czas wyświetlonej klatki")
            }

            PlayerText {
                id: frameNumber
                objectName: "previewFrameNumber"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                elide: Text.ElideRight
                text: {
                    if (player.sourceView) {
                        const number = player.controller.sourceFrameIndex
                        const count = player.controller.sourceFrameCount
                        if (number < 0)
                            return ""
                        return count > 0 ? qsTr("Klatka %1 z %2").arg(number + 1).arg(count)
                                         : qsTr("Klatka %1").arg(number + 1)
                    }
                    const number = player.controller.projectFrameIndex
                    if (number < 0)
                        return ""
                    return (player.compact ? qsTr("Klatka %1") : qsTr("Klatka filmu %1")).arg(number + 1)
                }

                HoverHandler { id: frameNumberHover }
                Basic.ToolTip {
                    visible: frameNumber.truncated && frameNumberHover.hovered
                    delay: 500
                    text: frameNumber.text
                }
            }

            PlayerText {
                id: playbackState
                objectName: "playbackState"
                Layout.minimumWidth: 0
                Layout.preferredWidth: implicitWidth
                elide: Text.ElideRight
                text: player.controller.playing ? qsTr("Odtwarzanie")
                      : player.controller.canPreview ? qsTr("Pauza")
                      : player.sourceView ? "" : qsTr("Pusta oś czasu")
                HoverHandler { id: playbackStateHover }
                Basic.ToolTip.visible: playbackState.truncated && playbackStateHover.hovered
                Basic.ToolTip.delay: 450
                Basic.ToolTip.text: playbackState.text
            }

            TransportButton {
                id: compareButton
                objectName: "compareColorButton"
                visible: !player.sourceView
                enabled: player.hasFrame && !player.controller.playing && !player.controller.trimActive
                    && !player.controller.moveActive && !player.controller.relinking
                    && !!player.controller.selectedVideoClip.hasActiveEffects
                text: qsTr("Przed / po")
                selected: player.controller.colorComparisonActive
                alwaysHandleSpace: true
                Accessible.name: qsTr("Porównaj klatkę przed i po zastosowaniu filtrów")
                Accessible.description: qsTr("Przytrzymaj przycisk lub Spację, aby zobaczyć bieżącą klatkę bez filtrów zaznaczonego klipu.")
                property bool spaceHeld: false

                function updateComparison() {
                    player.controller.setColorComparison(enabled && visible && activeFocus
                        && player.Window.active && (pressed || spaceHeld))
                }

                function cancelComparison() {
                    spaceHeld = false
                    player.controller.setColorComparison(false)
                }

                onPressedChanged: {
                    if (pressed)
                        forceActiveFocus()
                    updateComparison()
                }
                onActiveFocusChanged: if (!activeFocus) cancelComparison()
                onVisibleChanged: if (!visible) cancelComparison()
                onEnabledChanged: if (!enabled) cancelComparison()

                Connections {
                    target: player.Window.window
                    function onActiveChanged() {
                        if (!target.active)
                            compareButton.cancelComparison()
                    }
                }

                Keys.onPressed: event => {
                    if (event.key === Qt.Key_Space) {
                        event.accepted = true
                        if (!event.isAutoRepeat) {
                            spaceHeld = true
                            updateComparison()
                        }
                    }
                }
                Keys.onReleased: event => {
                    if (event.key === Qt.Key_Space) {
                        event.accepted = true
                        if (!event.isAutoRepeat) {
                            spaceHeld = false
                            updateComparison()
                        }
                    }
                }

            }

            TransportButton {
                id: gpuButton
                objectName: "previewGpuButton"
                text: qsTr("GPU")
                alwaysHandleSpace: true
                Accessible.name: qsTr("Diagnostyka podglądu")
                Accessible.description: qsTr("Pokaż informacje o renderowaniu podglądu i urządzeniu GPU.")
                onClicked: gpuDialog.open()
            }
        }

        RowLayout {
            id: sourceStatusRow
            Layout.fillWidth: true

            PlayerText {
                id: frameSource
                objectName: "previewFrameSource"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                elide: Text.ElideMiddle
                text: {
                    const name = player.controller.frameSourceName
                    if (player.sourceView)
                        return name || player.controller.previewSourceName
                    if (!player.hasFrame)
                        return ""
                    const index = player.controller.sourceFrameIndex
                    return index >= 0 ? qsTr("%1 · klatka źródła %2").arg(name).arg(index + 1)
                                      : qsTr("Przerwa")
                }

                HoverHandler { id: nameHover }
                Basic.ToolTip {
                    visible: frameSource.truncated && nameHover.hovered
                    delay: 500
                    text: frameSource.text
                }
            }

            PlayerText {
                id: audioNotice
                objectName: "audioNotice"
                Layout.preferredWidth: Math.min(implicitWidth, Layout.maximumWidth)
                Layout.minimumWidth: Layout.preferredWidth
                Layout.maximumWidth: Math.max(0, transport.width - sourceStatusRow.spacing)
                visible: text.length > 0
                color: "#ffd0c9"
                elide: Text.ElideRight
                text: player.controller.audioNotice

                HoverHandler { id: audioNoticeHover }
                Basic.ToolTip {
                    visible: audioNotice.truncated && audioNoticeHover.hovered
                    delay: 500
                    text: audioNotice.text
                }
            }
        }
    }
}
