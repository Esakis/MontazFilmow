<img src="assets/MontazFilmow.svg" alt="" width="80" align="left">

# Montaż Filmów

Polski edytor wideo dla Windows x64. Projekt jest napisany w C++20 i QML. Do dekodowania i eksportu używa FFmpeg. Wersja **1.0.0-rc.1** jest kandydatem do odbioru. Repozytorium zawiera kod źródłowy, testy i skrypty budowy. Modele, biblioteki i instalator są przygotowywane lokalnie.

## Pierwszy montaż

Zaimportuj nagranie, otwórz je dwukrotnym kliknięciem i ustaw początek oraz koniec klawiszami **I** i **O**. Kliknij **Dodaj zakres na oś**. W widoku **Film** możesz przyciąć zaznaczone ujęcie klawiszami **Q** i **W**, a potem wyeksportować MP4. **F1** otwiera wyszukiwarkę skrótów.

[Instrukcja obsługi](docs/INSTRUKCJA.md) · [Przykładowy montaż](docs/SCENARIUSZ.md) · [Zależności i źródła modeli](docs/ZALEZNOSCI-WYDANIA.md)

## Funkcje

- Montaż na osi czasu, edycja powiązanego dźwięku, zdjęcia, dwie dodatkowe warstwy graficzne, przejścia i klatki kluczowe.
- Korekcja kolorów, LUT 3D, stabilizacja, śledzenie obiektu, kadrowanie pionowe i usuwanie tła.
- Odszumianie, automatyczne ściszanie muzyki pod głosem, napisy z lokalnego modelu Whisper i eksport SRT.
- Kopie robocze, podgląd D3D11, kolejka eksportu, H.264, HEVC i AV1. Dostępność NVENC zależy od karty i sterownika. Eksport HDR ma ograniczenia opisane w instrukcji.

## Budowa na Windows x64

Wymagane są Visual Studio 2022 z MSVC dla x64 i Windows SDK z fxc, CMake 3.24 lub nowsze, Ninja, Qt 6.8.3 dla MSVC 2022 z Qt Quick i Multimedia oraz współdzielony FFmpeg 9.1 z nagłówkami i bibliotekami importowymi. W pliku `local.paths.psd1` ustaw katalogi Qt i FFmpeg zgodnie z `local.paths.example.psd1`. Poniższe polecenia uruchom w PowerShell ze środowiskiem deweloperskim x64. Skrypty przygotowania pobierają sprawdzane sumami kontrolnymi zależności modeli.

```powershell
.\scripts\prepare-whisper.ps1
.\scripts\prepare-segmentation.ps1
$cfg = Import-PowerShellDataFile .\local.paths.psd1
$qt = (Resolve-Path $cfg.QtRoot).Path
$ff = (Resolve-Path $cfg.FFmpegRoot).Path
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$qt" "-DFFMPEG_ROOT=$ff" -DBUILD_TESTING=OFF
cmake --build build/release --target MontazFilmow --parallel 6
.\scripts\package.ps1 -Mode Package
```

Skrypt pakowania tworzy osobny katalog w `build/package` z programem, bibliotekami, modelami, instrukcją i manifestem SHA-256. Do zbudowania instalatora potrzebny jest również Inno Setup 6. Przed rozpowszechnianiem binariów sprawdź warunki licencji zależności.

## Stan weryfikacji

**Wszystkie 262 testy regresji przeszły co najmniej raz** w serii prób wersji Release na Windows x64 z kartą RTX 4070. Wynik obejmuje kilka przebiegów po poprawkach. W dwóch pełnych przebiegach zaliczono odpowiednio 261 i 260 testów z 262. Każdy przypadek, który nie przeszedł w jednym z nich, zakończył się powodzeniem w drugim.

Po tej serii dodano ikonę aplikacji. Osobno sprawdzono wszystkie 10 rozmiarów ikony w zainstalowanym EXE i instalatorze oraz zgodność 1406 plików instalacji z manifestem SHA-256.

Odbiór na czystym Windows x64 pozostaje otwarty. W części pomiarów odtwarzania 1080p60 wystąpiły przerwy w rejestrowaniu wyświetlonych klatek. Przed otwarciem starszego projektu warto zachować kopię pliku i nagrań.
