<div align="center">

<img src="assets/icon-256.png" width="96" alt="DiscNativePro Logo" />

# DiscNativePro

**Cabina DJ Nativa Multiplataforma en C++20 & JUCE 8**  
*Audio de latencia ultrabaja · Ondas HD de 1 px (RGB Mezclado) · Stems con IA local (HIHAT / MELO / KICK + VOCALS) · Video DJ híbrido con YouTube*

![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?style=for-the-badge&logo=cplusplus&logoColor=white)
![JUCE](https://img.shields.io/badge/JUCE-8.0.6-FF6B4A?style=for-the-badge)
![ONNX Runtime](https://img.shields.io/badge/ONNX_Runtime-Stems_IA-00A4EF?style=for-the-badge)
![Platforms](https://img.shields.io/badge/macOS_%7C_Windows_%7C_Linux-x64_%2F_arm64-1F2937?style=for-the-badge)

[**Descargar Windows (Actions)**](#-descargar-para-windows-x64) · [**Releases Oficiales**](https://github.com/fernandoariasprogramador-code/DiscNativePro_v2/releases/latest) · [**Novedades Recientes**](#-lo-nuevo-y-destacado) · [**Compilar desde Código**](#%EF%B8%8F-compilación-por-plataforma) · [**Manual de Usuario**](docs/manual_usuario.md)

</div>

---

**DiscNativePro** es una consola de DJ nativa construida desde cero en **C++20** y **JUCE 8** con arquitectura de audio libre de bloqueos y asignaciones en tiempo real. Combina una interfaz oscura optimizada para visibilidad en cabina (modos **2 Bandejas**, **Modo Ondas** y consola **DDJ-200**), separación de **Stems por IA local**, mezcla autónoma **AutoMix IA** y reproductor de **video DJ con YouTube**.

---

## 📦 Descargar para Windows (x64)

| Canal | Qué incluye | Enlace |
| :--- | :--- | :--- |
| **Compilación automática (`main`)** | `DiscNativePro.exe` + DLLs + **`models/` (2-stem 33 MB y 4-stem 171 MB)** en un `.zip` portátil | [**Build Windows Release (x64)**](https://github.com/fernandoariasprogramador-code/DiscNativePro_v2/actions/workflows/build-windows.yml) |
| **Instaladores oficiales (`v*`)** | `DiscNativePro-Windows-x64-Setup.exe` / `.msix` / macOS `.dmg` / Linux `.AppImage` | [**GitHub Releases**](https://github.com/fernandoariasprogramador-code/DiscNativePro_v2/releases/latest) |

### Pasos rápidos en Windows
1. Entra al último workflow verde de **[Build Windows Release (x64)](https://github.com/fernandoariasprogramador-code/DiscNativePro_v2/actions/workflows/build-windows.yml)** y baja el artefacto **`DiscNativePro-Windows-x64`**.
2. Extrae **todo el contenido del `.zip`** en una carpeta propia (no muevas el `.exe` suelto).
3. Ejecuta **`DiscNativePro.exe`**.

> [!IMPORTANT]
> **Archivos obligatorios junto al ejecutable:** `DiscNativePro.exe` enlaza `onnxruntime.lib` al iniciar y busca los modelos locales en `models/`. Conserva en la misma carpeta **`WebView2Loader.dll`**, **`onnxruntime.dll`**, **`onnxruntime_providers_shared.dll`** y **`models/`** (`uvr_mdxnet_voc_ft_fp16.onnx` + `htdemucs_fp32.onnx`), de lo contrario Windows arrojará `0xc0000135` / `0xc000007b` o deshabilitará Stems. En Windows 11 con *Smart App Control*, desbloquea el `.zip` (*Propiedades → Desbloquear*) antes de extraer.

---

## ✨ Lo Nuevo y Destacado

<table>
<tr>
<td width="50%" valign="top">

### 🎛️ Perillas Stems EQ & VOCALS (estilo VirtualDJ)
- Selectores **`▼`** independientes en cada canal de **CH 1 / CH 2** y **DDJ-200** (`settings.json`: `mixer.eqStemMode*`, `mixer.filterVocalMode*`).
- **Bloque EQ ↔ Stems (`HIHAT / MELO / KICK`):** crossover Butterworth de 2.º orden complementario a **`220 Hz`** (`drumsLow + drumsHigh == drums`), auto-encolado 4-stem con badge `SEP...` y adjuntado al vuelo.
- **Perilla FILTER/CFX ↔ `VOCALS`:** balance bipolar *Instrumental ↔ Normal ↔ A capella* funcionando en vivo tanto en **2-stem** como en **4-stem**.
- **DSP sin clics:** rampas por muestra (`LinearSmoothedValue` 18 ms en ganancias `0.0..1.5` y crossfade 15 ms original ↔ stems).

</td>
<td width="50%" valign="top">

### 🌊 Ondas HD 1 px + RGB Mezclado (VirtualDJ)
- Extracción en segunda etapa proporcional a la duración (**~150 pts/s**, `8.000` a `90.000` puntos) preservando picos reales por banda (`low`, `mid`, `high`).
- Renderizado alineado a píxel de **`1 px`** con *max-pooling* en `ScrollingWaveform` y `VerticalWaveform` a 30/60 FPS configurables.
- **Modo Color RGB Mezclado (VirtualDJ):** mezcla aditiva configurable por bandeja desde **Ajustes → Diseño** (graves en rojo/rosa, medios en verde/amarillo, agudos en azul/cian y golpes plenos hacia blanco).

</td>
</tr>
<tr>
<td width="50%" valign="top">

### 🥁 Indicadores de Compás y Fraseo Concéntrico
- **`BeatBarKeeper`:** 2 filas de 4 cápsulas (`Deck 1` azul acero / `Deck 2` terracota) sincronizadas al beatgrid real con *downbeat* destacado y repintado cero en reposo.
- **`PhraseRingComponent`:** doble anillo concéntrico de fase `8 / 16 / 32` tiempos con detección **`AUTO`** según estructura/BPM del Deck Master y cambio en 1 clic (`AUTO → 8 → 16 → 32`, persistido en `ui.phraseRingMode`).

</td>
<td width="50%" valign="top">

### 🤖 Motor Stems con IA Local y Blindaje
- **Modo Rápido (`uvr_mdxnet_voc_ft_fp16.onnx`, 33 MB):** 2-stem en streaming adelantado al cursor con DirectML/CoreML.
- **Modo Completo (`htdemucs_fp32.onnx`, 171 MB):** 4-stem (`VOC/DRM/BAS/OTH`) en background con DirectML (fallback automático a CPU en Windows si el grafo DML falla en `CreateSession`).
- Descarga de modelos desde Ajustes con confirmación previa y porcentaje de progreso en vivo.

</td>
</tr>
</table>

---

## 🧩 Características Principales

### 🎧 Doble Bandeja, Vistas y Performance
- **3 layouts de cabina:** vista clásica **2 Bandejas**, vista panorámica **Modo Ondas** (con fila `KEY / BEAT GRID` protegida hasta en `1280×720`) y consola integrada **Pioneer DDJ-200** con giro a 60 FPS (*phase-locked* + caché HiDPI offscreen) y OLED central.
- **Estructura musical y cues (`v1.6.0+`):** análisis de secciones (`intro`, `verso`, `drop`, `outro`...), **8 hot cues con color**, **Magic Cues**, **Phrase Loop/Jump** (`SEC` / `JMP`), tonalidad por tramo (`Δ` respecto a la dominante) y cola de **acciones programadas** (`Ctrl/Cmd+clic` en sección, `Shift+clic` en stems o relevo en PLAY).
- **Sampler de 8 pads:** disparo instantáneo o loop sincronizado al beatgrid del Deck 1 (pads 1–4) y Deck 2 (pads 5–8) en 1/2, 1, 2 o 4 beats.

### 🔊 Motor de Audio Profesional y AI Mix
- **Mixer en tiempo real RT-safe:** EQ 3 bandas IIR con curvas Kill, filtro bipolar Color LPF/HPF enlazable como macro por slot de FX (`FILT`), curvas de crossfader (`Smooth` / `Scratch` y `Smooth / Club / Cut` en Automix) y grabador lossless en vivo.
- **Panel `AI MIX` en vivo:** ventana de mezcla ajustable (`20 %–95 %`), enganche automático de loop de graves (`BASE 4B`), *Smart Bass-Swap* en el *downbeat* central, *Phase Lock* continuo sobre el plato entrante y disparo inmediato (`MEZCLAR YA`).
- **Drivers nativos de baja latencia:** **CoreAudio** (macOS), **WASAPI / ASIO** (Windows) y **ALSA / JACK** (Linux).

### 📺 YouTube Video DJ Híbrido y QRCodeDj
- **Buscador rápido sin mouse:** navega resultados, previsualiza o carga en bandeja desde la controladora; el video entra por **WebView2** (Windows), **WebKit** (macOS) o **WebKitGTK** (Linux).
- **Modo video híbrido de fuente única:** la imagen corre en el navegador mientras el audio procesado pasa por la bandeja (EQ, filtro, hot cues, loops y preescucha CUE activos) con resincronización automática.
- **Pedidos del público (`QRCodeDj`):** reclama pedidos de la web, descarga vía YouTube y los encola en **Biblioteca → Descargas**, playlist **"Pedidos QRCodeDj"** y cola **Automix** con progreso flotante.

### 📚 Biblioteca Local, USB Portable, Automix y MIDI
- **Caché portable multi-PC:** metadatos y análisis estructurales en `.DiscNativePro/analysis_cache.json` dentro de discos/USB externos; editor de BPM/beatgrid por clic derecho sobre `previewDeck` y generador procedural de carátulas.
- **Automix IA:** cola reordenable, verificación DSP previa al disparo, priorización estricta de tempo natural (`×1` antes que `×2`/`÷2`) y caché de YouTube con limpieza al cierre (tope 500 MB) + acción explícita `Guardar en disco`.
- **MIDI plug-and-play:** perfiles autodetectados (**Pioneer DDJ-SB2** con crossfader/headphones 14-bit, **DDJ-200**, **Denon MC**, genérico), capa **Shift** genérica, detección de conflictos e importación de presets de **Mixxx** y **VirtualDJ**.
- **Interfaz unificada e intuitiva:** fuentes embebidas **Sora** + **JetBrains Mono**, idioma intercambiable **ES/EN** en caliente con tooltips completos, monitor `PERF` de CPU/RAM en vivo y auto-actualizador (Sparkle EdDSA en macOS / Setup en Windows / AppImage en Linux).

---

## 🛠️ Compilación por Plataforma

<details>
<summary><b>Windows (x64) — Visual Studio 2022+ & WebView2</b></summary>

**Requisitos:** Windows 10/11 x64, MSVC v143+ (*Desarrollo para el escritorio con C++*), CMake ≥ 3.22 y NuGet CLI.

```powershell
# 1. Clonar el repositorio
git clone https://github.com/fernandoariasprogramador-code/DiscNativePro_v2.git
cd DiscNativePro_v2

# 2. Instalar Microsoft WebView2 SDK
nuget install Microsoft.Web.WebView2 -Version 1.0.2903.40 -OutputDirectory packages

# 3. Configurar y compilar en Release
cmake -B build -DCMAKE_BUILD_TYPE=Release -DJUCE_WEBVIEW2_PACKAGE_LOCATION="$PWD/packages"
cmake --build build --config Release --target DiscNativePro autodj_test --parallel

# 4. Ejecutar aplicación o suite de pruebas headless
.\build\DiscNativePro_artefacts\Release\DiscNativePro.exe
.\build\autodj_test_artefacts\Release\autodj_test.exe
```

> CMake copia automáticamente `onnxruntime.dll` y `onnxruntime_providers_shared.dll` junto a `DiscNativePro.exe`. Para exigir modelos locales al configurar, añade `-DDISCNATIVEPRO_REQUIRE_STEM_MODELS=ON` con los `.onnx` en `assets/models/`.

</details>

<details>
<summary><b>macOS (Apple Silicon & Intel) — macOS 13.3+</b></summary>

**Requisitos:** macOS 13.3 (Ventura o superior, requerido por ONNX Runtime), Xcode Command Line Tools y CMake ≥ 3.22.

```bash
git clone https://github.com/fernandoariasprogramador-code/DiscNativePro_v2.git
cd DiscNativePro_v2

cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release -j

open build/DiscNativePro_artefacts/Release/DiscNativePro.app
```

> **Primer arranque en binarios descargados sin firma corporativa:** clic derecho → **Abrir**, o desde Terminal: `xattr -cr /Applications/DiscNativePro.app`.

</details>

<details>
<summary><b>Linux (x64) — Ubuntu 22.04 / 24.04 / Debian / Fedora</b></summary>

**Requisitos de runtime para YouTube Video (GStreamer + WebKitGTK):**
```bash
sudo apt-get install -y libwebkit2gtk-4.1-0 libgtk-3-0 \
  gstreamer1.0-gl gstreamer1.0-plugins-good gstreamer1.0-plugins-bad gstreamer1.0-libav
```

**Dependencias de compilación y build:**
```bash
sudo apt-get update
sudo apt-get install -y \
  build-essential cmake ninja-build pkg-config \
  libasound2-dev libjack-jackd2-dev libfreetype6-dev \
  libx11-dev libxcomposite-dev libxcursor-dev libxext-dev \
  libxinerama-dev libxrandr-dev libxrender-dev \
  libglu1-mesa-dev mesa-common-dev \
  libwebkit2gtk-4.1-dev libgtk-3-dev libcurl4-openssl-dev \
  gstreamer1.0-gl gstreamer1.0-plugins-good gstreamer1.0-plugins-bad gstreamer1.0-libav

git clone https://github.com/fernandoariasprogramador-code/DiscNativePro_v2.git
cd DiscNativePro_v2
cmake -B build -G "Ninja" -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
./build/DiscNativePro_artefacts/Release/DiscNativePro
```

</details>

---

## 📖 Documentación y Licencia

- **[Manual de Usuario completo](docs/manual_usuario.md):** guía detallada de biblioteca local y USB, Modo Ondas, Stems, AutoMix IA, Sampler, FX, MIDI, Video Híbrido, QRCodeDj y transmisión.
- **[Registro técnico de cambios](walkthrough.md):** historial de arquitectura, fixes y benchmarks verificados.
- **Licencia:** Desarrollado para la suite **DiscPro**. Todos los derechos reservados.
