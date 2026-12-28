import QtQuick
import QtQuick.Controls.Basic as Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import Montaz

ColumnLayout {
    id: inspector
    objectName: audioMode ? "audioTempoInspector" : "videoInspector"

    property bool audioMode: false
    required property EditorController controller
    required property color textColor
    required property color mutedColor
    required property color borderColor
    required property color accentColor

    readonly property var videoClip: audioMode ? controller.selectedAudioClip : controller.selectedVideoClip
    property string loadedClipId: ""
    property string loadedRate: ""
    readonly property bool still: !!videoClip.isStill
    readonly property bool freezeFrame: !!videoClip.isFreezeFrame
    signal revealControl(Item control)
    readonly property Component colorEffectsControls: audioMode ? null : colorEffectsComponent

    visible: !!videoClip.clipId && (audioMode || !controller.selectedVideoLayerClipId)
    spacing: 4

    function syncFields(force) {
        const clipId = videoClip.clipId || ""
        const rate = (still ? videoClip.stillDurationText : videoClip.rateText) || ""
        if (rateField && (force || loadedClipId !== clipId || loadedRate !== rate)) {
            loadedClipId = clipId
            loadedRate = rate
            rateField.text = rate
        }
    }

    function submitRate() {
        if (still)
            controller.setStillDurationText(videoClip.clipId, rateField.text)
        else
            controller.setClipRateText(videoClip.clipId, rateField.text)
        if (!controller.rateEditError)
            syncFields(true)
    }

    onVideoClipChanged: syncFields(false)
    Component.onCompleted: syncFields(true)

    component FieldLabel: Text {
        Layout.fillWidth: true
        color: inspector.mutedColor
        font.family: "Segoe UI"
        font.pixelSize: 12
        textFormat: Text.PlainText
        wrapMode: Text.WordWrap
    }

    FieldLabel {
        id: rateLabel
        visible: !inspector.freezeFrame
        text: inspector.still ? qsTr("Długość zdjęcia (s)")
            : inspector.videoClip.linked ? qsTr("Tempo obrazu i dźwięku (0,25–4×)")
            : inspector.audioMode ? qsTr("Tempo dźwięku (0,25–4×)") : qsTr("Tempo obrazu (0,25–4×)")
    }

    RowLayout {
        Layout.fillWidth: true
        visible: !inspector.freezeFrame
        spacing: 6

        Basic.TextField {
            id: rateField
            objectName: inspector.still ? "stillDurationField" : inspector.audioMode ? "audioRateField" : "videoRateField"
            Layout.fillWidth: true
            implicitHeight: 30
            leftPadding: 6
            rightPadding: 6
            selectByMouse: true
            color: inspector.textColor
            selectionColor: "#38635d"
            selectedTextColor: "#ffffff"
            font.family: "Segoe UI"
            font.pixelSize: 13
            Accessible.name: rateLabel.text
            Accessible.description: inspector.still ? qsTr("Wpisz czas w sekundach, na przykład 7,5. Enter zatwierdza.")
                : qsTr("Wpisz tempo, na przykład 0,5 lub 1/2. Enter zatwierdza.")
            onAccepted: inspector.submitRate()
            onActiveFocusChanged: if (activeFocus) inspector.revealControl(rateField)

            background: Rectangle {
                radius: 4
                color: "#171b21"
                border.color: rateField.activeFocus ? inspector.accentColor : inspector.borderColor
                border.width: rateField.activeFocus ? 2 : 1
            }
        }

        Basic.Button {
            id: applyButton
            objectName: inspector.audioMode ? "applyAudioRateButton" : "applyVideoRateButton"
            leftPadding: 8
            rightPadding: 8
            implicitHeight: 30
            text: qsTr("Zastosuj")
            focusPolicy: Qt.StrongFocus
            Accessible.description: inspector.still ? qsTr("Zmień długość zaznaczonego zdjęcia.")
                : qsTr("Zmień tempo zaznaczonego klipu.")
            onClicked: inspector.submitRate()
            onActiveFocusChanged: if (activeFocus) inspector.revealControl(applyButton)
            Keys.onShortcutOverride: event => {
                if (event.key === Qt.Key_Space)
                    event.accepted = true
            }
            Keys.onReturnPressed: event => {
                if (!event.isAutoRepeat)
                    clicked()
            }
            Keys.onEnterPressed: event => {
                if (!event.isAutoRepeat)
                    clicked()
            }

            contentItem: Text {
                color: applyButton.enabled ? inspector.textColor : inspector.mutedColor
                text: applyButton.text
                font.family: "Segoe UI"
                font.pixelSize: 13
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }

            background: Rectangle {
                radius: 4
                color: applyButton.down ? "#2a4946" : "#242b33"
                border.color: applyButton.visualFocus ? inspector.textColor
                    : applyButton.enabled ? inspector.accentColor : inspector.borderColor
                border.width: applyButton.visualFocus ? 2 : 1
            }
        }
    }

    FieldLabel {
        objectName: inspector.audioMode ? "audioRateError" : "videoRateError"
        color: "#ffb5ad"
        visible: !inspector.freezeFrame && text.length > 0
        text: inspector.controller.rateEditError
        Accessible.role: Accessible.AlertMessage
    }

    FieldLabel {
        objectName: inspector.audioMode ? "" : "videoRateWarning"
        color: "#f7ca78"
        visible: !inspector.audioMode && !!inspector.videoClip.clipId && !inspector.videoClip.hasOutputFrame
        text: qsTr("Ujęcie nie zawiera żadnej klatki w klatkażu filmu.")
    }

    component EffectsButton: Basic.Button {
        id: button
        Layout.fillWidth: true
        implicitHeight: 30
        leftPadding: 8
        rightPadding: 8
        focusPolicy: Qt.StrongFocus
        onActiveFocusChanged: if (activeFocus) inspector.revealControl(button)
        Keys.onShortcutOverride: event => {
            if (event.key === Qt.Key_Space)
                event.accepted = true
        }
        Keys.onReturnPressed: event => {
            if (!event.isAutoRepeat)
                clicked()
        }
        Keys.onEnterPressed: event => {
            if (!event.isAutoRepeat)
                clicked()
        }
        contentItem: Text {
            text: button.text
            color: button.enabled ? inspector.textColor : inspector.mutedColor
            font.family: "Segoe UI"
            font.pixelSize: 13
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: 4
            color: button.down || button.checked ? "#2a4946" : "#242b33"
            border.color: button.visualFocus ? inspector.textColor : inspector.borderColor
            border.width: button.visualFocus ? 2 : 1
        }
    }

    component EffectsField: Basic.TextField {
        id: field
        required property string label
        Layout.preferredWidth: 68
        implicitHeight: 30
        leftPadding: 6
        rightPadding: 6
        selectByMouse: true
        color: inspector.textColor
        selectionColor: "#38635d"
        selectedTextColor: "#ffffff"
        font.family: "Segoe UI"
        font.pixelSize: 13
        Accessible.name: label
        Accessible.description: qsTr("Enter stosuje ustawienia filtrów.")
        onActiveFocusChanged: if (activeFocus) inspector.revealControl(field)
        background: Rectangle {
            radius: 4
            color: "#171b21"
            border.color: field.activeFocus ? inspector.accentColor : inspector.borderColor
            border.width: field.activeFocus ? 2 : 1
        }
    }

    component CorrectionSlider: ColumnLayout {
        id: row
        required property string label
        required property string clipId
        required property string sliderName
        required property real storedValue
        required property real minimum
        required property real maximum
        required property real step
        property string description
        property bool showEv: false
        signal edited(real value)

        Layout.fillWidth: true
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            FieldLabel { text: row.label }
            FieldLabel {
                Layout.fillWidth: false
                color: inspector.textColor
                readonly property string displayValue: (slider.canceled ? row.storedValue : slider.value)
                    .toLocaleString(Qt.locale("pl_PL"), "f", 2)
                text: row.showEv ? qsTr("%1 EV").arg(displayValue) : displayValue
            }
        }

        Basic.Slider {
            id: slider
            objectName: row.sliderName
            property string gestureClipId
            property bool canceled: false
            Layout.fillWidth: true
            implicitWidth: 120
            padding: 2
            from: row.minimum
            to: row.maximum
            stepSize: row.step
            snapMode: Basic.Slider.SnapAlways
            focusPolicy: Qt.StrongFocus
            wheelEnabled: false
            value: row.storedValue
            palette.window: "#242b33"
            palette.light: "#2a4946"
            palette.mid: inspector.mutedColor
            palette.midlight: inspector.borderColor
            palette.dark: inspector.accentColor
            palette.highlight: inspector.textColor
            Accessible.name: row.label
            Accessible.description: row.description
            onActiveFocusChanged: if (activeFocus) inspector.revealControl(row)

            function finishEdit() {
                if (pressed)
                    return
                if (!canceled && row.clipId === gestureClipId && value !== row.storedValue)
                    row.edited(value)
                value = Qt.binding(() => row.storedValue)
                gestureClipId = ""
                canceled = false
            }

            onPressedChanged: {
                if (pressed) {
                    gestureClipId = row.clipId
                    canceled = false
                } else {
                    // Zatwierdź po obsłużeniu końcowej pozycji przez suwak.
                    Qt.callLater(finishEdit)
                }
            }
            onValueChanged: {
                if (!pressed && row.clipId && value !== row.storedValue) {
                    if (!gestureClipId)
                        gestureClipId = row.clipId
                    Qt.callLater(finishEdit)
                }
            }
            Keys.onShortcutOverride: event => {
                if (event.key === Qt.Key_Left || event.key === Qt.Key_Right
                        || (pressed && event.key === Qt.Key_Escape))
                    event.accepted = true
            }
            Keys.onEscapePressed: event => {
                if (pressed)
                    canceled = true
                else
                    event.accepted = false
            }
        }
    }

    Component {
        id: colorEffectsComponent

        ColumnLayout {
            id: filters
            readonly property bool fileDialogOpen: lutFileDialog.visible
            objectName: "videoColorEffects"
            property bool expanded: false
            readonly property var clip: inspector.videoClip
            property string loadedId: ""
            property var loadedValues: []
            spacing: 4

            function syncFields(force) {
                if (!grayField || !contrastField || !brightnessField)
                    return
                const clipId = clip.clipId || ""
                const values = [clip.grayscaleIntensity ?? 0, clip.contrast ?? 1, clip.brightness ?? 0]
                if (!force && loadedId === clipId && loadedValues[0] === values[0]
                        && loadedValues[1] === values[1] && loadedValues[2] === values[2])
                    return
                loadedId = clipId
                loadedValues = values
                grayField.text = String(values[0]).replace(".", ",")
                contrastField.text = String(values[1]).replace(".", ",")
                brightnessField.text = String(values[2]).replace(".", ",")
            }

            function decimal(text) {
                const input = text.trim()
                return /^[+−-]?(?:[0-9]+(?:[.,][0-9]+)?|[.,][0-9]+)$/.test(input)
                    ? Number(input.replace(",", ".").replace("−", "-")) : NaN
            }

            function submit() {
                inspector.controller.setClipColorEffects(clip.clipId, decimal(grayField.text),
                    decimal(contrastField.text), decimal(brightnessField.text))
                if (!inspector.controller.effectsEditError)
                    syncFields(true)
            }

            function submitCorrection(change) {
                inspector.controller.setClipColorCorrection(clip.clipId,
                    change.exposureEv ?? clip.exposureEv, change.saturation ?? clip.saturation,
                    change.temperature ?? clip.temperature)
            }

            onClipChanged: syncFields(false)
            Component.onCompleted: syncFields(true)

            EffectsButton {
                objectName: "videoColorEffectsButton"
                text: filters.expanded ? qsTr("Zwiń filtry obrazu") : qsTr("Filtry obrazu")
                onClicked: filters.expanded = !filters.expanded
            }

            GridLayout {
                Layout.fillWidth: true
                visible: filters.expanded
                columns: 2
                columnSpacing: 6
                rowSpacing: 4

                FieldLabel { text: grayField.label }
                EffectsField {
                    id: grayField
                    objectName: "grayscaleIntensityField"
                    label: qsTr("Szarość (0–1)")
                    onAccepted: filters.submit()
                }
                FieldLabel { text: contrastField.label }
                EffectsField {
                    id: contrastField
                    objectName: "contrastField"
                    label: qsTr("Kontrast (0–2)")
                    onAccepted: filters.submit()
                }
                FieldLabel { text: brightnessField.label }
                EffectsField {
                    id: brightnessField
                    objectName: "brightnessField"
                    label: qsTr("Jasność (−1–1)")
                    onAccepted: filters.submit()
                }
            }

            EffectsButton {
                objectName: "applyVideoEffectsButton"
                visible: filters.expanded
                text: qsTr("Zastosuj filtry")
                onClicked: filters.submit()
            }

            CorrectionSlider {
                visible: filters.expanded
                label: qsTr("Ekspozycja")
                showEv: true
                sliderName: "exposureSlider"
                clipId: filters.clip.clipId || ""
                storedValue: filters.clip.exposureEv ?? 0
                minimum: -4
                maximum: 4
                step: 0.1
                onEdited: value => filters.submitCorrection({exposureEv: value})
            }

            CorrectionSlider {
                visible: filters.expanded
                label: qsTr("Nasycenie")
                sliderName: "saturationSlider"
                clipId: filters.clip.clipId || ""
                storedValue: filters.clip.saturation ?? 1
                minimum: 0
                maximum: 2
                step: 0.05
                onEdited: value => filters.submitCorrection({saturation: value})
            }

            CorrectionSlider {
                visible: filters.expanded
                label: qsTr("Temperatura")
                description: qsTr("W lewo zimniej, w prawo cieplej.")
                sliderName: "temperatureSlider"
                clipId: filters.clip.clipId || ""
                storedValue: filters.clip.temperature ?? 0
                minimum: -1
                maximum: 1
                step: 0.05
                onEdited: value => filters.submitCorrection({temperature: value})
            }

            FileDialog {
                id: lutFileDialog
                title: qsTr("Wybierz tablicę LUT 3D")
                nameFilters: [qsTr("Tablice LUT 3D (*.cube)")]
                property string targetClipId

                onAccepted: {
                    if (targetClipId === filters.clip.clipId) {
                        inspector.controller.setClipLut(targetClipId, selectedFile,
                            filters.clip.hasLut ? filters.clip.lutIntensity : 1)
                        if (inspector.controller.effectsEditError)
                            Qt.callLater(() => inspector.revealControl(effectsError))
                    }
                }
            }

            EffectsButton {
                objectName: "lutImportButton"
                visible: filters.expanded
                text: filters.clip.hasLut ? qsTr("Zmień LUT…") : qsTr("Wczytaj LUT…")
                onClicked: {
                    lutFileDialog.targetClipId = filters.clip.clipId
                    lutFileDialog.open()
                }
            }

            FieldLabel {
                id: effectsError
                objectName: "videoEffectsError"
                visible: filters.expanded && text.length > 0
                text: inspector.controller.effectsEditError
                color: "#ffb5ad"
                Accessible.role: Accessible.AlertMessage
            }

            FieldLabel {
                visible: filters.expanded && !!filters.clip.hasLut
                text: qsTr("Tablica LUT „%1”").arg(filters.clip.lutName || "")
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideRight
                Accessible.role: Accessible.StaticText
                Accessible.description: text
            }

            CorrectionSlider {
                visible: filters.expanded && !!filters.clip.hasLut
                label: qsTr("Siła LUT")
                sliderName: "lutIntensitySlider"
                clipId: filters.clip.clipId || ""
                storedValue: filters.clip.lutIntensity ?? 0
                minimum: 0
                maximum: 1
                step: 0.01
                onEdited: value => inspector.controller.setClipLutIntensity(filters.clip.clipId, value)
            }

            EffectsButton {
                objectName: "lutClearButton"
                visible: filters.expanded && !!filters.clip.hasLut
                text: qsTr("Usuń LUT")
                onClicked: inspector.controller.clearClipLut(filters.clip.clipId)
            }

            EffectsButton {
                objectName: "bypassVideoEffectsButton"
                visible: filters.expanded
                text: filters.clip.effectsBypassed ? qsTr("Włącz filtry") : qsTr("Pomiń filtry")
                onClicked: inspector.controller.setClipEffectsBypassed(filters.clip.clipId,
                    !filters.clip.effectsBypassed)
            }

            EffectsButton {
                objectName: "resetVideoEffectsButton"
                visible: filters.expanded
                text: qsTr("Przywróć domyślne")
                onClicked: {
                    inspector.controller.resetClipEffects(filters.clip.clipId)
                    if (!inspector.controller.effectsEditError)
                        filters.syncFields(true)
                }
            }

        }
    }
}
