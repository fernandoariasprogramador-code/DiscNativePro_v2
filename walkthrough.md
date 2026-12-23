## Reescritura del Subsistema de Stems con Spleeter 4-Stems ONNX (CPU Puro, 100 % en RAM / Cero Caché en Disco)

### Arquitectura y cambios implementados
- **[SpleeterStemEngine.h](file:///d:/Nacho%20DEV/DJ/src/services/SpleeterStemEngine.h)**, **[SpleeterStemEngine.cpp](file:///d:/Nacho%20DEV/DJ/src/services/SpleeterStemEngine.cpp)** y **[tools/stems_probe/main.cpp](file:///d:/Nacho%20DEV/DJ/tools/stems_probe/main.cpp)**:
  - Motor único Spleeter 4-Stems sobre ONNX Runtime en **CPU puro** (`ORT_ENABLE_ALL`, `DisableCpuMemArena()`, 4–6 hilos, cero DirectML, cero escritura en disco) usando los modelos `Best-Practice/spleeter-4stems-onnx` (`{vocals,drums,bass,other}.wide.fp16.onnx`, ~78.7 MB en `models/spleeter4/`).
  - Pipeline exacto STFT (`N_FFT=4096`, `HOP=1024`, ventana Hann periódica, `PAD=3072`, `T=512` frames por split ≈ `11.89 s`), máscara ratio suave sobre los 4 stems con extensión `average` e iSTFT a `44100 Hz` estéreo.
- **Eliminación completa del stack heredado**:
  - Eliminados `TwoStemEngine.{h,cpp}`, `OnnxStemEngine.{h,cpp}`, `StemCacheHelpers.h`, `SharedTwoStemSession`, DirectML/fallback, modos `HYB`/`2S`/`SEP...`, `origin44`/`tail+head`, escritura FLAC/WAV de caché, poda LRU y claves `stems.backend`/`stems.maxCacheMb`/`stemsMode`/`automix.useVocalStems` (ignoradas sin error si ya existen en `settings.json`).
- **[StemSeparationService.h](file:///d:/Nacho%20DEV/DJ/src/services/StemSeparationService.h)** y **[StemSeparationService.cpp](file:///d:/Nacho%20DEV/DJ/src/services/StemSeparationService.cpp)**:
  - Trabajador único que atiende `RamJobRequest` prioritariamente desde el split del cursor del deck activo, libera las 4 sesiones ONNX tras `30 s` de inactividad (`releaseSessions()`), expone `downloadMissingModelsAsync()` y limpia carpetas heredadas obsoletas (`stems/`, `stems2/`, `stems_spleeter/`).
- **[DeckPlayer.h](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.h)**, **[DeckPlayer.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.cpp)**, **[AudioEngine.h](file:///d:/Nacho%20DEV/DJ/src/audio/AudioEngine.h)**, **[AudioEngine.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/AudioEngine.cpp)** y **[AutomixTransitionEngine.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/AutomixTransitionEngine.cpp)**:
  - Almacenamiento efímero `Int16StereoStem[4]` en RAM (`<= 900 s` por pista), nunca auto-iniciado al cargar pista o escanear carpetas (`loadFile()`/`unloadFile()` abortan e inmediatamente liberan memoria).
  - Ruta RT-safe única en `getNextAudioBlock()` a `44100.0` Hz (compatible con salida `48000 Hz`), con crossover complementario de 3 vías (`disc::stems::ComplementaryDrumCrossover` a `180 Hz`/`3500 Hz`), `LinearSmoothedValue<float>` (`15–20 ms`), mutes MIDI/pads (`VOC/DRM/BAS/OTH`) y crossfade `stemsMixSmoother` (`15 ms`). Automix nunca inicia separaciones en frío.
- **UI, Telemetría y Empaquetado**:
  - Selectores `▼` en **[ChannelStripComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/ChannelStripComponent.cpp)** y **[Ddj200ConsoleComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/Ddj200ConsoleComponent.cpp)** con badge limpio (`apagado` / `12%..99%` / `4S`), fila unificada en **[DeckComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/DeckComponent.cpp)**, fila única `Worker Spleeter 4S` + `RAM Stems 4S` en **[PerfMonitorComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/PerfMonitorComponent.cpp)**, estado individual de los 4 `.onnx` + nota *"Procesamiento 100 % en RAM · No guarda copias en disco"* en **[SettingsModalComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/SettingsModalComponent.cpp)**, y empaquetado de `models/spleeter4/*.wide.fp16.onnx` (excluyendo `stems_probe`) en **[CMakeLists.txt](file:///d:/Nacho%20DEV/DJ/CMakeLists.txt)**, **[build-windows.yml](file:///d:/Nacho%20DEV/DJ/.github/workflows/build-windows.yml)**, **[release.yml](file:///d:/Nacho%20DEV/DJ/.github/workflows/release.yml)**, **[installer.iss](file:///d:/Nacho%20DEV/DJ/installer/windows/installer.iss)** e **[build-appimage.sh](file:///d:/Nacho%20DEV/DJ/installer/linux/build-appimage.sh)**.

### Métricas reales medidas (`stems_probe.exe` + `DiscNativePro.exe --diag-stems` sobre MP3 real `181.86 s`)
- **Invariante STFT/iSTFT (`float32`)**: **`-139.313 dB`** (requisito `< -110 dB`).

| Variante (`Best-Practice/spleeter-4stems-onnx`) | Peso total (4 archivos) | `initMs` | Split 1 (`11.89 s`) | Promedio split | Tiempo total (`181.86 s`) | Velocidad | Pico RAM (RSS) | Invariante `sum - mix` | RMS (`vocals / drums / bass / other`) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| **`wide.fp16.onnx` (seleccionada)** | `78.7 MB` | `390.6–390.8 ms` | `749.1–787.8 ms` | `580.8–622.8 ms` | `9.60–10.26 s` | **`17.72–18.95x`** | `580.6–581.4 MB` | `-138.48 dB` | `0.04220 / 0.02595 / 0.02698 / 0.03235` |
| **`wide.onnx` (FP32)** | `157.3 MB` | `352.2 ms` | `780.9 ms` | `606.1 ms` | `9.98 s` | `18.22x` | `580.2 MB` | `-138.47 dB` | `0.04220 / 0.02594 / 0.02697 / 0.03235` |

- **E2E `DeckPlayer` @ `48000 Hz` (`--diag-stems`, `1` y `2` decks simultáneos)**:
  - **1 deck activo**: primera respuesta cubierta al cursor en **`1448.0 ms`** (`1.45 s`), contraste `VOCALS=-1.0` (`rms=0.02240`) vs `+1.0` (`rms=0.05350`), RAM de buffers `122.5 MB`, proceso total `RSS_1deck = 452.2 MB`.
  - **2 decks simultáneos en RAM**: buffers `245.0 MB` (`2 × 122.5 MB`), proceso total **`RSS_2decks = 578.4 MB`**, y `freedBytesRemaining = 0` tras `unloadFile()`.
  - **Disco**: **0 MB** en caché de stems (`%APPDATA%\DiscNativePro\` solo contiene `bin`, `models`, `Thumbnails`, `WebView2Profile`).

### Verificación
- **Compilación Release (`DiscNativePro`, `autodj_test`, `stems_probe`)**: **0 errores, 0 warnings** en los archivos tocados.
- **`autodj_test.exe`**: `ALL AUTODJ & PORTABLE CACHE TESTS PASSED` (incluye invariante `< -110 dB`, `DeckPlayer` @ `48000 Hz`, contraste `VOCALS`/`KICK`, barridos sin clics, liberación `stemRamBytes == 0` y 0 archivos de stems en disco).
- **Empaquetado Windows**: validada la presencia de `onnxruntime.dll`, `onnxruntime_providers_shared.dll` y los 4 `.wide.fp16.onnx`.


## Ondas de Alta Definición (1 px) + Modo de Color RGB Mezclado (estilo VirtualDJ)

### Cambios implementados
- **[DeckPlayer.h](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.h)** y **[DeckPlayer.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.cpp)**:
  - Etapa 1 rápida (`2.000` pts) mantenida intacta; etapa 2 escalada a resolución proporcional a la duración (`jlimit(8000, 90000, round(durSec * 150.0))` ≈ `150 pts/s`).
  - `computeFullOverview` separa `mono` en 3 bandas reales mediante 2 filtros LPF Butterworth complementarios (`200 Hz` y `3000 Hz`: graves `<= 200 Hz`, medios `200..3000 Hz`, agudos `> 3000 Hz`) preservando el pico máximo real por bin en `peaksLow`, `peaksMid`, `peaksHigh` y la envolvente total en `peaksTotal` (`getPeaksTotal()`), sin suavizados que borren transitorios.
- **[WaveformTheme.h](file:///d:/Nacho%20DEV/DJ/src/services/WaveformTheme.h)** y **[WaveformTheme.cpp](file:///d:/Nacho%20DEV/DJ/src/services/WaveformTheme.cpp)**:
  - Añadido preset `VirtualDjRgb`, persistencia en `settings.json` (`waveform.rgbBlended` / `waveform.rgbBlended1` / `waveform.rgbBlended2`, default `false`), contador atómico `getRevision()` para refresco en vivo y función `computeBlendedRgbColour(low, mid, high)` (gamma `0.75f`, rojos/rosas en graves, verdes/amarillos en medios, azules/cianes en agudos, blanco brillante en impactos de 3 bandas y brillo mínimo legible sobre `#0B0D12`).
- **[SettingsModalComponent.h](file:///d:/Nacho%20DEV/DJ/src/ui/SettingsModalComponent.h)** y **[SettingsModalComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/SettingsModalComponent.cpp)**:
  - Añadido botón `RGB Mezclado (VirtualDJ)` / `Blended RGB (VirtualDJ)` en pestaña Diseño (rejilla 2×2 de presets por bandeja, tooltip bilingüe `LanguageManager::trUtf8()` y entrada en `setupSearchIndex()`).
- **[ScrollingWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/ScrollingWaveform.cpp)**, **[VerticalWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/VerticalWaveform.cpp)**, **[OverviewWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/OverviewWaveform.cpp)** y **[GridEditorComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/GridEditorComponent.cpp)**:
  - Renderizado alineado a `1.0f px` con *max-pooling* exacto por píxel, núcleo central luminoso, batching con `RectangleList` (`fillRectList`) para presets clásicos y color por barra `computeBlendedRgbColour` en modo RGB Mezclado; detección de `WaveformTheme::getRevision()` para actualización inmediata incluso con decks en pausa.
- **[autodj_test.cpp](file:///d:/Nacho%20DEV/DJ/tools/autodj_test/autodj_test.cpp#L1584-L1606)**:
  - Añadidas 5 aserciones unitarias sobre `WaveformTheme::computeBlendedRgbColour` (graves rojos, medios verdes, agudos azules, 3 bandas hacia blanco y brillo mínimo en pasajes suaves).

### Verificación
- **Compilación Release (`cmake --build build --config Release --target DiscNativePro autodj_test`)**: **0 errores, 0 warnings** en todos los archivos modificados.
- **`autodj_test.exe`**: `ALL AUTODJ & PORTABLE CACHE TESTS PASSED`.


## Indicadores Visuales de Compás (4 tiempos) y Fraseo Concéntrico Autoadaptable (`BeatBarKeeper` y `PhraseRingComponent`)

### Cambios implementados
- **[PhraseBeatMath.h](file:///d:/Nacho%20DEV/DJ/src/ui/PhraseBeatMath.h)**:
  - Cálculo puro y lock-free de índice de beat `0..3` (`computeActiveBeatIndex`), fase continua de frase `0..1` (`computePhrasePhase`) en tiempo-archivo (`getPosition()`, `getFirstBeatOffset()`, `getOriginalBpm()`), heurística fallback por BPM/duración (`<114 -> 8`, `114..138 & <330s -> 16`, `>138 o >=330s -> 32`) y detección automática de frase dominante (`detectDominantPhraseLength`) a partir de saltos de energía en `energyProfile` y secciones estructurales (`TrackSection`).
- **[BeatBarKeeper.h](file:///d:/Nacho%20DEV/DJ/src/ui/BeatBarKeeper.h)** y **[BeatBarKeeper.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/BeatBarKeeper.cpp)**:
  - Componente vectorial ligero de 2 filas × 4 cápsulas/LEDs (Deck 1 `UiPalette::accent` / `UiPalette::accentBright`, Deck 2 `UiPalette::deckTwoLoadFill` / `UiPalette::waveHighDeckTwo`), resalte sutil del *downbeat* (`0`), estado apagado `#1A1D26` sin carga/BPM y caché de estado para disparar `repaint()` únicamente cuando cambia el beat o el estado de carga.
  - Integrado centrado encima de la aguja central en **[ScrollingWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/ScrollingWaveform.cpp)** (y eliminado el antiguo medidor `FASE` / `drawPhaseIndicator`) y en la cabecera superior de **[VerticalWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/VerticalWaveform.cpp)**.
- **[PhraseRingComponent.h](file:///d:/Nacho%20DEV/DJ/src/ui/PhraseRingComponent.h)** y **[PhraseRingComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/PhraseRingComponent.cpp)**:
  - Anillo concéntrico vectorial estilo VDJ sobre fondo `#181B24` con muescas radiales (`8`/`16`/`32`), anillo interior Deck 1 (`UiPalette::accentBright`), anillo exterior Deck 2 (`UiPalette::waveHighDeckTwo`), arcos horarios desde las 12 en punto (`addCentredArc`) y etiqueta central en `JetBrains Mono` con micro-indicador en modo `AUTO`.
  - Autoadaptación al Deck Master (Automix / reproducción / crossfader / volumen de canal), ciclado en 1 clic (`AUTO → 8 → 16 → 32 → AUTO`) con persistencia en `settings.json` (`ui.phraseRingMode`) y tooltip bilingüe dinámico vía `LanguageManager::trUtf8()`.
- **[CenterColumnComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/CenterColumnComponent.cpp)**, **[MixerComponent.h](file:///d:/Nacho%20DEV/DJ/src/ui/MixerComponent.h)**, **[MainComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/MainComponent.cpp)** y **[CMakeLists.txt](file:///d:/Nacho%20DEV/DJ/CMakeLists.txt)**:
  - Integrado `PhraseRingComponent` (`44 px` en modo 2 Bandejas en cabecera superior, `46 px` en modo Ondas entre los faders centrales, oculto si no hay espacio cuando `AI MIX` está activo en modo Ondas), sincronizado al timer de `CenterColumnComponent` con tope de `30 FPS` (`juce::jmin(30, AudioEngine::getWaveformFpsSetting())`) y cero repintados en reposo.
- **[autodj_test.cpp](file:///d:/Nacho%20DEV/DJ/tools/autodj_test/autodj_test.cpp#L1522-L1579)**:
  - Añadidas aserciones headless para `PhraseBeatMath` (beats `0..3`, wraps negativos, fase continua, fallback BPM/duración y detección `8/16/32` sobre perfiles de energía sintéticos).

### Verificación
- **Compilación Release (`cmake --build build --config Release --target DiscNativePro autodj_test`)**: **0 errores, 0 warnings** en todos los archivos nuevos y modificados.
- **`autodj_test.exe`**: ejecutado tras la última edición (`ALL AUTODJ & PORTABLE CACHE TESTS PASSED`).
- **Inspección visual (`--snapshot`)**: verificados sin solapamientos ni compresión de controles en modo **2 Bandejas**, **Modo Ondas** y **DDJ-200**.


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


## Ondas horizontales estilo silueta continua + Resalte de golpes graves (`DeckPlayer`, `ScrollingWaveform`, `OverviewWaveform`)

### Cambios implementados
- **[DeckPlayer.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.cpp#L2946-L3068)**:
  - `computeFullOverview` incorpora un biquad pasa-bajos Butterworth a `145 Hz` en la misma pasada secuencial (`24.000` puntos): `peaksLow` almacena la envolvente pico exterior, `peaksMid` la densidad RMS del cuerpo y `peaksHigh` el contraste local de golpes graves (`ptBassPeak` vs promedio móvil en ventana `±140 ms`, con respaldo de transientes para pistas sin sub-graves).
- **[ScrollingWaveform.h](file:///d:/Nacho%20DEV/DJ/src/ui/ScrollingWaveform.h)** y **[ScrollingWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/ScrollingWaveform.cpp)**:
  - Cada tile cacheado rasteriza 3 siluetas poligonales continuas cerradas (`buildSymmetricSilhouette` / `buildDirectionalSilhouette` con suavizado ligero de 3 puntos en envolvente y cuerpo, manteniendo espigas afiladas en golpes graves `>= 0.14f`).
  - Añadido `drawCenterBeatStrip()` en modo espejo (`centeredMirrorMode`): franja divisoria central de `12 px` con ticks opuestos de beat para Deck 1 (arriba) y Deck 2 (abajo) y marcadores de color en los *downbeats*, más aguja central blanca fina y nítida.
- **[OverviewWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/OverviewWaveform.cpp#L448-L498)**: ajustado para resaltar los golpes graves (`high >= 0.14f`) encima de las capas `low`/`mid`.
- Actualizados [README.md](file:///d:/Nacho%20DEV/DJ/README.md#L23), [audio.md](file:///d:/Nacho%20DEV/DJ/.agents/cache/audio.md#L11) y [ui.md](file:///d:/Nacho%20DEV/DJ/.agents/cache/ui.md#L7).

### Verificación
- **Compilación Release (`cmake --build build --config Release --target DiscNativePro autodj_test`)**: **0 errores, 0 warnings** en los archivos tocados.
- **`autodj_test.exe`**: `ALL AUTODJ & PORTABLE CACHE TESTS PASSED`.


## Ajuste de contraste 3 tonos, normalización por percentil y cola visible de golpes graves

### Cambios implementados
- **[DeckPlayer.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.cpp#L3038-L3092)**:
  - `computeFullOverview` normaliza por percentil (`98.5 %` en envolvente/cuerpo y `97.5 %` en golpes graves) para que un pico aislado no apague el resto del tema, y aplica envolvente de decaimiento `~42 ms` (`decayFactor`) al ataque del kick para generar espigas visibles y consistentes.
- **[ScrollingWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/ScrollingWaveform.cpp#L65-L455)**:
  - `resolveMirrorWaveColours()` aplica paleta escalonada de alto contraste por deck en `centeredMirrorMode` (azul/cian Deck 1 `#0B4660` / `#1097CE` / `#8CE4FF`; rojo/carmesí Deck 2 `#5D1018` / `#D62839` / `#FF9AA4`, respetando `SilverMono` si está activo), suavizado de 5 puntos en envolvente/cuerpo y umbral `0.06f` para `kickPath`.
  - En `centeredMirrorMode` las secciones se pintan en borde fino (`2 px`) en lugar de teñir todo el fondo del carril y la zona ya reproducida usa `0.12f` de sombreado para conservar vivo el contraste.
- **[OverviewWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/OverviewWaveform.cpp#L476-L505)**: umbral de resalte de golpes graves ajustado a `0.06f`.

### Verificación
- **Compilación Release (`cmake --build build --config Release --target DiscNativePro autodj_test`)**: **0 errores, 0 warnings** en los archivos tocados.
- **`autodj_test.exe`**: `ALL AUTODJ & PORTABLE CACHE TESTS PASSED`.


## Fix opacidad 100 % en caché de ondas y platos (`g.setOpacity(1.0f)`)

### Causa raíz
- En JUCE, `Graphics::drawImage()` y `Graphics::drawImageTransformed()` multiplican el canal alfa de la imagen por la opacidad activa del contexto `Graphics`. En `ScrollingWaveform::drawDeckWaveform()`, antes de blitear cada tile cacheado se dibujaba el eje central (`juce::Colours::white.withAlpha(0.06f)`) y el beatgrid (`0.04f`/`0.09f`), provocando que toda la silueta de 3 capas se dibujara al **6 % de opacidad** y se confundiera con el fondo oscuro.

### Corrección
- **[ScrollingWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/ScrollingWaveform.cpp#L705-L712)**: añadido `g.setOpacity(1.0f)` dentro de `clipScope` antes de `drawImageTransformed` sobre cada tile.
- **[OverviewWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/OverviewWaveform.cpp#L529-L536)**: añadido `g.setOpacity(1.0f)` antes de `g.drawImage(waveCache, ...)`.
- **[Ddj200ConsoleComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/Ddj200ConsoleComponent.cpp#L414-L451)** y **[JogWheel.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/JogWheel.cpp#L368-L382)**: restaurado `g.setOpacity(1.0f)` antes de blitear `backdropCache`, `rotorCache`, `oledTextCache`, `chassisCache` y `vinylRotorCache`.

### Verificación
- **CompilaciÃ³n Release (`cmake --build build --config Release --target DiscNativePro autodj_test`)**: **0 errores, 0 warnings** en los archivos tocados.
- **`autodj_test.exe`**: `ALL AUTODJ & PORTABLE CACHE TESTS PASSED`.
- **Relanzamiento Release**: `DiscNativePro.exe` levantado y verificado activo.


## Detección estricta de golpes graves y espigas de kick (`DeckPlayer`, `ScrollingWaveform`, `OverviewWaveform`)

### Causa del sobre-resalte
- El detector previo a `145 Hz` usaba una ventana simétrica con umbral `1.04x`, percentil `97.5 %` sin piso protector y umbral visual `0.06f` con escalado forzado `body * 1.15f`, lo que cubría notas vocales y sostenidos como si fueran kicks.

### Corrección implementada
- **[DeckPlayer.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.cpp#L2946-L3143)**:
  - `computeFullOverview` ahora filtra con Butterworth LPF a `110 Hz`, calcula `bassRms` suavizado y exige un salto causal real respecto al pasado previo (`-240 ms..-20 ms` por `1.52x`), pendiente rápida de ataque (`-55 ms`) y peso sub-grave (`bassShare`) frente al RMS total.
  - Normalización de `high` protegida con piso (`maxBassRms * 0.14f` / `rms95 * 0.10f`), contraste `pow(..., 1.30f)` y cola corta de espiga (`~22 ms`).
- **[ScrollingWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/ScrollingWaveform.cpp#L321-L329)** y **[OverviewWaveform.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/OverviewWaveform.cpp#L476-L501)**:
  - Elevado el umbral de dibujo de golpes graves a `0.28f` con escalado proporcional al ataque real (`normK`), dejando intactas las zonas vocales/melódicas en la silueta de 2 tonos.

### Verificación
- **Compilación Release (`cmake --build build --config Release --target DiscNativePro autodj_test`)**: **0 errores** y **0 warnings** en el código modificado.
- **`autodj_test.exe`**: `ALL AUTODJ & PORTABLE CACHE TESTS PASSED`.
- **Relanzamiento Release**: `DiscNativePro.exe` levantado y verificado activo.


## Motor de Stems (DirectML + DSP sin clics) y Perillas Stems EQ estilo VirtualDJ (`HIHAT / MELO / KICK + VOCALS`)

### Cambios implementados

1. **DirectML + fallback automático en `OnnxStemEngine` ([OnnxStemEngine.cpp](file:///d:/Nacho%20DEV/DJ/src/services/OnnxStemEngine.cpp)):**
   - Habilitado `OrtSessionOptionsAppendExecutionProvider_DML(opts, 0)` bajo `#if JUCE_WINDOWS` con `ORT_SEQUENTIAL`, `DisableMemPattern()` y `ORT_ENABLE_BASIC` + logging en `stems-ort.log`.
   - Si DML falla al inicializar o al compilar el grafo en `CreateSession`, realiza fallback automático a CPU (4 hilos + `session.deterministic_compute = "1"`) garantizando separación 4-stem funcional en Windows.
2. **Crossover complementario 220 Hz y suavizado lock-free ([StemDspMath.h](file:///d:/Nacho%20DEV/DJ/src/audio/StemDspMath.h), [DeckPlayer.h](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.h), [DeckPlayer.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.cpp)):**
   - `disc::stems::ComplementaryDrumCrossover` (LPF Butterworth 2.º orden estéreo a `220 Hz`) divide `drums` sin pérdida ni cancelación de fase (`drumsLow + drumsHigh == drums`).
   - Rampas `juce::LinearSmoothedValue<float>` (`18 ms` en `stemPadSmoother`, `stemEqSmoother` rango `0.0..1.5`, `vocalBalVocSmoother`/`vocalBalMusSmoother` y `15 ms` en `stemsMixSmoother`) para transición limpia original ↔ stems y barridos sin *zipper noise* ni asignaciones en el hilo de audio.
   - Mapeo multiplicativo con mutes MIDI/pads: `KICK` = `drumsLow + bass`, `HIHAT` = `drumsHigh`, `MELO` = `other`, `VOCALS` bipolar `-1..+1` (activo tanto en 4-stem como en 2-stem en vivo).
3. **Blindaje de lectura `.m4a`, guard Automix y descarga con progreso ([DeckPlayer.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.cpp), [AutomixTransitionEngine.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/AutomixTransitionEngine.cpp), [StemSeparationService.cpp](file:///d:/Nacho%20DEV/DJ/src/services/StemSeparationService.cpp), [SettingsModalComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/SettingsModalComponent.cpp)):**
   - `DeckPlayer::fillFeed()` verifica el retorno booleano de `reader->read(...)` antes de pasar datos a `TwoStemEngine`.
   - `AutomixTransitionEngine` solo activa 2-stem JIT si existe caché en disco o `automix.useVocalStems = true`.
   - Al elegir `Completo (4 stems)` sin modelo local se solicita confirmación (`AlertWindow::showOkCancelBox`) y se reporta `%` real en descarga.
4. **Selectores `▼` VirtualDJ y protección Modo Ondas ([ChannelStripComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/ChannelStripComponent.cpp), [Ddj200ConsoleComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/Ddj200ConsoleComponent.cpp), [DeckComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/DeckComponent.cpp)):**
   - Menús `EQ Clásico ↔ Stems (HIHAT / MELO / KICK)` y `FILTER/CFX ↔ VOCALS` por bandeja, con tooltips bilingües, persistencia en `settings.json` (`mixer.eqStemMode1`/`2`, `mixer.filterVocalMode1`/`2`), auto-encolado + micro-badge `SEP...` y `KEY / BEAT GRID` protegido (`>= 24 px`) en Modo Ondas a `1280×720`.

### Verificación y benchmark real

- **Modelos `.onnx` aprovisionados:** `uvr_mdxnet_voc_ft_fp16.onnx` (33,400,054 bytes) y `htdemucs_fp32.onnx` (171,373,582 bytes) presentes en `%APPDATA%\DiscNativePro\models\`.
- **Benchmark `OnnxStemEngine` (`E:\Descargas\50_aos_joan_sebastian_RXD3rrfj6Lw.mp3`):** DirectML reportó `MLOperatorAuthorImpl.cpp(2853)` `80070057` en `CreateSession` al compilar el grafo de `htdemucs_fp32.onnx`, activándose el fallback automático a CPU (4 hilos): `initMs=2240.5`, `totalMs=125799.5` (~125.8 s), `initOk=1 sepOk=1`.
- **Pruebas unitarias (`autodj_test.exe`):** `ALL AUTODJ & PORTABLE CACHE TESTS PASSED` (incluye suma unitaria del crossover `drumsLow + drumsHigh == drums`, respuesta de frecuencias y barridos rápidos `VOCALS`/`KICK` + crossfade sin clics).
- **Build Release (`cmake --build build --config Release --target DiscNativePro autodj_test`):** **0 errores** y **0 warnings** en los archivos tocados; snapshots UI verificados en `2decks`, `waves` (`1280×720`) y `ddj200`.


## Empaquetado automático de modelos ONNX en CI Windows ([build-windows.yml](file:///d:/Nacho%20DEV/DJ/.github/workflows/build-windows.yml))

### Causa raíz
- El artefacto portátil `DiscNativePro-Windows-x64.zip` generado en cada push a `main` por [build-windows.yml](file:///d:/Nacho%20DEV/DJ/.github/workflows/build-windows.yml) no incluía `models\uvr_mdxnet_voc_ft_fp16.onnx` ni `models\htdemucs_fp32.onnx`, por lo que al ejecutarlo en otra PC limpia sin descarga previa de modelos, Stems EQ y VOCALS no disponían de los `.onnx` en disco.

### Corrección
- Añadido en [build-windows.yml](file:///d:/Nacho%20DEV/DJ/.github/workflows/build-windows.yml) el paso `Fetch and verify both bundled stem models` (con verificación exacta de tamaño y SHA256), la bandera `-DDISCNATIVEPRO_REQUIRE_STEM_MODELS=ON` en CMake, la copia/validación de `dist\models\*.onnx` y su inclusión en el guard `$required` antes de crear `DiscNativePro-Windows-x64.zip`.
- Verificados compilación Release (`0` errores), `autodj_test.exe` (`ALL AUTODJ & PORTABLE CACHE TESTS PASSED`) y relanzamiento de `DiscNativePro.exe`.


## Diagnóstico Real y Fix End-to-End de Stems (Perilla VOCALS + Eliminación de Picos de 2.45–5.1 GB RAM)

### Causa raíz identificada
1. **Cuelgue y consumo de 2.45–5.1 GB RAM (`OnnxStemEngine` y `TwoStemEngine`):**
   - ONNX Runtime mantenía activo por defecto `CpuMemArena`, acumulando hasta **2,661.7 MB** en 2-stem CPU y **5,102.4 MB** en 4-stem (`htdemucs_fp32.onnx`) durante los primeros chunks STFT/Transformer sin devolver memoria al SO.
   - Con `DisableCpuMemArena()` activado en ambos motores, el consumo en CPU cae ~10×: **267.9 MB** (2-stem) y **451.4 MB** (4-stem).
   - Además, en `PerfMonitorComponent`, la cola de Stems sumaba doblemente `getQueueCount() + isProcessingAny()` (`Stems=2` para 1 pista), y `ScopedPerfTimer` ignoraba workers iniciados antes de abrir la ventana `PERF` (mostrando `0.00 ms / En espera`).
2. **Perilla `VOCALS` sin separación en vivo:**
   - `TwoStemEngine::init()` en Windows omitía `SetSessionExecutionMode(ORT_SEQUENTIAL)` + `DisableMemPattern()` al habilitar DirectML, demorando **10.6 s** en compilar el grafo mientras `startStems2FromCursor()` fijaba el origen detrás del cursor de reproducción (el cursor adelantaba al worker antes de emitir el chunk 0, dejando `covered == false`).
   - En modo `Completo` (`stemsPrecompute4 == true`), `stems2Capable()` bloqueaba `isStems2Mode()`, impidiendo arrancar el streaming 2-stem desde la perilla `VOCALS`.

### Cambios aplicados
- **3 etapas de fallback DirectML → CPU + `DisableCpuMemArena()`** ([TwoStemEngine.cpp](file:///d:/Nacho%20DEV/DJ/src/services/TwoStemEngine.cpp), [OnnxStemEngine.cpp](file:///d:/Nacho%20DEV/DJ/src/services/OnnxStemEngine.cpp)):
  - Verificación real en `AppendExecutionProvider_DML` → `CreateSession` → primer `Run()` de calentamiento, con log persistente en `%APPDATA%\DiscNativePro\stems_diag.log`.
  - `htdemucs_fp32.onnx` (4-stem) opera por defecto en **CPU optimizado** (`clamp(hw/2, 2, 6)` hilos + `DisableCpuMemArena`) y libera la sesión tras **30 s** de inactividad ([StemSeparationService.cpp](file:///d:/Nacho%20DEV/DJ/src/services/StemSeparationService.cpp)).
- **Activación inmediata de `VOCALS` y sincronía al cursor** ([DeckPlayer.h](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.h), [DeckPlayer.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.cpp), [ChannelStripComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/ChannelStripComponent.cpp), [Ddj200ConsoleComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/Ddj200ConsoleComponent.cpp)):
  - `DeckPlayer::applyVocalKnobControl()` activa automáticamente 4-stem (si ya está en RAM) o 2-stem streaming (aunque esté seleccionado modo `Completo`) al mover `VOCALS` (`|v| > 0.02`).
  - `startStems2Stream()` reancla `origin44` delante del cursor real justo al terminar `init()` y salta hacia adelante si el playback supera a `writeEnd44`.
  - Contención evitada mediante `StemSeparationService::setTwoStemLiveBusy()`: los chunks offline de 4-stem se pausan mientras haya streaming 2-stem sin cubrir.
- **Telemetría en vivo + selector en Ajustes** ([PerfMonitorComponent.h](file:///d:/Nacho%20DEV/DJ/src/ui/PerfMonitorComponent.h), [PerfMonitorComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/PerfMonitorComponent.cpp), [SettingsModalComponent.h](file:///d:/Nacho%20DEV/DJ/src/ui/SettingsModalComponent.h), [SettingsModalComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/SettingsModalComponent.cpp), [AudioEngine.h](file:///d:/Nacho%20DEV/DJ/src/audio/AudioEngine.h)/[AudioEngine.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/AudioEngine.cpp)):
  - Corregido el doble conteo de `Queues: Stems`, visible estado en vivo (`DirectML`/`CPU`, chunk `X/N`, `+X.Xs` cubiertos, `lastError`) y bloque `Stems Diagnostics` en **Copiar reporte**.
  - Selector **`Aceleración IA (Stems)`** (`Automática (DirectML → CPU)` / `Solo CPU`) persistido en `stems.backend`.

### Verificación End-to-End Real (sobre `.onnx` en disco)
- **Build Release (`cmake --build build --config Release --target DiscNativePro autodj_test`):** 0 errores, 0 warnings.
- **`autodj_test.exe`:** `ALL AUTODJ & PORTABLE CACHE TESTS PASSED`.
- **DirectML (`--diag-stems`):** `TwoStem` `backend=DirectML`, `initMs=1719.9`, `speed=2.14x` (`vocRMS=0.04032`, `instRMS=0.03723`, `diffRMS=0.05311`, `RAM_peak=926.1 MB`); `DeckE2E covered=1`, `rms(-1_inst)=0.04415` vs `rms(+1_voc)=0.06874`; `FourStem` `backend=CPU (6h)`, `sepOk=1`, `sepMs=9603.6`.
- **Solo CPU (`DISCNATIVE_FORCE_CPU_STEMS=1`):** `TwoStem` `backend=CPU (8h)`, `initMs=227.1`, `speed=1.46x`, `RAM_peak=272.8 MB`; `DeckE2E covered=1`, `waitMs=4992.6`, `rms(-1_inst)=0.00644` vs `rms(+1_voc)=0.05322`; `FourStem` `sepOk=1`, `sepMs=8025.3`, `RAM_after_4stem_sep=519.4 MB`.


## Optimización Integral del Subsistema de Stems (Etapas A + B + C)

### Cambios implementados por etapa
- **Etapa A — Respuesta inmediata, sesión compartida y calidad DSP** ([TwoStemEngine.h](file:///d:/Nacho%20DEV/DJ/src/services/TwoStemEngine.h), [TwoStemEngine.cpp](file:///d:/Nacho%20DEV/DJ/src/services/TwoStemEngine.cpp), [StemDspMath.h](file:///d:/Nacho%20DEV/DJ/src/audio/StemDspMath.h), [DeckPlayer.h](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.h), [DeckPlayer.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/DeckPlayer.cpp), [ChannelStripComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/ChannelStripComponent.cpp), [Ddj200ConsoleComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/Ddj200ConsoleComponent.cpp), [Main.cpp](file:///d:/Nacho%20DEV/DJ/src/Main.cpp)):
  - **A1 (Sesión única compartida + warmup silencioso):** `SharedTwoStemSession` comparte una sola instancia de `OrtEnv`/`OrtSession`/`OrtMemoryInfo` entre Deck 1 y Deck 2 (mutex corto únicamente alrededor de `session->Run`), manteniendo 100 % independientes por deck KissFFT, STFT/ISTFT, overlap-add y el anillo circular. Warmup diferido `~2 s` al iniciar y cierre limpio vía `TwoStemEngine::shutdownSharedSession()` antes de salir en `Main.cpp`.
  - **A2 (Pre-separación automática al cargar):** si el canal ya tiene `mixer.eqStemMode` o `mixer.filterVocalMode` activo, al cargar pista arranca 2-stem streaming desde `origin44 = 0` para respuesta instantánea al mover las perillas y completar caché desde el principio.
  - **A3 (Modo Híbrido `HYB` + crossfade `50 ms`):** mientras el 4-stem está procesando, `ComplementaryThreeBandSplitter` (`200 Hz / 3000 Hz`) sobre el instrumental 2-stem alimenta `KICK / MELO / HIHAT` de inmediato y hace crossfade de `50 ms` (`stem4Vs2BlendSmoother`) al recibir el 4-stem real; badges bilingües `4S` / `HYB` / `SEP...`.
  - **A4 (Crossover complementario 3 vías en `drums`):** `ComplementaryDrumCrossover` (`180 Hz` y `3500 Hz`) divide `drumsLow + drumsMid + drumsHigh == drums` de suma unitaria exacta (`KICK` ← graves + bajo, `MELO` ← `other` + cuerpo medio de caja `180 Hz–3.5 kHz`, `HIHAT` ← platillos `> 3.5 kHz`).
- **Etapa B — 50 % RAM (`int16_t`), caché 2-stem completa, FLAC lossless y poda LRU** ([StemCacheHelpers.h](file:///d:/Nacho%20DEV/DJ/src/services/StemCacheHelpers.h), [StemSeparationService.h](file:///d:/Nacho%20DEV/DJ/src/services/StemSeparationService.h), [StemSeparationService.cpp](file:///d:/Nacho%20DEV/DJ/src/services/StemSeparationService.cpp), [AudioEngine.cpp](file:///d:/Nacho%20DEV/DJ/src/audio/AudioEngine.cpp), [SettingsModalComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/SettingsModalComponent.cpp)):
  - **B1 (`int16_t` en RAM):** `stemBuffers`, `Progressive4StemTarget::stems` y `stems2CacheBuf` migrados a `disc::stems::Int16StereoStem` reduciendo la RAM de stems en exactamente **50 %**.
  - **B2 (Dos pasadas `tail + head`):** las sesiones 2-stem iniciadas a mitad de pista (`origin44 > 0`) guardan el tramo final en `tail_*.part.<ext>`, procesan el prefijo `[0 .. origin44)` en segunda pasada silenciosa hacia `head_*.part.<ext>` y los unen atómicamente validando duración (`±0.5 s`).
  - **B3 (FLAC lossless + LRU configurable):** `JUCE_USE_FLAC == 1` confirmado; las cachés nuevas se graban en **FLAC 16-bit** manteniendo lectura retrocompatible `.wav`. Límite `stems.maxCacheMb` (default `5120` MB = 5 GB; UI `1 GB / 2 GB / 5 GB / 10 GB / Ilimitado`), uso en vivo y botón **Limpiar caché de Stems** con confirmación en Ajustes → General.
- **Etapa C1 + Telemetría** ([OnnxStemEngine.h](file:///d:/Nacho%20DEV/DJ/src/services/OnnxStemEngine.h), [OnnxStemEngine.cpp](file:///d:/Nacho%20DEV/DJ/src/services/OnnxStemEngine.cpp), [PerfMonitorComponent.h](file:///d:/Nacho%20DEV/DJ/src/ui/PerfMonitorComponent.h), [PerfMonitorComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/PerfMonitorComponent.cpp)):
  - Streaming progresivo 4-stem desde cursor (`separateStreamFromCursor`, `requestLiveStreamFromCursor`) con chunks de `7.8 s` avanzando desde el cursor actual y promoviendo el deck a `4S` en segundos sin esperar toda la canción, además de guardar `.flac` al finalizar y mostrar sesión compartida 2S (`S:1`), uso en disco (`MB`) y etapa por deck (`OFF / 2S / HYB / 4S <x>/<n>`) en `PerfMonitorComponent`.

### Diagnóstico Técnico C2 — `htdemucs_fp32.onnx` (`MLOperatorAuthorImpl.cpp(2853) 80070057`) y OpenVINO EP
En prototipo aislado sobre `Intel(R) Core(TM) Ultra 7 255H` + `Intel(R) Graphics` + ORT DirectML `1.24.20260316.9.2d92497` (sin modificar los modelos `.onnx` empaquetados):
1. **Error `80070057` en línea `2853`:** los **115 nodos `Reshape`** generados por `torch.onnx.export(..., dynamo=True)` incluyen `allowzero=1` junto a formas `[0, 1, -1]`, rechazados por el validador de esquema de DirectML.
2. **Error secundario en línea `2818`:** tras limpiar `allowzero=1`, los **4 nodos `ConvTranspose` 1D** (`tdecoder.0..3.conv_tr`, pesos `[inC, outC, 8]`) también son rechazados en DML; al promoverlos a `ConvTranspose` 2D (`[inC, outC, 8, 1]`), la sesión DirectML inicializa (`1.38–1.79 s`) y ejecuta (`run1 = 3.75 s`, `run2 = 2.10 s` vs CPU `3.55 s`).
3. **Bloqueo numérico interno en DirectML (no atribuible a STFT/ISTFT):** mientras el subgrafo STFT (`#7 DFT .. #42 Div`, `cos = 1.000000`) y `#101 Add` (`cos = 1.000000`) coinciden exactamente con CPU, el núcleo neuronal bajo `DmlExecutionProvider` diverge en la activación GLU/Mul del encoder (`#104 Mul (n2_4)`: `cpu_rms = 0.4601`, `dml_rms = 2.0046`, `cos = -0.146310`; al insertar sondas `Identity` el propio split/sigmoid coincide `cos = 1.000000`, evidenciando fallo de fusión en kernel DML) y corrompe la salida final (`dml_rms = 6584.8579`, `cos = -0.000490`) incluso con `enable_mem_reuse=False` y `ep.dml.disable_metacommands=1`.
4. **Evaluación OpenVINO EP (`onnxruntime-openvino 1.24.1` + `openvino 2026.5.1`):** añadiría **238.5 MB** de DLLs solo-Intel (`onnxruntime=16.7 MB + openvino=221.8 MB`) y presentó mismatch ABI `Error 127` al cargar `onnxruntime_providers_openvino.dll` contra `openvino.dll`, cayendo a CPU (`cos = 0.99979`).
- **Decisión de arquitectura:** conforme a la regla de adopción, `htdemucs_fp32.onnx` no se altera y permanece sobre **CPU optimizado (6 hilos, sin arena)** combinado con **C1 streaming progresivo desde cursor**, conservando DirectML únicamente en 2-stem (`uvr_mdxnet_voc_ft_fp16.onnx`).

### Tabla Comparativa Antes vs Después (Métricas Reales Medidas)

| Métrica | Antes (Pre-Etapa A) | Después (Gate C Verificado) |
|---|---|---|
| Sesiones 2-Stem con 2 decks activos | 2 sesiones (`~1.85 GB` DML teórico) | **`sharedSessions=1`** · **`1040.9 MB`** total dual-deck DML (aislado D1/D2) |
| Caché 4-stem en RAM (`stemBuffers`) | `float32` (`~338 MB` / 4 min) | **`int16_t` (`50 %` exacto de RAM, error `<= 1 LSB`)** |
| Formato de caché en disco | WAV 16-bit | **FLAC 16-bit lossless** + lectura `.wav` retrocompatible + **LRU (`5120 MB` default)** |
| Primera respuesta `VOCALS` / `HIHAT·MELO·KICK` sin caché 4S | `VOCALS` manual · 4S esperaba **`125.8 s`** | **Pre-carga automática + `HYB` instantáneo (<3 s) + 1.er chunk `4S` C1 en `3,098.9 ms` (`~3.10 s`) DML / `2,940.2 ms` (`~2.94 s`) CPU (`chunks=1/47`)** |
| 2-Stem DirectML (`--diag-stems` `auto`) | 1 deck `926.1 MB`, `initMs=1719.9`, `2.14x` | `initMs=1730.4`, **`2.23x` RT**, `RAM_peak=933.3 MB`, `DualDeck RAM=1040.9 MB`, `FourStem 10s sepMs=8264.7` |
| 2-Stem Solo CPU (`DISCNATIVE_FORCE_CPU_STEMS=1`) | `initMs=227.1`, `1.46x`, `RAM_peak=272.8 MB` | `initMs=226.3`, **`1.47x` RT**, `RAM_peak=270.6 MB`, `DualDeck RAM=1497.0 MB`, `FourStem 10s sepMs=8435.2` (`521.4 MB`) |

### Verificación Gate C
- **Build Release (`cmake --build build --config Release --target DiscNativePro autodj_test`):** 0 errores, 0 warnings en archivos modificados.
- **`autodj_test.exe`:** **`ALL AUTODJ & PORTABLE CACHE TESTS PASSED`** (incluyendo `StemDspMath` 3 vías + `HYB` + crossfade, `StemB1` 50 % RAM `int16_t`, `StemB2/B3` FLAC `head+tail`, lectura `.wav` legado y poda LRU con protección de decks activos).
- **`--diag-stems` (`E:\Descargas\50_aos_joan_sebastian_RXD3rrfj6Lw.mp3`):** verificado en `auto` (DirectML `2.23x`, `sharedSessions=1`, `FourStemStreamC1 firstChunkMs=3098.9`) y en `cpu` (`CPU (8h) 1.47x`, `FourStemStreamC1 firstChunkMs=2940.2`).
- **Tooltips UI:** todos los botones y controles nuevos de Stems (`eqModeBtn`, `filterModeBtn`, `stemStatusBadge`, `stemsClearCacheBtn`, `stemsCacheLimitCombo`) verificados con `.setTooltip(...)` bilingüe.


## Freno de Proceso 2× Duración + Fix de Separación No Audible en Vivo

### Causas raíz confirmadas en disco y código
1. **Proceso de ~2× la duración del tema (`A2` + `C1` + `B2`):**
   - `settings.json` persistía `mixer.eqStemMode1 = True` / `mixer.eqStemMode2 = True`. Al cargar cualquier tema, `DeckPlayer::loadFile` (`A2`) lanzaba `2S` y el timer de `ChannelStripComponent` / `Ddj200ConsoleComponent` disparaba automáticamente `requestFourStemSeparationAndActivate()` (`C1`, `htdemucs_fp32.onnx` CPU 6h), causando ~3 minutos de inferencia CPU simultánea (`stems/fe137027...`: `16:42:05 → 16:45:04`) que al terminar ejecutaba `stopStems2Worker()` destruyendo `stems2/*.part.flac`.
   - Además, cuando `2S` arrancaba con el transporte reproduciendo, `origin44` se desplazaba +2 s (`midTrackSplit = true`) y al llegar al final lanzaba la 2.ª pasada `B2` `[0 .. origin44)` con `sleep(20)` mientras sonaba música.
2. **Por qué no había efecto audible:**
   - Contención de `4S` CPU + salto inicial `+2 s` (`covered == false` los primeros segundos) y reseteo agresivo de `stems2Engine->reset()` antes de emitir el primer chunk o tras cualquier demora de `0.5 s`.
   - `stopStems2Worker()` ponía `stems2Engaged = false` sin limpiar `stems2Active`, dejando bloqueado `applyVocalKnobControl()`.
   - `startStems2Stream` ignoraba `seekPending` al calcular `cursor44()`, sobrescribiendo `origin44` con `0` tras un seek previo al primer bloque.

### Corrección mínima y verificación
- Desactivados auto-arranques ONNX al cargar pista (`DeckPlayer::loadFile`, `ChannelStripComponent::timerCallback`, `Ddj200ConsoleComponent::timerCallback`): `4S`/`C1` solo se dispara por acción explícita (`showEqModeMenu` o pad en modo Completo); `VOCALS` usa únicamente `2S` desde el cursor; mover `HIHAT/MELO/KICK` usa caché `4S` en disco o `2S` híbrido (`ensureHybridOrFastStemsOnControl`), sin lanzar `htdemucs` oculto.
- Deshabilitada la 2.ª pasada `B2` mientras hay reproducción activa; corregidos `stopStems2Worker()`, `cursor44()` con `seekPending` y `writeEnd44 > origin44` antes del *catchup jump*; logging detallado en `%APPDATA%\DiscNativePro\stems_diag.log` (`2S`/`4S-C1`/`4S-batch`).
- **Build Release (`DiscNativePro` + `autodj_test`):** `0` errores, `0` warnings en archivos tocados; **`autodj_test.exe`:** `ALL AUTODJ & PORTABLE CACHE TESTS PASSED`.
- **`--diag-stems` real a `48000 Hz` / `1.0x` (`E:\Descargas\50_aos_joan_sebastian_RXD3rrfj6Lw.mp3`):** `DeckE2E covered=1 waitMs=1327.2 sr=48000 pace=1.0x backend=DirectML hidden4S=0 rms(-1_inst)=0.02831 rms(+1_voc)=0.03647 RAM=983.9 MB`; `DualDeck sharedSessions=1 d1_cov=1 d2_cov=1` (`25.0s`/`60.0s` exactos, sin `catchup_jump`).


## Diagnóstico y Fix de Bypass Interno de Stems (Spleeter 4S en RAM + Telemetría RT)

### Hallazgos exactos en el código y en `autodj_test`
1. **Bypass / snap a 0 en `DeckPlayer::getNextAudioBlock()` (`src/audio/DeckPlayer.cpp`):**
   - Cuando `stemBlockDelta <= 0` (por ejemplo, si `BufferingAudioSource` sufría un cache miss o si `ResamplingAudioSource` en modo `keylock = false` servía bloques cortos desde su lookahead interno sin avanzar `bufferingSource->getNextReadPosition()`), `canFollow` caía a `false` (`STRETCHER_BYPASS`) y ejecutaba `stemsMixSmoother.setCurrentAndTargetValue(0.0f)`, devolviendo el audio original sin mezclar.
   - Al inicio de pista (`0..80 ms` con `keylock = true`) o en los últimos samples del track, `b44 < 0` / `e44 >= tot44 - 1` disparaba `INDEX_OUT_OF_RANGE` y reseteaba `stemsMixSmoother` a `0.0f`.
2. **Colisión de `previewDeck` con Deck 1 (`src/audio/DeckPlayer.cpp` / `src/audio/AudioEngine.cpp`):**
   - `stemLiveDeckBit(nextStemDeckBit.fetch_add(1) & 1)` asignaba `0` a `deck1`, `1` a `deck2` y `2 & 1 = 0` a `previewDeck`, de modo que cargar/descargar `previewDeck` ejecutaba `cancelDeckJob(0, true)` cancelando la separación activa del Deck 1 (`SPLIT_NOT_DONE`).
3. **Recarga de pista con modo `Stems` ya activo en UI (`src/ui/ChannelStripComponent.cpp`, `src/ui/Ddj200ConsoleComponent.cpp`):**
   - Al cargar un nuevo tema con `eqStemMode` activo y perillas fuera de neutral (`HIHAT/MELO/KICK != 0.5`), solo se copiaban las ganancias (`setStemEqGain`) sin llamar a `ensureStemEqControlActive()` (`NOT_REQUESTED`).

### Cambios aplicados
- **Telemetría RT-safe + volcado cada 500 ms + PerfMonitor:** `StemBypassReason` (`NOT_REQUESTED`, `KNOBS_NEUTRAL`, `BUFFER_NULL`, `SPLIT_NOT_DONE`, `INDEX_OUT_OF_RANGE`, `MIX_SMOOTHER_ZERO`, `STRETCHER_BYPASS`, `NONE_STEMS_APPLIED`), `StemDiagSnapshot` en `DeckPlayer.h/.cpp`, logger cada `500 ms` en `AudioEngine` hacia `%APPDATA%\DiscNativePro\stems_diag.log`, e inclusión en `PerfMonitorComponent::buildClipboardReport()`.
- **Fix mínimo:** seguimiento continuo con `lastStemStartSec` para `ResamplingAudioSource` (`!keylock`), tolerancia de pre-roll (`>= -0.25 s`) y cola final sin resetear `stemsMixSmoother`, índices explícitos `deck1=0 / deck2=1 / previewDeck=-1` via `setLiveStemDeckIndex`, y auto-enganche al cargar pista si `eqStemMode` tiene alguna perilla movida.

### Verificación real (`48000 Hz`, `pitch != 0%`)
- **Build Release (`cmake --build build --config Release --target DiscNativePro autodj_test`):** `0` errores y `0` warnings en los archivos modificados.
- **`autodj_test.exe` (`ALL AUTODJ & PORTABLE CACHE TESTS PASSED`):**
  - En reproducción sin throttling inicial (cache miss / `stemBlockDelta == 0`): `bypassReason = STRETCHER_BYPASS`, `rmsDeckOut = 0.13440` (vs `rmsOrig = 0.01771`).
  - Con la corrección y pacing RT (`VOCALS = -1.0`, `HIHAT = MELO = KICK = 0.0`):
    - `kl=1, pitch=+4.5% @ 2.0s`: `bypass=NONE_STEMS_APPLIED`, `mix=1.000`, `rmsOrig=0.30668` → `rmsOut=0.00000`.
    - `kl=0, pitch=+4.5% @ 2.0s`: `bypass=NONE_STEMS_APPLIED`, `mix=1.000`, `rmsOrig=0.29873` → `rmsOut=0.00000`.
    - `kl=0, pitch=-6.0% @ 2.0s`: `bypass=NONE_STEMS_APPLIED`, `mix=1.000`, `rmsOrig=0.26701` → `rmsOut=0.00000`.
    - `kl=1, pitch=+4.5% @ 0.0s`: `bypass=NONE_STEMS_APPLIED`, `mix=1.000`, `rmsOrig=0.26958` → `rmsOut=0.00000`.
    - Bloque corto (`2` samples) con `keylock=false`: `bypass=NONE_STEMS_APPLIED`, `rmsOut < 0.01` sin `STRETCHER_BYPASS`.
    - Contraste `VOCALS=-1` vs `+1` a `48000 Hz` con `pitch=+4.5%` e inmunidad de Deck 1 frente a `previewDeck(-1)` en verde.
- **Relanzamiento Release:** `DiscNativePro.exe` activo (`PID 14204`, `Responding=True`, `MainWindowTitle=DiscNativePro`).


## Auditoría Real de Separación + Auto-Separación Progresiva desde t=0 (Spleeter 4S)

### Auditoría sobre pista real (`E:\Descargas\50_aos_joan_sebastian_RXD3rrfj6Lw.mp3`, `181.86 s`, `16` splits)
- **RMS por stem en pista completa (`stems_probe.exe --variant=fp16`):**
  - `vocals = 0.04220` (`full_rms=0.04089`), `drums = 0.02595` (`0.02521`), `bass = 0.02698` (`0.02674`), `other = 0.03235` (`0.02878`).
  - Tramo coro con voz + batería (`40s..70s`): `vocals = 0.04786`, `drums = 0.02556`, `bass = 0.02618`, `other = 0.03266`; correlaciones cruzadas `vocals` vs resto en `+0.0211 .. +0.0514` (separación real confirmada).
  - Tiempos `stems_probe`: `initMs=459.9`, `decodeResampleMs=243.0`, `split 1/16 = 823.8 ms`, `avgSplitMs = 614.1 ms`, `totalMs = 10170.0 ms` (`17.88x` realtime), `RAM_peak = 581.2 MB`, `sumInvariant = -138.48 dB` (`.wav` temporales borrados tras auditar; 0 MB en disco en la app).
- **Verificación matemática STFT/ONNX/Stretcher:**
  - Tensor `[2, 1, 512, F]` (`F = 1536`, `.wide.fp16.onnx`) en `SpleeterStemEngine.cpp:642-643`.
  - `kiss_fftr` ejecuta DFT directa sin normalización (`1.0x`), idéntica en escala a `np.fft.rfft` (`kiss_fftri` escalada por `1 / 4096.0f`, round-trip `-139.313 dB`).
  - Offset constante `playSample - stemSample44 == 6174` (`0.140 s` a `44100 Hz`): corresponde exactamente a `SignalsmithStretch::presetCheaper(2, sr)` (`0.10 s + 0.04 s = 140 ms`), compensado al restar `latencySec * origFileSampleRate` en `DeckPlayer.cpp:1297`.

### Cambios aplicados (Paso 2 + Enrutamiento MIDI)
- **Auto-separación progresiva desde `t = 0` (`0, 1, 2, ...`):** opt-in al cargar pista si el canal ya tiene activo `eqStemUiActive` o `filterVocalUiActive` (`DeckPlayer::loadFile`), y si `cursorSplit > 0`, resuelve primero `cursorSplit` y continúa `0 → fin` (`SpleeterStemEngine.cpp`). Publicación atómica split a split (`stemSplitDone[s] = 1`).
- **Priorización y cap de hilos:** `StemSeparationService` prioriza el deck reproduciendo / sin cubrir (`isDeckPlaying`) y limita hilos ONNX a `3..4` (`clamp(hw/2, 3, 4)`) mientras hay reproducción activa (`setAudioPlaybackActive(true)`).
- **Cableado MIDI EQ/Filter (`AudioEngine::applyControlEqKnob` / `applyControlFilterKnob`):** `MidiManager.cpp` enruta perillas hardware hacia `Stems EQ` / `VOCALS` cuando el modo está activo en el canal, sin quedar atado solo a `DjMixer`.

### Verificación (`autodj_test.exe` Release @ `48000 Hz`)
- **`DeckPlayer` RMS por control individual (`mixComp` sintético armónico/transitorios):** `neut = 0.26627`, `voc-1 = 0.26592`, `voc+1 = 0.01287`, `kick0 = 0.08782`, `melo0 = 0.25325`, `hihat0 = 0.26462`.
- **Todos en kill (`VOCALS=-1` + `HIHAT=MELO=KICK=0` con `pitch != 0%`):** `rmsOut = 0.00000` (`NONE_STEMS_APPLIED`) en KeyLock ON/OFF y arranque en `0.0s`.
- **Auto-separación opt-in desde `t = 0` con cap de hilos:** `split0Done=1`, `split0Ms = 1290.0 ms` (`< 1.5 s`), `fullMs = 2145.2 ms`, `threads = 4`.
- **`DiscNativePro` + `autodj_test` Release:** `0` errores, `0` warnings en archivos modificados, `ALL AUTODJ & PORTABLE CACHE TESTS PASSED`.


## Fix `"Error decodificando archivo de audio"` + Limpieza RAM y Badge `ERR`

### Causa raíz exacta
- En `SpleeterStemEngine.cpp:582` (`separateTrackInMemory`), se decodificaba toda la pista en una única llamada gigante `reader->read(&src, 0, (int) srcFrames, 0, true, true)`.
- En archivos **MP3 VBR** (o `.m4a`/AAC) donde `reader->lengthInSamples` (`srcFrames`) supera aunque sea por 1 muestra o 1 frame a los datos PCM reales decodificados, `MP3AudioFormatReader::readSamples()` (`juce_MP3AudioFormat.cpp:3041`) rellena la cola con silencio pero devuelve `false` al alcanzar EOF, haciendo que `SpleeterStemEngine` abortara todo el tema con `"Error decodificando archivo de audio"` mientras `DeckPlayer` (`BufferingAudioSource` por bloques) lo reproducía sin problemas.
- Además, `DeckPlayer::req.onFinished` retornaba en blanco ante `!ok`, dejando `134.9 MB` en `stemBuffers` y el badge congelado en `12% (0/17)`.

### Cambios aplicados
- **Decodificación secuencial tolerante en bloques (`SpleeterStemEngine.cpp`):** lectura en bloques de `4096` muestras con respaldo de sub-bloques secuenciales de `512` (usando `ProjectAudioFormats::registerAll`, soporte mono→estéreo y L/R en multicanal) rellenando cualquier cola EOF sobrante con silencio y registrando metadata exacta en `lastError` / `stems_diag.log` (`SPLEETER_ERR` con nombre, extensión, formato, `sampleRate`, canales, `lengthInSamples` y `failPos`).
- **Liberación inmediata de RAM y estado `ERR` (`DeckPlayer.h/.cpp`, `StemSeparationService.cpp`):** al fallar un job, `onFinished(false, err)` libera `stemBuffers`/`stemSplitDone` (`stems4RamBytes = 0`, `stemsInRam = false`), activa `ActiveStemStage::Error` y guarda `stemLastError`.
- **UI (`ChannelStripComponent.cpp`, `Ddj200ConsoleComponent.cpp`, `PerfMonitorComponent.cpp`):** badge rojo `"ERR"` con tooltip detallado (`deck.getStemErrorText()`).

### Verificación real (MP3 + M4A + Error)
- **`autodj_test.exe` (`ALL AUTODJ & PORTABLE CACHE TESTS PASSED`):**
  - **AAC `.m4a` (`yt_m4a_a.m4a`) en `DeckPlayer` @ `48000 Hz`:** `ready=1`, `splits=8/8`, `err=''`, `splitIsDone=1`, `bypassReason=NONE_STEMS_APPLIED`, `rmsFull=0.11507` → `rmsNoKick=0.06497` / `rmsNoMelo=0.09502`.
  - **WAV mono (1 canal):** decodificado a estéreo sin errores.
  - **Archivo inválido/corrupto (`SpleeterErr` & `SpleeterWorkerErr`):** stage `Error` (`"ERR"`), `getStemErrorText()` no vacío, `stems4RamBytes == 0` (`0.0 MB`), `!isStemsInRam()`.
- **`.mp3` real (`E:\Descargas\Abraham Mateo, Farruko, Christian Daniel - Loco Enamorado (Video Oficial) (128kbit_AAC).mp3`, `278.70 s`, 24 splits, `stems_probe.exe`):** `decodeResampleMs=428.4 ms`, `avgSplitMs=629.1 ms` (`17.83x` RT), `sumInvariant=-138.60 dB`, `RMS: vocals=0.14382 drums=0.14728 bass=0.08392 other=0.11569`.





## Fix salida de audio sin sonido tras cambio de dispositivo predeterminado en Windows

### Causa raíz exacta
- La instancia previa de `DiscNativePro.exe` había abierto la sesión WASAPI en `Altavoces (3- JBL Quantum 800* Game)` al iniciar. Cuando el dispositivo de salida predeterminado de Windows pasó a ser `BE24ECSBT (2- HD Audio Driver for Display Audio)` (p. ej. al apagar auriculares o cambiar la salida en Windows), `AudioEngine::openDefaultAudioDevice()` había llamado `setAudioDeviceSetup(setup, true)` fijando el setup como explícito y `AudioEngine::ensureAudioDeviceRunning()` retornaba `true` sin cambiar mientras el dispositivo anterior siguiera reportando `isPlaying() == true` (dongle USB conectado).
- Por eso las ondas avanzaban y `DeckPlayer` renderizaba audio real (`rmsDeckOut > 0`), pero el audio físico se seguía enviando al endpoint inactivo en lugar de la salida predeterminada de Windows.

### Cambios aplicados
- **Seguimiento automático de la salida predeterminada del sistema (`src/audio/AudioEngine.h/.cpp`):**
  - Agregados `getAudioOutputDeviceName()` y `getSystemDefaultOutputDeviceName()`.
  - En `openDefaultAudioDevice()`: verificación para que un micrófono incompatible no desvíe `initialiseWithDefaultDevices` hacia otro endpoint de salida, y llamada a `setAudioDeviceSetup(setup, false)` (`treatAsChosenDevice = false`) guardando `lastKnownDefaultOutputDevice`.
  - En `ensureAudioDeviceRunning()`: ante notificación `OnDefaultDeviceChanged` de Windows/JUCE, si no existe selección explícita en Ajustes (`createStateXml() == nullptr`), conmuta automáticamente la salida al nuevo dispositivo predeterminado.
- **Preservación de seguimiento automático en cambios de buffer / controladora (`src/ui/MainComponent.cpp`, `src/ui/SettingsModalComponent.cpp`):** uso de `treatAsChosenDevice = false` en `setAudioDeviceSetup` cuando no proviene de una selección manual del selector de dispositivos.
- **Telemetría de salida en `PerfMonitorComponent.cpp`:** `buildClipboardReport()` ahora incluye `Audio Output` (dispositivo, canales, `masterChannelPair`, `splitMono`, `masterVol`, `xf`, faders y `peak`).
- **Test end-to-end (`CMakeLists.txt`, `tools/autodj_test/autodj_test.cpp`):** enlace de `DjMixer.cpp`, `DeckFxChain.cpp`, `MasterLimiter.cpp` y prueba `MixerChain` a `48000 Hz`.

### Verificación real
- Compilación Release (`DiscNativePro` y `autodj_test`): `0` errores y `0` warnings en los archivos modificados.
- `autodj_test.exe`: `ALL AUTODJ & PORTABLE CACHE TESTS PASSED` (incluyendo `[PASS] MixerChain: full DeckPlayer->DjMixer->MasterLimiter produces non-zero master output`).
- Relanzamiento de `DiscNativePro.exe` (`PID 29728`): sesión WASAPI verificada en vivo sobre `ENDPOINT[1] DEFAULT: BE24ECSBT (2- HD Audio Driver for Display Audio)` con nivel activo `peak=0.4298`.


## Fix HIHAT/MELO/KICK (Isolator LR4 + Caché settings) + Vocal Kill rápido en Automix IA

### Diagnóstico (Parte 1)
- Las rutas de UI/MIDI (`ChannelStripComponent`, `Ddj200ConsoleComponent`, `AudioEngine::applyControlEqKnob`) enviaban correctamente los índices `0/1/2` a `DeckPlayer::setStemEqGain`, pero:
  1. `ComplementaryThreeBandSplitter` en `src/audio/StemDspMath.h` usaba filtros de 1.º orden (`-6 dB/oct` en `180 Hz` y `3.5 kHz`), lo que dejaba fugar ~48 % del bombo (`100 Hz`) y ~45–57 % del hi-hat (`5–7 kHz`) hacia `drumsMid` (`MELO`), volviendo casi inaudible mover `HIHAT` o el golpe de `KICK`.
  2. `AudioEngine::getMixerEqStemModeSetting()` y `getMixerFilterVocalModeSetting()` leían y parseaban `settings.json` desde disco en los timers de `30 Hz` de los 4 paneles (`~240` lecturas/s).

### Cambios aplicados
- **Isolator LR4 `-24 dB/oct` (`src/audio/StemDspMath.h`):** `ComplementaryThreeBandSplitter` actualizado a Linkwitz-Riley de 4.º orden en aritmética `double` interna (`200 Hz` / `2.6 kHz` en `drums`, con all-pass de 2.º orden para respuesta plana `0.000 dB` en todo el espectro) y aislamiento limpio entre `KICK`, `MELO` y `HIHAT`.
- **Caché atómica de modos y rotación segura de `stems_diag.log` (`src/audio/AudioEngine.cpp`):** caché en memoria para `mixer.eqStemMode1/2` y `mixer.filterVocalMode1/2`, más campo `amVoc=` y preservación de los últimos 128 KB al rotar el log a 512 KB.
- **Vocal Kill rápido y aislado en Mezcla IA (`src/audio/AutomixCrossfadeMath.h`, `src/audio/DeckPlayer.h/.cpp`, `src/audio/AutomixTransitionEngine.h/.cpp`, `src/ui/PerfMonitorComponent.cpp`):**
  - Multiplicador RT-safe dedicado `automixVocalGain` (`std::atomic<float>` + `LinearSmoothedValue<float>` de 18 ms) que escala exclusivamente `[0]=vocals` sin alterar `vocalStemBalance` ni la UI del usuario; reseteado obligatoriamente a `1.0f` al finalizar, cancelar o cargar/descargar pista.
  - Curva coseno `computeOutgoingVocalKillGain(p)` que completa el 100 % de caída vocal en `p = 0.40` (antes del centro `p = 0.50`): `p = 0.00 -> 1.00`, `p = 0.20 -> 0.50`, `p = 0.40/0.49/0.80 -> 0.00`.
  - Pre-preparación Spleeter 4S 100 % en RAM (`0 MB` en disco) `~20 s` antes del cruce (`automix_prewarm`) o al pulsar `triggerMixNow`, liberando los buffers del deck saliente en `finishTransition()` si ningún modo de stems UI quedó activo.

### Verificación
- **Compilación Release:** `cmake --build build --config Release --target DiscNativePro autodj_test` con `0` errores y `0` warnings en los archivos modificados.
- **`autodj_test.exe` (`ALL AUTODJ & PORTABLE CACHE TESTS PASSED`):**
  - `[STEM_CTRL_RMS]` a `48000 Hz`: `neut=0.26412`, `voc-1=0.26405`, `voc+1=0.00619`, `kick0=0.07542`, `melo0=0.25142`, `hihat0=0.26255`.
  - `[STEM_BANDS_VF0]` y `[STEM_BANDS_VF1]` (`filterVocalMode=0` y `1`, bandas `<200 Hz / 200-2600 Hz / >2600 Hz`): `base=(0.2507, 0.0878, 0.0278)`, `kick0=(0.0128, 0.0842, 0.0278)`, `melo0=(0.2492, 0.0161, 0.0232)`, `hihat0=(0.2507, 0.0851, 0.0219)` con `bypassReason=NONE_STEMS_APPLIED`.
  - Curva `AutomixVocalKill`: `p=0.00->1.00`, `p=0.20->0.50`, `p=0.40/0.49/0.80->0.00`; a `p=0.45` en `DeckPlayer` @ `48000 Hz` elimina el stem vocal dejando intacta la base instrumental, restaura a `1.00` en carga/descarga en ambas direcciones (`D1->D2` / `D2->D1`) y crea `0` archivos en disco.
