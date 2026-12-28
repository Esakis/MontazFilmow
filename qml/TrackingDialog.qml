import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Basic.Dialog {
    id: dialog
    objectName: "trackingDialog"

    required property EditorController controller
    required property color textColor
    required property color mutedColor
    required property color accentColor
    required property color borderColor

    property string clipId
    property rect region: Qt.rect(0.35, 0.35, 0.3, 0.3)
    property bool review: false
    property int previewIndex: 0
    property real playbackStart: 0
    property real playbackTimeUs: 0
    readonly property bool running: controller.tracking
    readonly property var points: controller.trackingPoints
    readonly property var frames: controller.trackingPreview
    readonly property var targets: controller.trackingTargets
    readonly property var previewFrame: review && previewIndex < frames.length ? frames[previewIndex] : null
    readonly property var target: review && targetBox.currentIndex >= 0 ? targets[targetBox.currentIndex] : null

    parent: Controls.Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(820, parent ? parent.width - 32 : 820)
    height: Math.min(576, parent ? parent.height - 28 : 576)
    padding: 14
    title: qsTr("Śledź obiekt")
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
        region = Qt.rect(0.35, 0.35, 0.3, 0.3)
        open()
        controller.prepareTracking(id)
    }

    function seconds(us) {
        return Number(us / 1000000).toLocaleString(Qt.locale("pl_PL"), "f", 3)
    }

    function clamp(value, lower, upper) {
        return Math.max(lower, Math.min(upper, value))
    }

    function editRegion(event) {
        const dx = (event.key === Qt.Key_Right ? 1 : event.key === Qt.Key_Left ? -1 : 0) * 0.01
        const dy = (event.key === Qt.Key_Down ? 1 : event.key === Qt.Key_Up ? -1 : 0) * 0.01
        if (dx === 0 && dy === 0)
            return
        const r = region
        if (event.modifiers & Qt.ShiftModifier)
            region = Qt.rect(r.x, r.y, clamp(r.width + dx, 0.01, 1 - r.x),
                             clamp(r.height + dy, 0.01, 1 - r.y))
        else
            region = Qt.rect(clamp(r.x + dx, 0, 1 - r.width), clamp(r.y + dy, 0, 1 - r.height),
                             r.width, r.height)
        event.accepted = true
    }

    function focusCurrentStep() {
        if (!visible)
            return
        if (running)
            cancelButton.forceActiveFocus()
        else if (review)
            scrubber.forceActiveFocus()
        else if (frameImage.status === Image.Ready)
            selection.forceActiveFocus()
        else
            analyzeButton.forceActiveFocus()
    }

    function togglePreview() {
        if (playback.running) {
            playback.stop()
            return
        }
        if (previewIndex === frames.length - 1)
            previewIndex = 0
        playbackStart = Date.now()
        playbackTimeUs = frames[previewIndex].timeUs
        playback.start()
    }

    onAboutToHide: {
        playback.stop()
        controller.discardTracking()
    }
    onOpened: focusCurrentStep()
    onRunningChanged: focusCurrentStep()
    onPointsChanged: {
        if (playback)
            playback.stop()
        previewIndex = 0
        review = points.length > 0
        if (path)
            path.requestPaint()
    }
    onReviewChanged: {
        if (path)
            path.requestPaint()
    }

    Timer {
        id: playback
        interval: 25
        repeat: true
        onTriggered: {
            const time = dialog.playbackTimeUs + (Date.now() - dialog.playbackStart) * 1000
            let index = dialog.previewIndex
            while (index + 1 < dialog.frames.length && dialog.frames[index + 1].timeUs <= time)
                ++index
            dialog.previewIndex = index
            if (index >= dialog.frames.length - 1)
                stop()
        }
    }

    background: Rectangle {
        radius: 6
        color: "#1d2128"
        border.color: dialog.borderColor
    }

    contentItem: ColumnLayout {
        spacing: 8
        Basic.Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: dialog.mutedColor
            text: dialog.review
                ? (dialog.controller.trackingLostAtUs >= 0
                   ? qsTr("Próbki: %1 · Utrata obiektu przy %2 s na osi")
                         .arg(dialog.points.length).arg(dialog.seconds(dialog.controller.trackingLostAtUs))
                   : qsTr("Próbki: %1 · Obiekt śledzony do końca ujęcia").arg(dialog.points.length))
                : qsTr("Na pierwszej klatce obrysuj obiekt. Strzałki przesuwają prostokąt, Shift + strzałki zmieniają jego rozmiar.")
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 116
            color: "#101216"
            border.color: selection.activeFocus ? dialog.accentColor : dialog.borderColor
            clip: true

            Image {
                id: frameImage
                objectName: "trackingImage"
                anchors.centerIn: parent
                readonly property real displayScale: sourceSize.width > 0 && sourceSize.height > 0
                    ? Math.min((parent.width - 4) / sourceSize.width, (parent.height - 4) / sourceSize.height) : 0
                width: Math.max(0, sourceSize.width * displayScale)
                height: Math.max(0, sourceSize.height * displayScale)
                fillMode: Image.PreserveAspectFit
                smooth: true
                cache: false
                source: dialog.previewFrame ? dialog.previewFrame.image : dialog.controller.trackingImage
                onStatusChanged: {
                    if (status === Image.Ready && !dialog.review && !dialog.running)
                        dialog.focusCurrentStep()
                }
            }

            Basic.Label {
                anchors.centerIn: parent
                visible: frameImage.status !== Image.Ready
                color: dialog.mutedColor
                text: dialog.running ? qsTr("Wczytywanie klatki…")
                    : dialog.previewFrame ? qsTr("Brak obrazu w tej klatce") : qsTr("Brak klatki do zaznaczenia")
            }

            Item {
                id: imageArea
                anchors.centerIn: frameImage
                width: frameImage.paintedWidth
                height: frameImage.paintedHeight
                visible: frameImage.status === Image.Ready

                FocusScope {
                    id: selection
                    anchors.fill: parent
                    visible: !dialog.review
                    enabled: !dialog.running && imageArea.visible
                    activeFocusOnTab: enabled
                    Accessible.role: Accessible.Pane
                    Accessible.name: qsTr("Prostokąt śledzenia")
                    Accessible.description: qsTr("Strzałki przesuwają prostokąt. Shift ze strzałkami zmienia rozmiar.")
                    Keys.onPressed: event => dialog.editRegion(event)
                    Keys.onShortcutOverride: event => {
                        if ([Qt.Key_Left, Qt.Key_Right, Qt.Key_Up, Qt.Key_Down].includes(event.key))
                            event.accepted = true
                    }

                    Rectangle {
                        x: dialog.region.x * selection.width
                        y: dialog.region.y * selection.height
                        width: dialog.region.width * selection.width
                        height: dialog.region.height * selection.height
                        color: "#24ffffff"
                        border.color: "#ffffff"
                        border.width: 2

                        Rectangle {
                            anchors.fill: parent
                            anchors.margins: 2
                            color: "transparent"
                            border.color: "#20242a"
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.CrossCursor
                        property point origin
                        property rect previous

                        function pointAt(mouse) {
                            return Qt.point(dialog.clamp(mouse.x / width, 0, 1),
                                            dialog.clamp(mouse.y / height, 0, 1))
                        }

                        function updateRegion(mouse) {
                            const end = pointAt(mouse)
                            const left = Math.min(origin.x, end.x)
                            const top = Math.min(origin.y, end.y)
                            dialog.region = Qt.rect(left, top, Math.abs(origin.x - end.x), Math.abs(origin.y - end.y))
                        }

                        onPressed: mouse => {
                            selection.forceActiveFocus()
                            previous = dialog.region
                            origin = pointAt(mouse)
                            updateRegion(mouse)
                        }
                        onPositionChanged: mouse => {
                            if (pressed)
                                updateRegion(mouse)
                        }
                        onReleased: mouse => {
                            updateRegion(mouse)
                            if (dialog.region.width === 0 || dialog.region.height === 0)
                                dialog.region = previous
                        }
                        onCanceled: dialog.region = previous
                    }
                }

                Canvas {
                    id: path
                    anchors.fill: parent
                    visible: dialog.review
                    onWidthChanged: requestPaint()
                    onHeightChanged: requestPaint()
                    onVisibleChanged: requestPaint()
                    onPaint: {
                        const ctx = getContext("2d")
                        ctx.reset()
                        if (!dialog.review || dialog.points.length === 0)
                            return
                        ctx.beginPath()
                        ctx.moveTo(dialog.points[0].x * width, dialog.points[0].y * height)
                        for (let i = 1; i < dialog.points.length; ++i)
                            ctx.lineTo(dialog.points[i].x * width, dialog.points[i].y * height)
                        ctx.lineJoin = "round"
                        ctx.strokeStyle = "#20242a"
                        ctx.lineWidth = 4
                        ctx.stroke()
                        ctx.strokeStyle = dialog.accentColor
                        ctx.lineWidth = 2
                        ctx.stroke()
                    }
                }

                Rectangle {
                    readonly property bool matched: !!dialog.previewFrame && dialog.previewFrame.matched
                    visible: matched
                    x: matched ? dialog.previewFrame.x * imageArea.width - width / 2 : 0
                    y: matched ? dialog.previewFrame.y * imageArea.height - height / 2 : 0
                    width: 14
                    height: 14
                    radius: width / 2
                    color: dialog.accentColor
                    border.color: "#20242a"
                    border.width: 2
                }
            }
        }

        RowLayout {
            visible: dialog.running
            Basic.ProgressBar {
                Layout.fillWidth: true
                from: 0
                to: 100
                value: dialog.controller.trackingProgress
                indeterminate: !dialog.controller.trackingImage.length
                Accessible.name: qsTr("Postęp śledzenia obiektu")
            }
            Basic.Label {
                text: dialog.controller.trackingImage.length ? qsTr("%1%").arg(dialog.controller.trackingProgress)
                    : qsTr("Pierwsza klatka")
            }
        }

        RowLayout {
            visible: dialog.review
            Basic.Button {
                text: playback.running ? qsTr("Wstrzymaj ruch") : qsTr("Odtwórz ruch")
                enabled: dialog.frames.length > 1
                onClicked: dialog.togglePreview()
            }
            Basic.Slider {
                id: scrubber
                Layout.fillWidth: true
                from: 0
                to: Math.max(0, dialog.frames.length - 1)
                stepSize: 1
                value: dialog.previewIndex
                Accessible.name: qsTr("Pozycja podglądu śledzenia")
                onMoved: {
                    playback.stop()
                    dialog.previewIndex = Math.round(value)
                }
            }
            Basic.Label {
                Layout.minimumWidth: 170
                horizontalAlignment: Text.AlignRight
                text: !dialog.previewFrame ? "" : dialog.previewFrame.matched
                    ? qsTr("%1 s · Pewność %2%").arg(dialog.seconds(dialog.previewFrame.timeUs))
                        .arg(Math.round(100 * dialog.previewFrame.confidence))
                    : qsTr("%1 s · Utrata").arg(dialog.seconds(dialog.previewFrame.timeUs))
            }
        }

        Basic.Label {
            Layout.fillWidth: true
            visible: text.length > 0
            color: dialog.controller.trackingError.length || (dialog.target && dialog.target.issue)
                ? "#ffb5ad" : dialog.mutedColor
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            Accessible.role: dialog.controller.trackingError.length ? Accessible.AlertMessage : Accessible.StaticText
            text: dialog.controller.trackingError || (dialog.target
                ? dialog.target.issue || qsTr("Poza potwierdzonym zakresem obowiązuje pozycja z najbliższego klucza.")
                : "")
        }

        RowLayout {
            Layout.fillWidth: true
            Basic.ComboBox {
                id: targetBox
                objectName: "trackingTarget"
                Layout.fillWidth: true
                visible: dialog.review
                model: dialog.targets
                textRole: "label"
                valueRole: "clipId"
                onCountChanged: currentIndex = count ? 0 : -1
                Accessible.name: qsTr("Efekt i ujęcie docelowe")
            }
            Item { Layout.fillWidth: true; visible: !dialog.review }
            Basic.Button {
                id: analyzeButton
                objectName: "trackingAnalyze"
                visible: !dialog.running && !dialog.review
                enabled: !dialog.controller.trackingImage.length
                    || (frameImage.status === Image.Ready && dialog.region.width > 0 && dialog.region.height > 0)
                text: dialog.controller.trackingImage.length ? qsTr("Analizuj") : qsTr("Wczytaj klatkę")
                onClicked: {
                    if (dialog.controller.trackingImage.length) {
                        const r = dialog.region
                        dialog.controller.trackObject(dialog.clipId, r.x, r.y,
                            Math.min(r.width, 1 - r.x), Math.min(r.height, 1 - r.y))
                    } else {
                        dialog.controller.prepareTracking(dialog.clipId)
                    }
                }
            }
            Basic.Button {
                id: cancelButton
                objectName: "trackingCancel"
                text: qsTr("Anuluj")
                visible: dialog.running
                onClicked: dialog.controller.cancelTracking()
            }
            Basic.Button {
                text: qsTr("Zmień obszar")
                visible: dialog.review
                onClicked: {
                    playback.stop()
                    dialog.review = false
                    dialog.focusCurrentStep()
                }
            }
            Basic.Button {
                objectName: "trackingApply"
                visible: dialog.review
                enabled: !!dialog.target && !dialog.target.issue
                text: qsTr("Zastosuj")
                onClicked: {
                    if (dialog.controller.applyTracking(targetBox.currentValue))
                        dialog.close()
                }
            }
            Basic.Button {
                objectName: "trackingDiscard"
                visible: !dialog.running
                text: qsTr("Odrzuć")
                onClicked: dialog.close()
            }
        }
    }
}
