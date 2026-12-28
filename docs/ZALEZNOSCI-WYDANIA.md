# Zależności wydania Windows x64

Repozytorium zawiera kod edytora. Pakiet binarny 1.0.0-rc.1 służy do lokalnego odbioru. Nie jest częścią repozytorium.

## Źródła i warianty

| Składnik | Wersja i zastosowanie | Podstawa identyfikacji i źródło |
|---|---|---|
| Montaż Filmów | Release x64, C++20, Qt Quick, D3D11 | Kod lokalny w `src`, `qml` i `shaders`. Numer kandydata do wydania to 1.0.0-rc.1. |
| Qt | 6.8.3, MSVC 2022 x64. Biblioteki Qt Base, Qt Declarative, Qt Multimedia i Qt SVG, importy QML, wtyczki oraz tłumaczenia według manifestu. | [Archiwum Qt 6.8.3](https://download.qt.io/archive/qt/6.8/6.8.3/), [źródła Qt](https://code.qt.io/cgit/qt/), ślady pobrania w [DEPENDENCIES.md](DEPENDENCIES.md). |
| FFmpeg | Gyan 9.1 full shared x64. Aplikacja używa avcodec 63, avformat 63, avutil 61, avfilter 12, swscale 10 i swresample 7. | [Archiwum Gyan](https://www.gyan.dev/ffmpeg/builds/packages/ffmpeg-9.1-full_build-shared.7z), [suma archiwum](https://www.gyan.dev/ffmpeg/builds/packages/ffmpeg-9.1-full_build-shared.7z.sha256), [rewizja FFmpeg z README dostawcy](https://github.com/FFmpeg/FFmpeg/commit/74e4393595). |
| Microsoft Visual C++ | Biblioteki wykonawcze x64 z lokalnego zestawu Visual Studio 2022. | Katalog `VC/Redist/MSVC` instalacji Visual Studio. [Zasady redystrybucji Microsoft](https://learn.microsoft.com/en-us/cpp/windows/redistributing-visual-cpp-files?view=msvc-170). |
| Windows i GPU | Direct3D 11, DXGI, dźwięk Windows. Dekodowanie sprzętowe i NVENC zależą od adaptera i sterownika. | System i sterownik komputera docelowego. W testach RTX 4070, sterownik NVIDIA 621.01. Sterownik pozostaje poza pakietem. |

Weryfikacja pobranego archiwum FFmpeg dała SHA-256 `6bc6f09cd4379ed914489728044c1e0115861a9d47f7a1c07d71b8bec02708d7`. Wersje i licencje ustalano na podstawie dostarczonych plików, wyników `ffmpeg -L` i `-buildconf` oraz wykazów SPDX z `deps/qt/6.8.3/msvc2022_64/sbom`.

## Dodatkowe składniki do wspólnego pakietu

Zestaw plików potrzebny dla rozpoznawania mowy i wycinania osoby rozszerza historyczny pakiet opisany w T66. Dane modeli po przygotowaniu znajdują się na dysku. Podczas pracy narzędzia korzystają z lokalnych plików.

| Folder przy programie | Wymagana zawartość | Pochodzenie |
|---|---|---|
| `whisper` | `whisper-cli.exe`, `whisper-cli-avx2.exe`, `ggml-small-q5_1.bin`, cztery pliki LICENSE dla whisper.cpp, OpenAI Whisper, miniaudio i stb_vorbis | [Kod whisper.cpp](https://github.com/ggml-org/whisper.cpp/tree/a8d002cfd879315632a579e73f0148d06959de36) i [model small-q5_1](https://huggingface.co/ggerganov/whisper.cpp/blob/0b364b566045a405be7225ee1e415a073e04da77/ggml-small-q5_1.bin) |
| `segmentation` | `onnxruntime.dll`, `human_segmentation_pphumanseg_2023mar.onnx`, pliki LICENSE dla ONNX Runtime i PP-HumanSeg oraz ThirdPartyNotices ONNX Runtime | [ONNX Runtime 1.20.1 x64](https://github.com/microsoft/onnxruntime/releases/tag/v1.20.1) i [model OpenCV PP-HumanSeg](https://huggingface.co/opencv/human_segmentation_pphumanseg/tree/e876e63603f6c65c1a22576bfd5fc7c07ecf9eb9) |

Skrypty [prepare-whisper.ps1](../scripts/prepare-whisper.ps1) i [prepare-segmentation.ps1](../scripts/prepare-segmentation.ps1) wskazują konkretne źródła i oczekiwane sumy kontrolne. Archiwa i model pobiera się przy przygotowaniu środowiska. Warianty programu Whisper są budowane lokalnie. Podczas kontroli pakietu należy porównać obie binarki z wynikami tej budowy. Pliki nagłówkowe, biblioteka importowa .lib oraz obraz testowy astronautki są przeznaczone tylko do budowy i testów.

| Model | SHA-256 |
|---|---|
| Whisper | `ae85e4a935d7a567bd102fe55afc16bb595bdb618e11b2fc7591bc08120411bb` |
| PP-HumanSeg | `552d8a984054e59b5d773d24b9b12022b22046ceb2bbc4c9aaeaceb36a9ddf24` |

Eksport SDR korzysta m.in. z libx264, libx265 i libaom lub odpowiedniego kodera NVIDIA. HEVC HDR używa libx265 z obsługą Main10. Sprawdzenie kompletności informacji o komponentach zewnętrznych biblioteki Gyan, w tym x265 i libaom, pozostaje częścią przygotowania do ewentualnej publicznej dystrybucji.

## Decyzje przed ewentualną dystrybucją

- **FFmpeg i kodeki.** Lokalny wariant zawiera m.in. libx264 i został zbudowany z `--enable-gpl --enable-version3 --enable-shared`. Plik LICENSE zawiera GNU GPL v3, a program podaje GPL v3 lub nowszą. Przed dystrybucją ustalić zgodność licencji edytora i wszystkich składników z tym wariantem. Wybrać sposób dostarczenia odpowiadających źródeł, opcji budowy i informacji licencyjnych, w tym dla bibliotek zewnętrznych. Sam identyfikator rewizji FFmpeg nie obejmuje całego zestawu Gyan. Oddzielnie ocenić kwestie patentowe H.264, HEVC i AAC dla planowanych rynków. [Informacje projektu FFmpeg](https://ffmpeg.org/legal.html).
- **Qt.** Dla Core, Gui, Qml, Quick, Multimedia, QWindowsMediaPlugin i Svg pole `licenseConcluded` w dostarczonych SPDX wymienia alternatywy LicenseRef-Qt-Commercial, LGPL-3.0-only, GPL-2.0-only i GPL-3.0-only. Nie potwierdzono licencji komercyjnej. Wybrać wariant, sprawdzić każdy dodatkowy moduł, import QML, tłumaczenie i komponent zewnętrzny. Przygotować komplet wymaganych tekstów, informacji o źródłach, zmianach i sposobie wymiany bibliotek. [Licencjonowanie Qt 6.8](https://doc.qt.io/qt-6.8/licensing.html).
- **Microsoft.** Potwierdzić uprawnienie do rozpowszechniania każdego składnika z listą REDIST używanego Visual Studio i właściwymi warunkami Windows SDK. Ustalić sposób dostarczania aktualizacji bezpieczeństwa bibliotek lokalnych.
- **Wydanie.** Uzupełnić dane wydawcy, wersję, licencję własnego kodu, sposób podpisania i aktualizacji. Przed udostępnieniem sprawdzić kompletność wykazu zależności oraz warunki ich dystrybucji. Raport techniczny nie potwierdza uzyskania uprawnień do publikacji.

## Odbiór pakietu 27 grudnia 2026 r.

Uruchomiono `& .\scripts\check.ps1`, następnie `& .\scripts\package.ps1`. Pierwszy skrypt buduje Release, drugi korzysta z gotowego EXE i `windeployqt --release --qmldir qml` ze wskazaniem lokalnego katalogu QML. Każda próba ma osobny katalog. Do odbioru użyto `build/package/Release c8ee993a-2c54-4930-a973-b2b263d1ee31`. Wstępny katalog `packaging/local` został odrzucony z powodu modyfikacji danych PE kopii DLL. Nie używać go do instalacji.

Pakiet zawiera `WERSJE.json`, `SHA256SUMS.txt`, `licenses/FFmpeg-LICENSE`, `licenses/FFmpeg-README.txt` i wykazy SPDX dla Qt Base, Declarative, Multimedia i SVG. Manifest obejmuje pliki poza sobą. Raport `T66-package-audit.txt` wskazuje 102 pliki PE x64. W kontroli nie wykryto lokalnych ścieżek do projektu ani profilu w UTF-8 i UTF-16LE. Skrypt nie przenosi projektów, nagrań, konfiguracji dewelopera ani kopii odzyskiwania. Pliki DLL są kopiowane bez usuwania danych PE. Skrypt wyłącza poprawianie ścieżek w DLL Qt, a plik `qt.conf` wskazuje na lokalne moduły QML i wtyczki.

- Wersje DLL Gyan ze sprawdzonego procesu to avcodec 63.24.100, avformat 63.16.100, avutil 61.19.100, avfilter 12.8.100, swscale 10.5.100 i swresample 7.6.100. Biblioteki Qt miały wersję 6.8.3.0, a MSVCP140 14.44.35211.0. Wszystkie pochodziły z katalogu pakietu. Qt Multimedia użyło `multimedia/windowsmediaplugin.dll`. Wyłączono wdrażanie `ffmpegmediaplugin.dll` i drugiego zestawu FFmpeg 7.1 dostarczanego przez Qt.
- Kompilator `fxc.exe` z Windows SDK 10.0.26100.0 przygotował kod DXBC dla videoVertex, videoPixel, videoOutputs, compositeVertex i compositePixel. Sprawdzono bajty w EXE po zwykłej i osobnej czystej budowie. Kod obu shaderów wierzchołków jest identyczny. Program nie importuje bezpośrednio D3DCompiler. Narzędzie Qt dołączyło D3Dcompiler_47.dll w wersji 6.3.9600.16384 i ostrzegło o braku dxcompiler.dll oraz dxil.dll. W przetestowanym wariancie D3D11 aplikacja działała. Nie sprawdzono alternatywnego renderera D3D12.
- Próbę przeprowadzono w rzeczywistym oknie `MontazFilmow.exe` z katalogu ze spacją. PATH procesu zawierał tylko katalog Windows i System32. Wczytano kopię syntetycznego projektu T53. Szczyt sygnału sesji audio procesu wyniósł 0,1044. Auto wybrał NVENC z RAM. Film H.264 640 × 360 ma 360 klatek i 12 s, a AAC stereo 48 kHz także 12 s. Pełne dekodowanie zewnętrznym FFmpeg z opcją `-xerror` zakończyło się poprawnie. W pierwszej udanej próbie potrzebne było ponowne wpisanie ścieżki po zainicjowaniu okna zapisu przez Windows.
- Logi w `build/evidence` obejmują `T66-check2.txt` (154/154), `T66-clean-build3.txt`, `T66-exe-resources-check2.txt`, `T66-exe-imports.txt`, `T66-package.txt` i `T66-acceptance6.txt`. Pliki `modules.json`, `ffprobe.json`, zrzuty, projekt i wynik są w `build/test-output/package-acceptance/1804b80d-601a-4d27-bbe5-69e80b426d8b`. Próbę wykonano na komputerze deweloperskim. Czysty system jest osobnym kryterium T67.
- Po dopracowaniu oczekiwania na gotowość systemowych okien plików kolejne uruchomienie `scripts/test-package.ps1` przeszło bez ręcznej ingerencji. Dowody w `T66-acceptance8.txt` i `build/test-output/package-acceptance/25697c31-1bb6-4320-a5bd-5a76f64c122d`. W `T66-manifest-verify.txt` zweryfikowano 1402/1402 wpisów SHA-256 bez brakujących i nadmiarowych plików.
