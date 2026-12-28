# Film kontrolny T53

Próba z 27 grudnia 2026 r. na Windows x64, wydanie Release. Numery klatek w tym dokumencie zaczynają się od 1. Materiał pochodzi z lokalnego generatora próbek. Wszystkie dźwięki są tonami syntetycznymi.

## Jak odtworzyć montaż

1. Zaimportuj A.mp4, B.mp4 i music.wav. W oknie „Format projektu” dopasuj profil do pierwszego pliku. Sprawdź 640 × 360 i 30 kl./s.
2. W źródle A ustaw I na klatce 31, O na 90. Dodaj zakres na oś, po nim całe B. W B ustaw tempo 0,5× dla pary obrazu i dźwięku oraz szarość 1 przy kontraście 1 i jasności 0.
3. Na ścieżce Muzyka umieść pierwsze 12 s music.wav od początku projektu. Ustaw −12 dB i wyciszenie końcowe 1 s. Na ścieżce Lektor umieść pierwszą sekundę audio z A w przedziale 4–5 s z poziomem −6 dB.
4. Dodaj „Zażółć gęślą jaźń” na dole obrazu od 1 do 3 s. Zapisz projekt, zamknij go i wczytaj ponownie. Wprowadź zmianę, cofnij ją, ponów i cofnij jeszcze raz.
5. Wyeksportuj do dwóch nowych nazw MP4. Za pierwszym razem wtop napis, za drugim wybierz osobny SRT.

## Pomiar po ponownym otwarciu

Test `story_media` porównał cały odczytany projekt z zapisanym stanem. Zmienił intensywność szarości B na 0,5 i po sprawdzeniu historii przywrócił 1. Podgląd był pikselowo zgodny z renderem CPU na klatkach 30, 31, 60, 61, 90 i 91. Największy ze średnich błędów bezwzględnych RGB na tych klatkach po kompresji wyniósł 1,024 na 255.

| Kontrola | MP4 z wtopieniem | MP4 z osobnym SRT |
|---|---|---|
| Obraz | H.264, 640 × 360, 360 klatek, 30 kl./s | Tak samo |
| Dźwięk | AAC stereo 48 kHz, 576 000 ramek PCM | Tak samo |
| Czas obu strumieni | Początek 0 s, koniec 12 s | Początek 0 s, koniec 12 s |
| Tło | Czerwone 1–60, szare 61–360 | Tak samo |
| Napis | Klatki 31–90, minimum 591 wykrytych pikseli na klatkę | Brak w obrazie, jeden wpis SRT od 00:00:01,000 do 00:00:03,000 |

Test sprawdził PTS i tło w punkcie (320, 100) na każdej klatce. Dla szarości dopuszczał różnicę kanałów do 5 na 255. W jednolitym kadrze piksel napisu wykrywał przy sumie różnic kanałów od tła powyżej 90. Poza zakresem tekstu oraz w całym filmie z osobnym SRT żaden piksel nie przekroczył tego progu. Treść SRT porównano znak po znaku.

### Dźwięk po dekodowaniu

Amplitudy liniowe w oknach 200 ms wyśrodkowanych w podanych chwilach. Zaokrąglone wyniki obu kanałów w obu eksportach CPU były zgodne.

| Środek okna | Muzyka 220 Hz | A lub lektor 440 Hz | B 880 Hz |
|---|---:|---:|---:|
| 0,5 s | 0,02219 | 0,08837 | <0,00001 |
| 3,5 s | 0,02220 | 0,00003 | 0,08821 |
| 4,5 s | 0,02220 | 0,04430 | 0,08822 |
| 10,5 s | 0,02220 | — | 0,08823 |
| 11,8 s | 0,00445 | 0,00002 | 0,08824 |

Spowolnione B zachowało ton 880 Hz. W ostatnim oknie poziom muzyki spadł do około 20% wcześniejszej amplitudy, a poziom B pozostał stabilny. Kreska oznacza brak pomiaru tej składowej.

Wyniki próby kontrolerów zapisano w `build/evidence/T53-integration-test.txt`. Pliki `story.montaz`, `burn.mp4`, `sidecar.mp4` i `sidecar.srt` są w `build/test-output/story/607a7893-8ee0-4c32-a959-2f7782de66c3/`.

## Oddzielna próba w oknie

W widocznym oknie 1100 × 700 przy 100% test `story_window` wykonał montaż zdarzeniami myszy i klawiatury Qt Test. Do obsługi plików użył okien Windows należących do procesu testowego. Kontrola ręczna obejmowała przegląd zrzutów i pomiarów. Wejście do aplikacji było zautomatyzowane.

W tej próbie przycięcie dźwięku wykonano przez podział i usunięcie końcówki. Najpierw należy zaznaczyć klip, potem ustawić kursor na linijce, bo samo zaznaczenie przesuwa kursor. Po zamknięciu okna i odczycie `historia.montaz` w nowym oknie test zmienił tempo B na 1×. Przyciski Cofnij, Ponów, Cofnij przywróciły pełny stan kontrolny z tempem 0,5×.

Tryb Auto wybrał kodowanie NVIDIA. Zdekodowano całe `wtopiony.mp4` i `osobny.mp4`. Każdy zawierał 360 klatek i 576 000 ramek PCM po dekodowaniu. Obie ścieżki trwały 12 s. Czasy, barwy, pomiary tonów i granice tekstu zgadzały się z próbą CPU. Wtopienie dało minimum 604 piksele tekstu w zakresie 31–90 i zero poza nim. W wariancie z `osobny.srt` było zero wykrytych pikseli tekstu. Niezależne `ffprobe -count_frames` oraz `ffmpeg -xerror` dla obu plików zakończyły się kodem 0.

Log `build/evidence/T53-window6-test.txt` wskazuje katalog `build/test-output/story-window/a7aed3c3-e921-42e1-bf2d-5ca9deacaa44/`. Obok wyników i raportów FFmpeg są zrzuty 01–14. Obrazy 09a–09d pokazują granice tekstu, 10 i 11 przejście między ujęciami, a 13 i 14 wynik obu eksportów. Każde uruchomienie tworzy nowy katalog z unikalną nazwą.
