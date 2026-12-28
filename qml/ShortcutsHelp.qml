pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts

Basic.Dialog {
    id: help
    objectName: "shortcutsHelpDialog"
    title: qsTr("Skróty")
    required property color surfaceColor
    required property color fieldColor
    required property color textColor
    required property color mutedColor
    required property color borderColor
    required property color accentColor

    anchors.centerIn: parent
    width: Math.min(640, parent ? parent.width - 32 : 640)
    height: Math.min(552, parent ? parent.height - 32 : 552)
    padding: 16
    modal: true
    focus: true
    closePolicy: Basic.Popup.CloseOnEscape
    font.family: "Segoe UI"
    font.pixelSize: 14
    palette.window: surfaceColor
    palette.windowText: textColor
    palette.base: fieldColor
    palette.text: textColor
    palette.placeholderText: mutedColor
    palette.button: fieldColor
    palette.buttonText: textColor
    palette.highlight: accentColor
    palette.highlightedText: fieldColor

    readonly property var groups: [
        { title: qsTr("Montaż"), rows: [
            [qsTr("I / O"), qsTr("Ustaw początek lub koniec zakresu źródła na bieżącej klatce")],
            [qsTr("S"), qsTr("Podziel zaznaczony klip lub napis przy kursorze")],
            [qsTr("Q"), qsTr("Usuń fragment przed kursorem i zachowaj klatkę kursora. Luka domyka się tylko na głównej ścieżce obrazu. Klipy na niezależnych ścieżkach pozostają na miejscu.")],
            [qsTr("W"), qsTr("Usuń fragment od klatki kursora włącznie. Luka domyka się tylko na głównej ścieżce obrazu. Klipy na niezależnych ścieżkach pozostają na miejscu.")],
            [qsTr("Ctrl+C"), qsTr("Kopiuj zaznaczony klip")],
            [qsTr("Ctrl+V"), qsTr("Wklej skopiowany klip przy kursorze filmu")],
            [qsTr("Ctrl+D"), qsTr("Duplikuj zaznaczony klip")],
            [qsTr("Delete"), qsTr("Usuń zaznaczenie z pozostawieniem luki")],
            [qsTr("Shift+Delete"), qsTr("Usuń zaznaczony klip lub grupę klipów. Domknij luki po usuniętych fragmentach głównej ścieżki obrazu.")],
            [qsTr("Ctrl+Z / Ctrl+Y"), qsTr("Cofnij lub ponów zmianę")],
            [qsTr("Enter"), qsTr("Zatwierdź przycięcie")],
            [qsTr("Esc"), qsTr("Anuluj przycinanie lub przesuwanie albo wyczyść zaznaczenie"), "Escape"],
            [qsTr("Ctrl+Enter"), qsTr("Dodaj do zaznaczenia klip z fokusem klawiatury na osi czasu lub go odznacz. Powiązany obraz i dźwięk tworzą jeden element zaznaczenia.")],
            [qsTr("Shift+← / →"), qsTr("Przesuń niezależny klip audio o 10 ms, gdy ma fokus"), "Shift+Left Shift+Right"]
        ] },
        { title: qsTr("Odtwarzanie i nawigacja"), rows: [
            [qsTr("Spacja"), qsTr("Odtwórz lub wstrzymaj podgląd. Przy przycinaniu odtwórz wokół cięcia"), "Space"],
            [qsTr("← / →"), qsTr("Przejdź do poprzedniej lub następnej klatki. Przy przycinaniu przesuń krawędź"), "Left Right"],
            [qsTr("Home / End"), qsTr("Przejdź na początek lub koniec podglądu w trybie pełnoekranowym")],
            [qsTr("← / →"), qsTr("Przewiń oś czasu, gdy jej pasek przewijania ma fokus"), "Left Right"],
            [qsTr("Home / End"), qsTr("Przewiń do początku lub końca osi czasu, gdy pasek przewijania ma fokus")],
            [qsTr("Page Up / Page Down"), qsTr("Przewiń oś czasu o szerokość widoku, gdy pasek przewijania ma fokus"), "PgUp PgDn"],
            [qsTr("Menu / Shift+F10"), qsTr("Otwórz menu kontekstowe osi czasu lub klipu")],
            [qsTr("Tab / Shift+Tab"), qsTr("Przejdź do następnej lub poprzedniej kontrolki")]
        ] },
        { title: qsTr("Projekt i eksport"), rows: [
            [qsTr("Ctrl+S"), qsTr("Zapisz projekt")],
            [qsTr("Ctrl+Shift+E"), qsTr("Otwórz kolejkę eksportów")],
            [qsTr("Esc"), qsTr("Zwiń otwarte szczegóły eksportu"), "Escape"],
            [qsTr("Ctrl+Home / Ctrl+End"), qsTr("Przejdź do początku lub końca szczegółów eksportu, gdy raport ma fokus")]
        ] },
        { title: qsTr("Panele i podgląd"), rows: [
            [qsTr("F1"), qsTr("Otwórz pomoc ze skrótami")],
            [qsTr("F11"), qsTr("Włącz lub wyłącz pełnoekranowy podgląd")],
            [qsTr("Esc"), qsTr("Wyjdź z pełnoekranowego podglądu lub zamknij pomoc"), "Escape"],
            [qsTr("← / → lub ↑ / ↓"), qsTr("Zmień rozmiar panelu, gdy separator ma fokus"), "Left Right Up Down"],
            [qsTr("Ctrl+Shift+B"), qsTr("Otwórz ustawienia usuwania tła zaznaczonego klipu wideo")],
            [qsTr("Ctrl+Enter"), qsTr("Zastosuj ustawienia w oknie usuwania tła")],
            [qsTr("Ctrl+Shift+N"), qsTr("Przejdź do ustawień redukcji szumów zaznaczonego klipu audio")],
            [qsTr("Ctrl+Shift+M"), qsTr("Przełącz redukcję szumów w otwartym panelu dźwięku")],
            [qsTr("Ctrl+Shift+D"), qsTr("Przejdź do ustawień ściszania zaznaczonego klipu muzyki")]
        ] },
        { title: qsTr("Mysz i modyfikatory"), rows: [
            [qsTr("Kółko myszy"), qsTr("Przewiń oś czasu w poziomie")],
            [qsTr("Ctrl+kółko myszy"), qsTr("Zmień skalę osi czasu w miejscu wskazania")],
            [qsTr("Ctrl+klik"), qsTr("Dodaj kliknięty klip na osi czasu do zaznaczenia lub go odznacz. Powiązany obraz i dźwięk tworzą jeden element zaznaczenia.")],
            [qsTr("Shift+przeciągnięcie"), qsTr("Upuść obraz na osi czasu bez wstawiania między klipy")],
            [qsTr("Alt+przeciągnięcie"), qsTr("Wyłącz przyciąganie podczas przesuwania klipu lub jego krawędzi")],
            [qsTr("Podwójne kliknięcie"), qsTr("Otwórz źródło z biblioteki lub wyjdź z pełnoekranowego podglądu")]
        ] }
    ]

    function searchKey(value) {
        return value.toLowerCase().normalize("NFD").replace(/[\u0300-\u036f]/g, "")
            .replace(/ł/g, "l").replace(/\s+/g, "")
    }

    readonly property var matchingGroups: {
        const query = searchKey(search.text)
        const filterGroups = matches => groups.map(group => ({
            title: group.title,
            rows: group.rows.filter(matches)
        })).filter(group => group.rows.length > 0)

        if (query) {
            const exactGroups = filterGroups(row => searchKey(row[0]) === query
                || row[0].split("/").some(key => searchKey(key) === query)
                || (row[2] && row[2].split(/\s+/).some(key => searchKey(key) === query)))
            if (exactGroups.length === 1 && exactGroups[0].rows.length === 1)
                return exactGroups
        }

        return filterGroups(row => row.some(value => searchKey(value).includes(query)))
    }

    onAboutToShow: {
        search.clear()
        results.contentY = 0
    }
    onOpened: search.forceActiveFocus(Qt.ShortcutFocusReason)

    background: Rectangle {
        radius: 8
        color: help.surfaceColor
        border.color: help.borderColor
    }

    component HelpText: Basic.Label {
        color: help.textColor
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
    }

    contentItem: ColumnLayout {
        spacing: 10
        Keys.onEscapePressed: help.close()

        Basic.TextField {
            id: search
            objectName: "shortcutsSearch"
            Layout.fillWidth: true
            implicitHeight: 34
            leftPadding: 10
            rightPadding: 10
            placeholderText: qsTr("Szukaj po nazwie lub klawiszach")
            Accessible.name: placeholderText
            KeyNavigation.tab: results
            KeyNavigation.backtab: closeButton
            onTextChanged: results.contentY = 0

            background: Rectangle {
                radius: 5
                color: help.fieldColor
                border.width: search.activeFocus ? 2 : 1
                border.color: search.activeFocus ? help.accentColor : help.borderColor
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: 5
            color: help.fieldColor
            border.width: results.activeFocus ? 2 : 1
            border.color: results.activeFocus ? help.accentColor : help.borderColor

            Flickable {
                id: results
                anchors.fill: parent
                anchors.margins: 3
                clip: true
                activeFocusOnTab: true
                Accessible.name: qsTr("Lista skrótów")
                Accessible.role: Accessible.Pane
                KeyNavigation.tab: closeButton
                KeyNavigation.backtab: search
                contentWidth: width
                contentHeight: groupsColumn.height + 16
                flickableDirection: Flickable.VerticalFlick
                boundsBehavior: Flickable.StopAtBounds

                Keys.onPressed: event => {
                    const end = Math.max(0, contentHeight - height)
                    let position = contentY
                    switch (event.key) {
                    case Qt.Key_Up: position -= 32; break
                    case Qt.Key_Down: position += 32; break
                    case Qt.Key_PageUp: position -= height; break
                    case Qt.Key_PageDown: position += height; break
                    case Qt.Key_Home: position = 0; break
                    case Qt.Key_End: position = end; break
                    default: return
                    }
                    cancelFlick()
                    contentY = Math.max(0, Math.min(end, position))
                    event.accepted = true
                }

                Basic.ScrollBar.vertical: Basic.ScrollBar {
                    id: scrollbar
                    focusPolicy: Qt.NoFocus
                    policy: Basic.ScrollBar.AsNeeded
                }

                ColumnLayout {
                    id: groupsColumn
                    x: 10
                    y: 8
                    width: Math.max(0, results.width - scrollbar.width - 20)
                    spacing: 12

                    HelpText {
                        Layout.fillWidth: true
                        visible: !help.matchingGroups.length
                        text: qsTr("Brak pasujących skrótów.")
                        Accessible.role: Accessible.AlertMessage
                    }

                    Repeater {
                        model: help.matchingGroups
                        delegate: ColumnLayout {
                            id: group
                            required property var modelData
                            Layout.fillWidth: true
                            spacing: 6

                            HelpText {
                                Layout.fillWidth: true
                                text: group.modelData.title
                                color: help.accentColor
                                font.weight: Font.DemiBold
                                Accessible.role: Accessible.Heading
                            }

                            Repeater {
                                model: group.modelData.rows
                                delegate: RowLayout {
                                    id: entry
                                    required property var modelData
                                    Layout.fillWidth: true
                                    spacing: 12

                                    HelpText {
                                        Layout.preferredWidth: 168
                                        Layout.alignment: Qt.AlignTop
                                        text: entry.modelData[0]
                                        font.weight: Font.DemiBold
                                    }
                                    HelpText {
                                        Layout.fillWidth: true
                                        text: entry.modelData[1]
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        Basic.Button {
            id: closeButton
            Layout.alignment: Qt.AlignRight
            implicitHeight: 34
            text: qsTr("Zamknij")
            KeyNavigation.tab: search
            KeyNavigation.backtab: results
            Keys.onReturnPressed: help.close()
            Keys.onEnterPressed: help.close()
            onClicked: help.close()

            background: Rectangle {
                radius: 5
                color: closeButton.down ? "#2a4946" : closeButton.hovered ? "#293e3e" : "#242b33"
                border.width: closeButton.visualFocus ? 2 : 1
                border.color: closeButton.visualFocus ? help.textColor : help.accentColor
            }
        }
    }
}
