# Montaż Filmów na Windows x64

## Pierwszy film

1. Uruchom lokalny instalator na swoim koncie Windows. Otwórz **Montaż Filmów** z menu Start. Trzymaj nagrania i projekty we własnym folderze poza katalogiem instalacji.
2. W bibliotece kliknij **Importuj** i wybierz lokalne nagrania. W **Format projektu** sprawdź rozdzielczość i liczbę klatek na sekundę.
3. Kliknij dwukrotnie nagranie, żeby otworzyć **Źródło**. Strzałkami w lewo i prawo znajdź pierwszą klatkę i naciśnij **I**. Na ostatniej naciśnij **O**. Obie klatki wejdą do filmu. Kliknij **Dodaj zakres na oś**. Dla całego kolejnego ujęcia użyj **Dodaj na koniec**.
4. Przełącz podgląd na **Film**. Spacja włącza i zatrzymuje odtwarzanie. Aby przeciąć ujęcie, zaznacz je, ustaw kursor w miejscu cięcia i wybierz **Podziel**. Cofaj zmiany przez **Ctrl+Z**, ponawiaj przez **Ctrl+Y**.
5. Zaznacz klip, aby zmienić jego tempo, głośność lub wygląd we właściwościach. Sprawdź przejścia między ujęciami. Na osobnych ścieżkach możesz dodać muzykę, lektora i napisy.
6. Zapisz projekt przez **Ctrl+S**. Plik `.montaz` przechowuje decyzje montażowe i odwołania do nagrań. Przy przenoszeniu lub tworzeniu kopii zapasowej zabierz też wszystkie źródła. Jeżeli zmienisz ich położenie, po otwarciu projektu wskaż właściwe pliki ponownie.
7. Wybierz **Wtop**, żeby zachować wygląd napisów w obrazie, **Osobny SRT**, żeby zapisać ich tekst i czasy obok filmu, albo **Pomiń**. Kliknij **Eksportuj MP4** i podaj nową, krótką nazwę w lokalnym folderze. Przy osobnych napisach także nazwa pliku SRT musi być wolna. Po zakończeniu sprawdź obraz i dźwięk w gotowym MP4.

## Jak przyciąć lub przenieść ujęcie

- **Podwójne kliknięcie krawędzi klipu** otwiera precyzyjne przycinanie. Strzałkami przesuń wybraną krawędź o klatkę. Możesz też wpisać numery pierwszej i ostatniej klatki. Odsłuchaj okolice cięcia spacją. Zatwierdź przez **Enter** lub anuluj przez **Esc**. We właściwościach możesz wrócić do **Początku** albo **Końca** klipu.
- **Q** usuwa część przed kursorem i zachowuje wskazaną klatkę. **W** usuwa końcówkę wraz ze wskazaną klatką. Na głównej ścieżce obrazu kolejne ujęcia dosuwają się do cięcia. Niezależna muzyka i lektor pozostają na swoich miejscach.
- **Delete** pozostawia lukę. **Shift+Delete** domyka lukę na głównej ścieżce obrazu. Zaznacz kilka klipów przez **Ctrl+klik**, żeby razem je przenieść lub usunąć. Przy przeciąganiu **Alt** wyłącza przyciąganie.
- **Ctrl+C** kopiuje pojedynczy klip, **Ctrl+V** wkleja go przy kursorze filmu, **Ctrl+D** tworzy duplikat. Operacje obejmują powiązany dźwięk. Dodatkowe polecenia znajdziesz pod prawym przyciskiem myszy i w menu **Edycja**.

## Zdjęcia, warstwy i ruch

1. Zaimportuj JPG lub PNG. Zdjęcie trwa domyślnie 5 sekund. Statyczny PNG może mieć przezroczyste tło. Limit zdjęcia wynosi 64 MiB i 16 777 216 pikseli, do 8192 pikseli na bok.
2. Na głównej ścieżce V1 umieść film. Ustaw kursor, wybierz zdjęcie lub film w bibliotece i użyj **V2/V3**. V3 przykrywa V2, a V2 przykrywa V1. Dodatkowe warstwy zawierają sam obraz. Dźwięk dodaj osobno.
3. Zaznacz nakładkę i wybierz **Pozycja, skala i obrót**. Dla małego obrazu w rogu zmniejsz skalę i przesuń środek. Punkt (0, 0) oznacza środek kadru. Dodatnie X przesuwa w prawo, dodatnie Y w dół.
4. Aby animować ruch, w **Klatkach kluczowych** ustaw pozycję i skalę na początku i wybierz **Zapisz punkt**. Przejdź do późniejszej klatki i zapisz drugi punkt. Gotowy zoom zastępuje punkty. Po ich wyczyszczeniu wracają wartości bazowe.

