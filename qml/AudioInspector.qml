import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts
import Montaz

Item {
    id: inspector
    objectName: "audioInspector"

    required property EditorController controller
    required property color textColor
    required property color mutedColor
    required property color borderColor
    required property color accentColor

    readonly property var audioClip: controller.selectedAudioClip
    readonly property bool canEdit: enabled && !controller.trimActive && !controller.moveActive
    readonly property real appliedNoise: audioClip.noiseReduction ?? 0
    readonly property bool musicSelected: !!audioClip.clipId && audioClip.track === ClipModel.Music
    readonly property real appliedDucking: audioClip.duckingDb ?? 0
    readonly property int defaultDuckingAttack: 80
    readonly property int defaultDuckingRelease: 400
    property var duckingFromClip: ({})
    property string duckingInputError: ""
    property var fieldsFromClip: ({})
    property string noiseClipId: ""
    property real noiseDraft: 0
    property real previousNoise: 0
    property real loadedNoise: 0

    function syncFields(force) {
        if (!gainField || !fadeInField || !fadeOutField)
            return
        if (!force && fieldsFromClip.clipId === audioClip.clipId && fieldsFromClip.gainDb === audioClip.gainDb
                && fieldsFromClip.fadeInSeconds === audioClip.fadeInSeconds
                && fieldsFromClip.fadeOutSeconds === audioClip.fadeOutSeconds)
            return
        fieldsFromClip = audioClip
        const selected = !!audioClip.clipId
        gainField.text = selected ? String(audioClip.gainDb).replace(".", ",") : ""
        fadeInField.text = selected ? audioClip.fadeInSeconds : ""
        fadeOutField.text = selected ? audioClip.fadeOutSeconds : ""
    }

    function submit() {
        controller.setClipAudioParametersText(audioClip.clipId, gainField.text, fadeInField.text, fadeOutField.text)
        if (!controller.audioEditError)
            syncFields(true)
    }

    function syncNoise() {
        const clipId = audioClip.clipId ?? ""
        const strength = audioClip.noiseReduction ?? 0
        if (noiseClipId !== clipId) {
            noiseClipId = clipId
            previousNoise = 0
        } else if (loadedNoise === strength) {
            return
        }
        loadedNoise = strength
        noiseDraft = strength * 100
        if (strength > 0)
            previousNoise = strength
    }

    function applyNoise() {
        if (!noiseApply.enabled)
            return
        const strength = appliedNoise === 0 && noiseDraft === 0 ? (previousNoise || 0.5) : noiseDraft / 100
        controller.setNoiseReduction(audioClip.clipId, strength)
    }

    function toggleNoise() {
        if (noiseBypass.enabled)
            controller.setNoiseReduction(audioClip.clipId, appliedNoise > 0 ? 0 : previousNoise)
    }

    function clearNoise() {
        if (appliedNoise === 0 || controller.setNoiseReduction(audioClip.clipId, 0)) {
            previousNoise = 0
            noiseDraft = 0
        }
    }

    function focusNoiseControl() {
        if (noiseStrength.enabled && noiseStrength.visible)
            noiseStrength.forceActiveFocus(Qt.ShortcutFocusReason)
    }

    function syncDucking(force) {
        if (!duckingAmount || !duckingAttack || !duckingRelease)
            return
        if (!force && duckingFromClip.clipId === audioClip.clipId
                && duckingFromClip.duckingDb === audioClip.duckingDb
                && duckingFromClip.duckingAttackMs === audioClip.duckingAttackMs
                && duckingFromClip.duckingReleaseMs === audioClip.duckingReleaseMs)
            return
        duckingFromClip = audioClip
        duckingAmount.text = String(appliedDucking).replace(".", ",")
        duckingAttack.text = String(audioClip.duckingAttackMs ?? defaultDuckingAttack)
        duckingRelease.text = String(audioClip.duckingReleaseMs ?? defaultDuckingRelease)
        duckingInputError = ""
    }

    function commitDucking(amount, attack, release) {
        controller.setMusicDucking(audioClip.clipId, amount, attack, release)
        if (controller.audioEditError)
            Qt.callLater(() => inspector.reveal(audioEditErrorText))
        else
            syncDucking(true)
    }

    function applyDucking(enable) {
        if (!musicSelected || !canEdit)
            return
        const amountText = duckingAmount.text.trim().replace(",", ".")
        const attackText = duckingAttack.text.trim()
        const releaseText = duckingRelease.text.trim()
        const amount = Number(amountText)
        const attack = Number(attackText)
        const release = Number(releaseText)
        if (!/^[+-]?(\d+([.]\d*)?|[.]\d+)(e[+-]?\d+)?$/i.test(amountText) || !(amount >= 0 && amount <= 30)
                || !/^\d+$/.test(attackText) || !(attack >= 5 && attack <= 500)
                || !/^\d+$/.test(releaseText) || !(release >= 50 && release <= 2000)) {
            duckingInputError = qsTr("Wpisz 0–30 dB, 5–500 ms narastania i 50–2000 ms powrotu.")
            Qt.callLater(() => inspector.reveal(duckingErrorText))
            return
        }
        duckingInputError = ""
        commitDucking(enable && amount === 0 ? 12 : amount, attack, release)
        if (enable && appliedDucking > 0)
            focusDuckingControl()
    }

    function focusDuckingControl() {
        if (duckingAmount.enabled && duckingAmount.visible)
            duckingAmount.forceActiveFocus(Qt.ShortcutFocusReason)
    }

    function focusFirstControl() {
        if (canEdit) {
            const control = musicSelected ? duckingAmount : (audioClip.clipId ? gainField : muteOriginal)
            control.forceActiveFocus(Qt.TabFocusReason)
        }
    }

    function reveal(control) {
        const top = control.mapToItem(scroller.contentItem, 0, 0).y
        const bottom = top + control.height
        if (top < scroller.contentY)
            scroller.contentY = top
        else if (bottom > scroller.contentY + scroller.height)
            scroller.contentY = bottom - scroller.height
    }

    onAudioClipChanged: {
        syncFields(false)
        syncNoise()
        syncDucking(false)
    }
    Component.onCompleted: {
        syncFields(true)
        syncNoise()
        syncDucking(true)
    }

    component InspectorText: Text {
        color: inspector.textColor
        font.family: "Segoe UI"
        font.pixelSize: 13
        textFormat: Text.PlainText
    }

    component AudioField: Basic.TextField {
        id: field
        property var submitAction: inspector.submit
        Layout.preferredWidth: 88
        implicitHeight: 27
        leftPadding: 6
        rightPadding: 6
        topPadding: 3
        bottomPadding: 3
        color: inspector.textColor
        selectByMouse: true
        font.family: "Segoe UI"
        font.pixelSize: 13
        selectionColor: "#38635d"
        selectedTextColor: "#ffffff"
        onAccepted: submitAction()
        onActiveFocusChanged: if (activeFocus) inspector.reveal(field)
        background: Rectangle {
            radius: 4
            color: "#171b21"
            border.color: field.activeFocus ? inspector.accentColor : inspector.borderColor
            border.width: field.activeFocus ? 2 : 1
        }
    }

    component DuckingField: AudioField {
        submitAction: () => inspector.applyDucking(false)
        onTextEdited: inspector.duckingInputError = ""
        Keys.onShortcutOverride: event => {
            if (event.key === Qt.Key_Escape)
                event.accepted = true
        }
        Keys.onEscapePressed: inspector.syncDucking(true)
    }

    component AudioButton: Basic.Button {
        id: button
        Layout.fillWidth: true
        implicitHeight: 28
        focusPolicy: Qt.StrongFocus
        onActiveFocusChanged: if (activeFocus) inspector.reveal(button)
        Keys.onShortcutOverride: event => {
            if (event.key === Qt.Key_Space)
                event.accepted = true
        }
        Keys.onReturnPressed: event => { if (!event.isAutoRepeat) clicked() }
        Keys.onEnterPressed: event => { if (!event.isAutoRepeat) clicked() }
        contentItem: InspectorText {
            text: button.text
            color: button.enabled ? inspector.textColor : inspector.mutedColor
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: 4
            color: button.down || button.hovered ? "#293e3e" : "#242b33"
            border.color: button.visualFocus ? inspector.textColor : inspector.borderColor
            border.width: button.visualFocus ? 2 : 1
        }
    }

    component PeakMeter: RowLayout {
        id: meter
        required property string channel
        required property real peak
        readonly property string level: peak > 0
            ? qsTr("%1 dBFS").arg((20 * Math.log10(peak)).toLocaleString(Qt.locale("pl_PL"), "f", 1))
            : qsTr("−∞ dBFS")
        Layout.fillWidth: true
        spacing: 5
        Accessible.role: Accessible.Indicator
        Accessible.name: qsTr("Szczyt kanału %1: %2").arg(channel).arg(level)
        InspectorText { text: meter.channel }
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 7
            radius: 3
            color: "#11161c"
            border.color: inspector.borderColor
            Rectangle {
                height: parent.height
                width: parent.width * Math.max(0, Math.min(1, (20 * Math.log10(meter.peak) + 60) / 60))
                radius: 3
                color: meter.peak > 1 ? "#ff9d90" : inspector.accentColor
            }
        }
        InspectorText {
            Layout.preferredWidth: 75
            horizontalAlignment: Text.AlignRight
            text: meter.level
        }
    }

    component MuteSwitch: Basic.CheckBox {
        id: control
        required property int track
        Layout.fillWidth: true
        implicitHeight: 23
        focusPolicy: Qt.StrongFocus
        checked: {
            const revision = inspector.controller.documentRevision
            return inspector.controller.trackMuted(track)
        }
        Accessible.name: qsTr("Wycisz ścieżkę %1").arg(text)
        Keys.onShortcutOverride: event => {
            if (event.key === Qt.Key_Space)
                event.accepted = true
        }
        Keys.onReturnPressed: event => {
            if (!event.isAutoRepeat)
                inspector.controller.setTrackMuted(track, !checked)
        }
        Keys.onEnterPressed: event => {
            if (!event.isAutoRepeat)
                inspector.controller.setTrackMuted(track, !checked)
        }
        onToggled: inspector.controller.setTrackMuted(track, checked)
        onActiveFocusChanged: if (activeFocus) inspector.reveal(control)
        indicator: Rectangle {
            x: 2
            y: (control.height - height) / 2
            width: 16
            height: 16
            radius: 3
            color: control.checked ? inspector.accentColor : "#171b21"
            border.color: control.visualFocus ? inspector.textColor : inspector.borderColor
            border.width: control.visualFocus ? 2 : 1
            InspectorText {
                anchors.centerIn: parent
                visible: control.checked
                text: "✓"
                color: "#102421"
            }
        }
        contentItem: InspectorText {
            leftPadding: 24
            verticalAlignment: Text.AlignVCenter
            color: control.enabled ? inspector.textColor : inspector.mutedColor
            text: control.text
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 2

        PeakMeter {
            objectName: "audioPeakLeft"
            channel: "L"
            peak: inspector.controller.audioPeakLeft
        }
        PeakMeter {
            objectName: "audioPeakRight"
            channel: "R"
            peak: inspector.controller.audioPeakRight
        }
        InspectorText {
            objectName: "audioClippingIndicator"
            Layout.fillWidth: true
            readonly property bool clipping: inspector.controller.audioClipping
            text: clipping ? qsTr("Przesterowanie") : qsTr("Brak przesterowania")
            color: clipping ? "#ff9d90" : inspector.mutedColor
        }

        Flickable {
            id: scroller
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: width
            contentHeight: settings.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            Controls.ScrollBar.vertical: Basic.ScrollBar {}

            ColumnLayout {
                id: settings
                width: Math.max(0, scroller.width - 10)
                enabled: inspector.canEdit
                spacing: 3

                ColumnLayout {
                    Layout.fillWidth: true
                    visible: inspector.musicSelected
                    spacing: 3

                    RowLayout {
                        Layout.fillWidth: true
                        InspectorText {
                            Layout.fillWidth: true
                            font.weight: Font.DemiBold
                            text: qsTr("Ściszanie muzyki")
                        }
                        InspectorText {
                            visible: inspector.appliedDucking > 0
                            color: inspector.mutedColor
                            text: qsTr("Wł.")
                            Accessible.name: qsTr("Ściszanie muzyki jest włączone")
                        }
                        AudioButton {
                            objectName: "duckingEnable"
                            Layout.fillWidth: false
                            Layout.minimumWidth: 54
                            visible: inspector.appliedDucking === 0
                            text: qsTr("Włącz")
                            Accessible.description: qsTr("Włącz ściszanie. Przy 0 dB zastosuj 12 dB.")
                            onClicked: inspector.applyDucking(true)
                        }
                    }

                    GridLayout {
                        columns: 2
                        columnSpacing: 4
                        rowSpacing: 3
                        Layout.fillWidth: true

                        InspectorText { Layout.fillWidth: true; text: qsTr("Tłumienie (dB)") }
                        DuckingField {
                            id: duckingAmount
                            objectName: "duckingAmount"
                            inputMethodHints: Qt.ImhFormattedNumbersOnly
                            Accessible.name: qsTr("Tłumienie muzyki w decybelach")
                            Accessible.description: qsTr("Od 0 do 30 dB. Zero wyłącza efekt. Enter zatwierdza, Escape przywraca zapisane wartości.")
                        }
                        InspectorText { Layout.fillWidth: true; text: qsTr("Narastanie (ms)") }
                        DuckingField {
                            id: duckingAttack
                            objectName: "duckingAttack"
                            inputMethodHints: Qt.ImhDigitsOnly
                            Accessible.name: qsTr("Czas narastania ściszania w milisekundach, od 5 do 500")
                        }
                        InspectorText { Layout.fillWidth: true; text: qsTr("Powrót (ms)") }
                        DuckingField {
                            id: duckingRelease
                            objectName: "duckingRelease"
                            inputMethodHints: Qt.ImhDigitsOnly
                            Accessible.name: qsTr("Czas powrotu głośności w milisekundach, od 50 do 2000")
                        }
                    }

                    InspectorText {
                        id: duckingErrorText
                        Layout.fillWidth: true
                        visible: text.length > 0
                        wrapMode: Text.Wrap
                        color: "#ffb5ad"
                        text: inspector.duckingInputError
                        Accessible.role: Accessible.AlertMessage
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        AudioButton {
                            objectName: "duckingApply"
                            text: qsTr("Zastosuj")
                            onClicked: inspector.applyDucking(false)
                        }
                        AudioButton {
                            objectName: "duckingClear"
                            text: qsTr("Resetuj")
                            Accessible.description: qsTr("Ustaw 0 dB, 80 ms narastania i 400 ms powrotu.")
                            onClicked: inspector.commitDucking(0, inspector.defaultDuckingAttack,
                                inspector.defaultDuckingRelease)
                        }
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    visible: !!inspector.audioClip.clipId
                    spacing: 3

                    RowLayout {
                        Layout.fillWidth: true
                        InspectorText {
                            Layout.fillWidth: true
                            font.weight: Font.DemiBold
                            text: qsTr("Redukcja szumów")
                        }
                        InspectorText {
                            text: inspector.appliedNoise > 0 ? qsTr("%1%").arg(
                                (100 * inspector.appliedNoise).toLocaleString(Qt.locale("pl_PL"), "f",
                                    Number.isInteger(100 * inspector.appliedNoise) ? 0 : 1))
                                : qsTr("Wył.")
                            Accessible.name: qsTr("Zastosowana redukcja szumów — %1").arg(text)
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Basic.Slider {
                            id: noiseStrength
                            objectName: "noiseStrength"
                            Layout.fillWidth: true
                            implicitHeight: 23
                            from: 0
                            to: 100
                            stepSize: 1
                            snapMode: Basic.Slider.SnapAlways
                            value: inspector.noiseDraft
                            focusPolicy: Qt.StrongFocus
                            Accessible.name: qsTr("Siła redukcji szumów w procentach")
                            Accessible.description: qsTr("Strzałki zmieniają siłę. Enter zatwierdza.")
                            onMoved: inspector.noiseDraft = value
                            onActiveFocusChanged: if (activeFocus) inspector.reveal(noiseStrength)
                            Keys.onShortcutOverride: event => {
                                if (event.key === Qt.Key_Left || event.key === Qt.Key_Right
                                        || (event.key === Qt.Key_Escape
                                            && inspector.noiseDraft !== inspector.appliedNoise * 100))
                                    event.accepted = true
                            }
                            Keys.onPressed: event => {
                                if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
                                    inspector.noiseDraft = event.key === Qt.Key_Home ? 0 : 100
                                    event.accepted = true
                                }
                            }
                            Keys.onEscapePressed: inspector.noiseDraft = inspector.appliedNoise * 100
                            Keys.onReturnPressed: event => { if (!event.isAutoRepeat) inspector.applyNoise() }
                            Keys.onEnterPressed: event => { if (!event.isAutoRepeat) inspector.applyNoise() }
                            palette.highlight: inspector.accentColor
                        }
                        InspectorText {
                            Layout.minimumWidth: 38
                            horizontalAlignment: Text.AlignRight
                            text: qsTr("%1%").arg(Math.round(inspector.noiseDraft))
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 4
                        AudioButton {
                            id: noiseApply
                            objectName: "noiseApply"
                            enabled: !!inspector.audioClip.clipId && (inspector.appliedNoise === 0
                                || inspector.noiseDraft !== inspector.appliedNoise * 100)
                            text: inspector.appliedNoise === 0 ? qsTr("Włącz") : qsTr("Zastosuj")
                            Accessible.description: qsTr("Zatwierdź siłę. Przy włączaniu z 0% użyj poprzedniej siły lub 50%.")
                            onClicked: inspector.applyNoise()
                        }
                        AudioButton {
                            objectName: "noiseClear"
                            enabled: inspector.appliedNoise > 0 || inspector.noiseDraft > 0 || inspector.previousNoise > 0
                            text: qsTr("Resetuj")
                            Accessible.description: qsTr("Ustaw siłę redukcji szumów na 0% i wyczyść porównanie.")
                            onClicked: inspector.clearNoise()
                        }
                    }

                    AudioButton {
                        id: noiseBypass
                        objectName: "noiseBypass"
                        enabled: !!inspector.audioClip.clipId && (inspector.appliedNoise > 0 || inspector.previousNoise > 0)
                        text: inspector.appliedNoise > 0 ? qsTr("Odsłuch bez redukcji") : qsTr("Odsłuch z redukcją")
                        Accessible.description: qsTr("Przełącza redukcję w podglądzie filmu i projekcie. Skrót Ctrl+Shift+M.")
                        onClicked: inspector.toggleNoise()
                    }
                }

                GridLayout {
                    columns: 2
                    columnSpacing: 4
                    rowSpacing: 3
                    Layout.fillWidth: true
                    visible: !!inspector.audioClip.clipId

                    InspectorText { Layout.fillWidth: true; text: qsTr("Głośność (dB)") }
                    AudioField {
                        id: gainField
                        objectName: "audioGainField"
                        Accessible.name: qsTr("Głośność klipu w decybelach")
                        Accessible.description: qsTr("Od −60 do +12 dB")
                    }
                    InspectorText { Layout.fillWidth: true; text: qsTr("Narastanie (s)") }
                    AudioField {
                        id: fadeInField
                        objectName: "audioFadeInField"
                        Accessible.name: qsTr("Czas narastania w sekundach")
                    }
                    InspectorText { Layout.fillWidth: true; text: qsTr("Zanikanie (s)") }
                    AudioField {
                        id: fadeOutField
                        objectName: "audioFadeOutField"
                        Accessible.name: qsTr("Czas zanikania w sekundach")
                    }
                }

                AudioButton {
                    objectName: "audioApplyButton"
                    visible: !!inspector.audioClip.clipId
                    text: qsTr("Zastosuj")
                    onClicked: inspector.submit()
                }

                InspectorText {
                    id: audioEditErrorText
                    objectName: "audioEditError"
                    Layout.fillWidth: true
                    visible: text.length > 0
                    wrapMode: Text.Wrap
                    text: inspector.controller.audioEditError
                    color: "#ffb5ad"
                    Accessible.role: Accessible.AlertMessage
                }
                VideoInspector {
                    audioMode: true
                    Layout.fillWidth: true
                    controller: inspector.controller
                    textColor: inspector.textColor
                    mutedColor: inspector.mutedColor
                    borderColor: inspector.borderColor
                    accentColor: inspector.accentColor
                    onRevealControl: control => inspector.reveal(control)
                }
                InspectorText {
                    Layout.fillWidth: true
                    visible: !inspector.audioClip.clipId
                    wrapMode: Text.Wrap
                    color: inspector.mutedColor
                    text: qsTr("Zaznacz klip, aby ustawić jego dźwięk.")
                }
                InspectorText {
                    Layout.fillWidth: true
                    font.weight: Font.DemiBold
                    text: qsTr("Wycisz ścieżki")
                }
                MuteSwitch {
                    id: muteOriginal
                    objectName: "muteOriginalTrack"
                    track: ClipModel.Original
                    text: qsTr("Dźwięk filmu")
                }
                MuteSwitch {
                    objectName: "muteMusicTrack"
                    track: ClipModel.Music
                    text: qsTr("Muzyka")
                }
                MuteSwitch {
                    objectName: "muteVoiceTrack"
                    track: ClipModel.Voice
                    text: qsTr("Lektor")
                }
            }
        }
    }
}
