# Plan de Implementación — Panel Dedicado `RadioAiControlPanel` (como `AI MIX`)

## Objetivo y Contexto
Extraer la sección **"Radio IA / YouTube"** desde `AiMixControlPanel` hacia un panel independiente **`RadioAiControlPanel`** que funcione de forma análoga a `AI MIX` en la columna central del Mixer (`CenterColumnComponent`) y en la consola `DDJ-200` (`Ddj200ConsoleComponent`).

Decisiones confirmadas con el usuario:
- **Ubicación y toggle:** botón dedicado **`RADIO IA`** junto al botón **`AI MIX`** en `CenterColumnComponent` y `Ddj200ConsoleComponent`, intercambiando el área central de forma mutuamente excluyente (**Onda Vertical ↔ `AiMixControlPanel` ↔ `RadioAiControlPanel`**), sin necesidad de scroll.
- **`AiMixControlPanel` limpio:** restaurar `AiMixControlPanel` a su diseño puro original solo con los controles de mezcla (`Ventana de mezcla`, `8B/16B/32B/CORTE`, `Smooth/Club/Cut`, `BASE 4B`, `MEZCLAR YA`) sin `Viewport`.

---

## Cambios Propuestos

### 1. Nuevo componente `RadioAiControlPanel`
- **[NEW]** [RadioAiControlPanel.h](file:///d:/Nacho%20DEV/DJ/src/ui/RadioAiControlPanel.h) y [RadioAiControlPanel.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/RadioAiControlPanel.cpp):
  - Mantiene el mismo estilo visual que `AiMixControlPanel` (fondo oscuro, borde redondeado con acento coral/rojo `#EF4444` o `UiPalette`, textos bilingües vía `LanguageManager::trUtf8()` y tooltips).
  - Contiene íntegramente los controles de Radio IA / YouTube sin scroll:
    - Título **`RADIO IA / YOUTUBE`** + micro-indicador de progreso (`"YT: x / y"` o estado).
    - Campo de pedido en vivo (`juce::TextEditor` con placeholder `"Pedido: artistas, género o vibra..."` / `"Request: artists, genre or vibe..."`, disparo con `Enter`, botón **`Generar`** / **`Generate`** y botón **`✕`**).
    - Selector en caliente **`Origen Automix`**: **`Local`** / **`YouTube`**.
    - Selector **`Cant. YouTube`**: **`3`**, **`5`**, **`10`**, **`20`**, **`∞`**.
    - Selector **`Al terminar YT`**: **`Volver a Local`** / **`Seguir en YT`**.
    - Toggle secundario **`Auto-guardar todos`** (`OFF` por defecto).
  - Expone `syncFromEngine()`, `setYoutubeStatus(...)`, `getLiveRequestText()` y los callbacks `onGenerateYoutubeRadio`, `onAutomixSourceChanged`, `onYoutubeCountChanged`, `onAfterYoutubeBatchChanged`, `onAutoSaveYoutubeChanged`.
- **[MODIFY]** [CMakeLists.txt](file:///d:/Nacho%20DEV/DJ/CMakeLists.txt):
  - Registrar `src/ui/RadioAiControlPanel.h` y `src/ui/RadioAiControlPanel.cpp` en `DiscNativePro`.

### 2. Restaurar `AiMixControlPanel` sin scroll ni controles de Radio IA
- **[MODIFY]** [AiMixControlPanel.h](file:///d:/Nacho%20DEV/DJ/src/ui/AiMixControlPanel.h) y [AiMixControlPanel.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/AiMixControlPanel.cpp):
  - Quitar el `juce::Viewport` y todos los widgets/callbacks de Radio IA / YouTube, restaurando el layout directo original de los controles de mezcla.

### 3. Integrar `RADIO IA` junto a `AI MIX` en `CenterColumnComponent`, `MixerComponent` y `Ddj200ConsoleComponent`
- **[MODIFY]** [CenterColumnComponent.h](file:///d:/Nacho%20DEV/DJ/src/ui/CenterColumnComponent.h) y [CenterColumnComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/CenterColumnComponent.cpp):
  - Añadir `RadioAiControlPanel radioAiPanel;` y `DjButton radioAiButton { "RADIO IA" };` + `bool radioAiMode { false };`.
  - Métodos `setRadioAiMode(bool active)` y `getRadioAiPanel()`:
    - Activar `AI MIX` apaga `radioAiMode`.
    - Activar `RADIO IA` apaga `aiMixMode`.
    - Cuando ambos están apagados, se muestra `VerticalWaveform` (o los faders ONDA).
  - En `resized()`:
    - Ubicar `radioAiButton` junto a `aiMixButton` en el header de la columna central.
    - En `timerCallback()`: sincronizar `radioAiPanel.syncFromEngine()` cuando `radioAiMode` esté activo.
- **[MODIFY]** [MixerComponent.h](file:///d:/Nacho%20DEV/DJ/src/ui/MixerComponent.h) y [MixerComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/MixerComponent.cpp):
  - Exponer `RadioAiControlPanel& getRadioAiPanel()` y sincronizar `onAiMixModeChanged` / `onRadioAiModeChanged` (en `ChannelStripComponent` solo ocultar EQ cuando `aiMixMode` está activo, o también en `radioAiMode` si corresponde; mantener EQ visibles en `radioAiMode` salvo que `aiMixMode` esté activo).
- **[MODIFY]** [Ddj200ConsoleComponent.h](file:///d:/Nacho%20DEV/DJ/src/ui/Ddj200ConsoleComponent.h) y [Ddj200ConsoleComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/Ddj200ConsoleComponent.cpp):
  - Añadir `RadioAiControlPanel radioAiPanel;`, `DjButton radioAiModeBtn { "RADIO IA" };` junto a `aiMixModeBtn`, `setRadioAiMode(bool active)` mutuamente excluyente con `setAiMixMode(bool active)`, y `getRadioAiPanel()`.

### 4. Conectar `MainComponent` a `RadioAiControlPanel`
- **[MODIFY]** [MainComponent.cpp](file:///d:/Nacho%20DEV/DJ/src/ui/MainComponent.cpp):
  - Conectar `mixer.getRadioAiPanel()` y `ddj200Console.getRadioAiPanel()` con `wireRadioAiPanel(...)` (mismos flujos de `startYoutubeRadio`, `handleAutomixSourceChanged`, `syncFromEngine()` y `setYoutubeStatus(...)`).

---

## Plan de Verificación
1. **Compilación Release limpia:** `cmake --build build --config Release` con 0 errores y 0 warnings en los archivos tocados.
2. **Suite `autodj_test`:** `build\autodj_test_artefacts\Release\autodj_test.exe` → 100 % `[PASS]`.
3. **Relanzamiento de la app:** detener proceso previo, lanzar `DiscNativePro.exe` (`Release`) y confirmar ventana activa; verificar que `AI MIX` y `RADIO IA` alternan limpiamente sus paneles en Mixer y DDJ-200 sin solapamientos ni scroll.
4. Documentar el cambio en `walkthrough.md`.