**Przejście** ustaw na styku sąsiednich ujęć V1. Trwa od 0,1 do 5 sekund i zachowuje długość filmu. Wybierz przenikanie, przesuwanie w lewo, rozmycie z przenikaniem albo sam dźwięk. Przy przejściu dźwiękowym pierwsze ujęcie cichnie do zera przy cięciu, drugie narasta od zera.

**Wstecz** odwraca też powiązany dźwięk, co wymaga tempa 1×. Odłączona ścieżka audio zachowuje swój kierunek. **Zamroź klatkę** wstawia na V1 nieme ujęcie o długości od 0,1 do 60 sekund. Wybierz miejsce poza aktywnym napisem i nakładkami.

## Korekcja i analiza obrazu

- We właściwościach klipu wybierz **Filtry obrazu**. Ustaw ekspozycję, nasycenie i temperaturę albo załaduj tablicę kolorów 3D w formacie `.cube` o boku od 2 do 65. Przytrzymaj **Przed / po**, żeby porównać obraz. Tablica kolorów jest zapisywana w projekcie. Duże tablice mogą zbliżyć plik do limitu 32 MiB.
- Przy drganiach wybierz **Stabilizuj obraz**. Reguluj siłę, obserwując brzegi kadru. Stabilizacja koryguje przesunięcia w poziomie i pionie.
- Aby wyciąć osobę z tła, umieść ujęcie na V2 nad zdjęciem lub filmem. Użyj **Usuń tło** albo **Ctrl+Shift+B**. Wybierz tryb osoby lub jednolitego koloru. Obejrzyj krawędzie włosów i ruch dłoni. Analiza osoby odbywa się lokalnie na CPU.
- W menu **Edycja** wybierz **Wykryj sceny**, ustaw czułość i minimalną długość, uruchom analizę i zaznacz proponowane cięcia. Przy zbyt wielu cięciach zmniejsz czułość. Wykrywanie scen i ciszy działa na fragmentach do 30 minut.
- W **Śledź obiekt** obrysuj wyraźny szczegół na pierwszej klatce. Uruchom analizę i sprawdź, czy obiekt pozostał rozpoznany. Zastosuj wynik do ruchu kadru lub nakładki.
- **Kadruj do pionu** pozwala przejrzeć kadr stały lub automatyczny przed zastosowaniem. Śledzenie i kadrowanie obsługują ujęcia do 120 sekund i 7200 klatek. **Format 9:16 zmienia cały projekt**, a wyliczony ruch dotyczy zaznaczonego ujęcia V1. Aby zachować wariant poziomy, najpierw użyj **Zapisz jako**.

## Mowa, muzyka i napisy

1. Z biblioteki dodaj muzykę i lektora na ich osobne ścieżki. Zaznacz klip audio, otwórz **Dźwięk** i zacznij od wyrównania głośności.
2. **Ctrl+Shift+N** otwiera redukcję szumów. W otwartym panelu **Ctrl+Shift+M** przełącza efekt. Zwiększaj siłę stopniowo i odsłuchaj zwłaszcza końcówki słów.
3. Zaznacz klip muzyki i użyj **Ctrl+Shift+D**, aby ustawić ściszanie pod lektorem. Steruje nim poziom dźwięku ścieżki **Lektor**. Głośne tło też może wywołać ściszenie.
4. W **Edycja → Wykryj ciszę** sprawdź próg, minimalny czas i marginesy. Przejrzyj wykryte fragmenty i zdecyduj, czy przesuwać kolejne ujęcia. Zrób to przed dodaniem napisów i nakładek, bo cięcia naruszające ich synchronizację mogą być niedostępne.
5. Zaznacz nagranie z mową i otwórz menu ścieżki **Napisy → Rozpoznaj mowę po polsku**. Rozpoznawanie działa lokalnie. Pojedynczy analizowany fragment może trwać do 30 minut. Sprawdź propozycje, szczególnie nazwy własne i czasy, potem wybierz **Dodaj napisy**. W tym samym menu możesz wczytać lub zapisać SRT.

