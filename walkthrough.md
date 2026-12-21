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
