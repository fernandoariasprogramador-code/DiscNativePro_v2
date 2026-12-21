## Display OLED ampliado en platos DDJ-200 con Título y Artista (`Ddj200ConsoleComponent::JogWidget`)

### Cambios implementados

- **[Ddj200ConsoleComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/Ddj200ConsoleComponent.cpp#L97-L445)**:
  - Ampliado el radio del display OLED central (`kCenterPlatterFactor = 0.51f`, desde `0.36f` de `platterR`), ajustando proporcionalmente surcos (`0.72f/0.64f/0.56f`), cuñas especulares, inicio de aguja (`0.96f * centerR`) y ubicación centrada de `- SEARCH +` / `-        +` (`0.63f * platterR`).
  - Añadido `resolveOledTrackLabels()` + caché `oledTextCache` (HiDPI, re-renderizada solo al cambiar pista, artista, BPM o tamaño): muestra **artista** (si existe y no es genérico `"Artista Local"`/`"Local Artist"`, parseando `"Artista - Título"` cuando falta tag ID3), **título del tema** (hasta 2 líneas centradas) y **BPM** dentro del área circular recortada.
  - `checkOledMetadataChanged()` refresca el OLED incluso estando el plato en pausa si cambia la pista o llega el BPM asíncrono.

### Verificación

- **Compilación Release (`cmake --build build --config Release --target DiscNativePro autodj_test`)**: **0 errores, 0 warnings** en `Ddj200ConsoleComponent.cpp`.
- **`autodj_test.exe`**: ejecutado en verde tras la última edición.

## Display OLED ampliado en platos DDJ-200 con Título y Artista (`Ddj200ConsoleComponent::JogWidget`)

### Cambios implementados

- **[Ddj200ConsoleComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/Ddj200ConsoleComponent.cpp#L97-L445)**:
  - Ampliado el radio del display OLED central (`kCenterPlatterFactor = 0.51f`, desde `0.36f` de `platterR`), ajustando proporcionalmente surcos (`0.72f/0.64f/0.56f`), cuñas especulares, inicio de aguja (`0.96f * centerR`) y ubicación centrada de `- SEARCH +` / `-        +` (`0.63f * platterR`).
  - Añadido `resolveOledTrackLabels()` + caché `oledTextCache` (HiDPI, re-renderizada solo al cambiar pista, artista, BPM o tamaño): muestra **artista** (si existe y no es genérico `"Artista Local"`/`"Local Artist"`, parseando `"Artista - Título"` cuando falta tag ID3), **título del tema** (hasta 2 líneas centradas) y **BPM** dentro del área circular recortada.
  - `checkOledMetadataChanged()` refresca el OLED incluso estando el plato en pausa si cambia la pista o llega el BPM asíncrono.

### Verificación

- **Compilación Release (`cmake --build build --config Release --target DiscNativePro autodj_test`)**: **0 errores, 0 warnings** en `Ddj200ConsoleComponent.cpp`.
- **`autodj_test.exe`**: ejecutado en verde tras la última edición.


## Optimización y mejora visual de Ondas Horizontales — Fase 1 + Fase 2 (`ScrollingWaveform`, `OverviewWaveform` y `DeckPlayer`)

### Cambios implementados
- **[DeckPlayer.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.cpp#L521-L534)**:
  - Elevada la resolución del análisis completo secuencial (`computeFullOverview`) de `8.000` a **`24.000` puntos** (3× densidad horizontal sin lecturas extra de disco) para transientes nítidos en zoom alto.
- **[WaveformPositionSmoother.h](file:///d:/Nacho%20DEV/DJ/src/ui/WaveformPositionSmoother.h)**:
  - Nuevo suavizador temporal compartido sobre reloj HiRes (`speed = 1 + pitchPercent/100 + pitchBend`) que elimina escalones por tamaño de búfer/stretcher con *snap* inmediato en *seek*/cue/scratch.
- **[ScrollingWaveform.h](file:///d:/Nacho%20DEV/DJ/src/ui/ScrollingWaveform.h)** y **[ScrollingWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/ScrollingWaveform.cpp)**:
  - Caché LRU por *tiles* HiDPI (`kTileWidthPx = 512`, máx. `12` tiles/deck) invalidada por duración, firma de picos/archivo, escala, altura, zoom, modo espejo y `WaveformTheme`.
  - Render a `1.0 px` con `samplePeaksForPixel()` (*max-pooling* por rango o interpolación en zoom alto), silencios limpios (`< 0.008f`), envolvente + núcleo RMS interior brillante y desplazamiento subpíxel vía `drawImageTransformed`.
  - Beatgrid subpíxel (`fillRect` en coordenadas `float`) y regla superior/inferior ordenada evitando superposición con badges `1`/`2` y el medidor `FASE`.
- **[OverviewWaveform.h](file:///d:/Nacho%20DEV/DJ/src/ui/OverviewWaveform.h)** y **[OverviewWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/OverviewWaveform.cpp#L394-L530)**:
  - Caché HiDPI `waveCache` con *max-pooling* por píxel y `fillRectList` (4 lotes en vez de ~1.500 `fillRect` por cuadro; en zoom `1x` se dibuja con 1 único `drawImage`), silencios limpios `< 0.008f` y núcleo RMS brillante tanto horizontal como vertical.
- Actualizados [README.md](file:///d:/Nacho%20DEV/DJ/README.md#L23-L25), [audio.md](file:///d:/Nacho%20DEV/DJ/.agents/cache/audio.md#L11) y [ui.md](file:///d:/Nacho%20DEV/DJ/.agents/cache/ui.md#L6-L7).

### Verificación
- **Compilación Release (`cmake --build build --config Release --target DiscNativePro autodj_test`)**: **0 errores** y **0 warnings** en los archivos tocados.
- **`autodj_test.exe`**: `ALL AUTODJ & PORTABLE CACHE TESTS PASSED`.