## Jak znaleźć skrót

Naciśnij **F1** lub kliknij **Skróty** na górnym pasku. Wpisz nazwę czynności, kombinację klawiszy lub słowo bez polskich znaków, np. „sciszania”. Klawiszem **Tab** przejdź do listy, przewijaj ją strzałkami albo **Page Up** i **Page Down**. **Esc** zamyka pomoc i przywraca poprzedni fokus. Wróć z pełnego ekranu do edytora przed otwarciem pomocy.

## Panele i pełny ekran

Przeciągnij pionowy uchwyt obok biblioteki lub właściwości albo poziomy uchwyt nad osią czasu. Z klawiatury wybierz uchwyt przez **Tab** i zmień rozmiar strzałkami. W trakcie przeciągania **Esc** anuluje ruch. **Resetuj układ** przywraca ustawienia domyślne. Program pamięta wymiary oddzielnie od projektu w lokalnym pliku `ui-layout.json`. Gdy okno jest małe, ogranicza szerokości paneli i skraca część etykiet.

Wybierz **Źródło** lub **Film** i naciśnij **F11** albo kliknij **Pełny ekran**. Spacja włącza lub wstrzymuje odtwarzanie. Strzałki w lewo i prawo przesuwają obraz o klatkę. **Home** przechodzi na początek, a **End** na koniec po ustaleniu liczby klatek. Porusz myszą, żeby pokazać sterowanie. Wróć do edytora przez **Esc**, **F11** lub przycisk wyjścia.

## Gdy podgląd się zacina

Zmniejsz jakość podglądu albo skorzystaj z proxy. Przy dokładnym ustawianiu klatki aplikacja odczytuje oryginał, więc przejście do odległej klatki 4K może chwilę potrwać. Jeśli akceleracja powoduje problemy, sprawdź pracę na CPU.

## Eksport jednego filmu lub kilku wariantów

Rozmiar i liczbę klatek ustaw w **Format projektu**. Dla poziomego filmu 4K UHD wybierz 3840 × 2160. Przed eksportem sprawdź proporcje obrazu, napisy i dźwięk. Zmniejszenie jakości podglądu nie zmniejsza rozdzielczości eksportu.

| Wybór | Kiedy go użyć |
|---|---|
| H.264 | Domyślny MP4 SDR. Zacznij od niego, jeśli nie znasz wymagań odtwarzacza. |
| HEVC | Film SDR dla urządzenia obsługującego H.265. |
| AV1 | Film SDR dla odbiorcy z dekoderem AV1. Kodowanie na procesorze może długo trwać. |
| HEVC HDR | Zachowanie PQ lub HLG z materiału HDR. Obowiązują warunki poniżej. |

Zostaw koder **Auto**, aby aplikacja dobrała sposób eksportu. **CPU** wymusza procesor. **NVIDIA** wymaga sprzętowej obsługi danego kodeka. **D3D11/NVENC** to dodatkowy tryb dla zgodnych projektów i kart. Jeśli wybrany tryb sprzętowy jest niedostępny, sprawdź komunikat i wybierz **Auto** lub **CPU**.

### Kilka wersji tego samego montażu

1. Wciśnij **Ctrl+Shift+E**. Wybierz kodek, koder i napisy. Kliknij **Dodaj MP4** i wskaż wolną nazwę pliku.
2. Zamknij panel, zmień np. format projektu lub treść napisu i dodaj kolejny wariant pod inną nazwą. Każde zadanie zachowuje stan montażu z chwili dodania. Nagrania pozostają na dysku, więc do końca eksportu nie przenoś ich ani nie podmieniaj.
3. Ustaw kolejność przyciskami **Wyżej** i **Niżej**. Kliknij **Uruchom**. Zaznacz wiersz, żeby odczytać pełną ścieżkę i ewentualny komunikat błędu. Po błędzie jednego zadania program przechodzi do kolejnego.
4. **Wstrzymaj po bieżącym** pozwala dokończyć aktualny film. Anulować można bieżący eksport lub całą kolejkę. Zamknięcie panelu pozwala pracować dalej. **Po zamknięciu programu lista znika.** Mieści do 32 zadań wraz z zakończonymi. **Wyczyść zakończone** zwalnia miejsce na liście.

