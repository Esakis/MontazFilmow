# T39 — scenariusz prób relink

`tests/tst_relink.cpp` zapisuje dane w osobnych katalogach UUID pod `build/test-output/relink` i używa wyłącznie próbek testowych. Program FFmpeg otrzymuje `-n`.

- `inspectAndReplace` zapisuje projekt z dwoma użyciami A, przenosi kopię, wczytuje projekt, odrzuca brakujący plik, materiał bez audio i zbyt krótki, a następnie sprawdza aktualizację jednej referencji bez zmian kompozycji.
- `controllerComposition` sprawdza stan czystości, blokadę eksportu, błędy wskazania bez zmiany historii, przywrócenie, podgląd obu użyć, PCM, Undo/Redo, eksport i jego dekodowanie oraz zapis i ponowne otwarcie. Porównanie pomija tylko sesyjny `fileStamp`.
- `unusedMissingExport` wykonuje eksport mimo brakującego nieużywanego źródła i dekoduje obraz i dźwięk. `staleResponse` zmienia dokument przed odpowiedzią operacji. `replaceCachedPreview` porównuje obraz i PCM po zamianie A na B.
- `trimmedRange` przycina indeksowany klip do klatek 31–120, zapisuje go, przenosi źródło i sprawdza dekodowane numery po ponownym wskazaniu.
- `windowWorkflow` otwiera okno 1100 × 700 przy skalach 100% i 125%, zapisuje projekt, przenosi kopię A, sprawdza znacznik w bibliotece i dwie pary na osi, anuluje wybór, odrzuca plik bez audio i przywraca podgląd. Zrzuty przedstawiają wyłącznie okno testowe. Natywny dialog jest wyszukiwany po identyfikatorze procesu testowego.

W CTest `relink_core` oraz `relink_ui_100` i `relink_ui_125` zapisują osobne wyniki Qt; próby okien korzystają z blokady `montaz_window`.