## Film HDR z telefonu lub kamery

Po imporcie sprawdź, czy aplikacja rozpoznała **PQ** lub **HLG**. Podgląd korzysta z oryginału i przelicza jasność oraz kolory do SDR Rec.709 na procesorze. Nie pokazuje pełnej jasności ekranu HDR. Zwykłe opcje H.264, HEVC i AV1 zapisują SDR. Wybierz je, jeśli chcesz łączyć PQ z HLG, użyć efektów albo wtopić napisy.

Aby zachować HDR, umieść na V1 wyłącznie progresywne nagrania YUV co najmniej 10-bitowe oznaczone BT.2020 NCL, wszystkie PQ albo wszystkie HLG. Możesz ciąć ujęcia i zmieniać rozdzielczość projektu. Usuń zdjęcia, przejścia, dodatkowe warstwy obrazu, transformacje, stabilizację i efekty. Wybierz **HEVC HDR**, koder **Auto** lub **CPU**, a dla aktywnych napisów **Osobny SRT** albo **Pomiń**. Te same ustawienia znajdziesz w kolejce pod **Ctrl+Shift+E**.

Wynikiem jest MP4 HEVC Main10 4:2:0 BT.2020 w zakresie ograniczonym z transferem PQ lub HLG. Kodowanie odbywa się na CPU. Plik nie przenosi statycznych informacji o monitorze masteringowym i poziomach światła. Edytor odrzuca eksport HEVC HDR po wykryciu dynamicznych metadanych HDR w klatkach. Przed przekazaniem filmu sprawdź wynik na docelowym ekranie HDR.

## Projekty starszego edytora

Zachowaj oryginalny plik i źródła. Po otwarciu starego projektu wybierz **Zapisz jako** i nadaj kopii osobną nazwę. Starszy edytor może odmówić odczytu projektu z nowymi funkcjami, np. warstwami V2 i V3. Nie zmieniaj ręcznie numeru schematu w pliku. Zapisany projekt nie zawiera kolejki eksportów ani ustawień rozmiaru paneli.

Po przeniesieniu materiałów użyj **Wskaż plik**. Skopiowane nagranie może uzyskać nowy identyfikator pliku nawet przy identycznej zawartości. Sprawdź ostrzeżenia we właściwościach, uruchom ponownie stabilizację dla takiego ujęcia i w razie potrzeby odtwórz zamrożenie. Do czasu ponownej analizy obraz może być wyświetlany i eksportowany bez tej korekcji.

Kopia odzyskiwania pomaga po przerwaniu pracy. Jeśli inny program zmienił plik projektu pod pierwotną ścieżką, edytor może pominąć powiązaną kopię przy odzyskiwaniu. Przed większą zmianą montażu zapisz własną kopię projektu.

## Gdy brakuje lokalnego modelu

Rozpoznawanie polskiej mowy wymaga plików z podkatalogu `whisper`, a wycinanie osoby wymaga modelu i biblioteki w `segmentation`. Zachowaj komplet folderów instalacji. W razie błędu maski osoby sprawdź komunikat podglądu. Eksport jest blokowany, żeby przypadkowo nie ujawnić tła. Po przywróceniu kompletu plików uruchom edytor ponownie.

## Ponowna instalacja

Zapisz projekt i zamknij edytor. W ustawieniach aplikacji Windows odinstaluj **Montaż Filmów**. Po ponownej instalacji kliknij **Otwórz** i wybierz zachowany plik `.montaz`. Zachowaj również nagrania aż do zakończenia pracy nad filmem.

Przykład 12-sekundowego montażu z dwoma ujęciami opisuje [Film kontrolny](SCENARIUSZ.md).
