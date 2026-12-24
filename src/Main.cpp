#include <juce_gui_extra/juce_gui_extra.h>
#include "ui/MainComponent.h"
#include "ui/AppFonts.h"
#include "ui/AppLookAndFeel.h"
#include "ui/UiTypeScale.h"
#include "services/StemSeparationService.h"
#include "services/SpleeterStemEngine.h"
#include "services/PerfMonitor.h"
#include "audio/ProjectAudioFormats.h"
#include "services/UpdateService.h"
#include "services/YouTubeAudioDownloader.h"

#if JUCE_MAC
    #include "services/MacSparkleUpdater.h"
#endif

#if JUCE_LINUX
    #include <cstdlib>
#endif

#if JUCE_WINDOWS
    #include <windows.h>
    namespace
    {
        void enableWindowsImmersiveDarkTitleBar(juce::ComponentPeer* peer)
        {
            if (peer == nullptr)
                return;
            HWND hwnd = static_cast<HWND>(peer->getNativeHandle());
            if (hwnd == nullptr)
                return;
            if (HMODULE dwm = ::LoadLibraryW(L"dwmapi.dll"))
            {
                using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
                auto fn = reinterpret_cast<DwmSetWindowAttributeFn>(
                    reinterpret_cast<void*>(::GetProcAddress(dwm, "DwmSetWindowAttribute")));
                if (fn != nullptr)
                {
                    BOOL dark = TRUE;
                    // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE (Win11 / Win10 20H1+), fallback 19
                    constexpr DWORD kDwmwaDarkMode = 20;
                    constexpr DWORD kDwmwaDarkModeFallback = 19;
                    if (FAILED(fn(hwnd, kDwmwaDarkMode, &dark, sizeof(dark))))
                        fn(hwnd, kDwmwaDarkModeFallback, &dark, sizeof(dark));
                }
                ::FreeLibrary(dwm);
            }
        }
    }
#endif

// Fuente única de versión: CMake inyecta DISCNATIVEPRO_VERSION desde APP_VERSION
// en target_compile_definitions. Si falta, falla explícitamente en compilación en
// vez de mostrar una versión hardcodeada falsa.
#ifndef DISCNATIVEPRO_VERSION
    #error "DISCNATIVEPRO_VERSION no definido: CMake debe inyectarlo desde APP_VERSION (target_compile_definitions)."
#endif

#if JUCE_LINUX
namespace
{
    // WebKitGTK 2.42+ usa el renderer DMA-BUF y el compositing acelerado por
    // defecto. En NVIDIA propietario, XWayland y máquinas virtuales eso produce
    // la firma clásica "el audio suena pero el vídeo es un rectángulo blanco":
    // el pipeline de media va por su propio sink y sigue sonando mientras la
    // superficie web no llega a pintarse. Estos dos switches son el workaround
    // documentado por WebKitGTK y lo dejan en render por software.
    //
    // overwrite=0: si el usuario ya los definió en su entorno (p. ej.
    // WEBKIT_DISABLE_COMPOSITING_MODE=0 en una GPU que sí funciona) se respeta.
    //
    // ponytail: coste = decodificar vídeo en CPU en vez de GPU. Para un iframe
    // de YouTube es despreciable frente a una ventana en blanco. Si algún día se
    // quiere GPU, la ruta es exponerlo como preferencia y no tocarlo aquí.
    void configureWebKitForLinux()
    {
        ::setenv("WEBKIT_DISABLE_DMABUF_RENDERER", "1", 0);
        ::setenv("WEBKIT_DISABLE_COMPOSITING_MODE", "1", 0);
    }
}
#endif

class DiscNativeProApplication : public juce::JUCEApplication
{
public:
    DiscNativeProApplication() {}

    const juce::String getApplicationName() override       { return "DiscNativePro"; }
    const juce::String getApplicationVersion() override    { return DISCNATIVEPRO_VERSION; }
    // Instancia única: un segundo lanzamiento reactiva la ventana existente
    // (ver anotherInstanceStarted) en vez de dejar procesos huérfanos.
    bool moreThanOneInstanceAllowed() override             { return false; }

    void initialise(const juce::String& commandLineParameters) override
    {
       #if JUCE_LINUX
        // Antes de crear ninguna ventana ni webview: WebKit lee su entorno al
        // arrancar el proceso web (fork del nuestro), así que tiene que estar
        // puesto aquí y no dentro del componente.
        configureWebKitForLinux();
       #endif

        // P37: las caras embebidas deben existir antes del primer Font, y el
        // LookAndFeel global antes de crear cualquier componente.
        AppFonts::initialise();
        juce::LookAndFeel::setDefaultLookAndFeel (&appLookAndFeel);

        // Antes de crear la ventana: respetar escala UI responsiva sin encoger el factor global de JUCE.
       #if ! (JUCE_IOS || JUCE_ANDROID)
        if (commandLineParameters.contains("--scale-130"))
            UiScale::setRuntimePreviewPercent(130);
        else if (commandLineParameters.contains("--scale-115"))
            UiScale::setRuntimePreviewPercent(115);
        else if (commandLineParameters.contains("--scale-100"))
            UiScale::setRuntimePreviewPercent(100);
       #endif

        mainWindow.reset(new MainWindow(getApplicationName()));

       #if JUCE_MAC
        // P30: Sparkle maneja detección programada y la alerta estándar con
        // "Install on Quit". Debe vivir después de crear la ventana.
        SparkleBridge::startup();
       #endif

        if (commandLineParameters.contains("--diag-stems"))
        {
            auto rest = commandLineParameters.fromFirstOccurrenceOf("--diag-stems", false, false).trim();
            if (rest.startsWithChar('='))
                rest = rest.substring(1).trim();
            rest = rest.unquoted();
            juce::File audioFile(rest);
            auto logFile = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                               .getSiblingFile("stems-diag-run.txt");
            auto writeLine = [&](const juce::String& line)
            {
                logFile.appendText(line + "\n");
                juce::Logger::writeToLog(line);
            };
            logFile.deleteFile();

            writeLine("=== SPLEETER 4-STEMS RAM DIAGNOSTIC ===");
            writeLine("audioFile=" + audioFile.getFullPathName() + " exists=" + juce::String(audioFile.existsAsFile() ? 1 : 0));
            writeLine("modelsAvailable=" + juce::String(SpleeterStemEngine::isModelSetAvailable() ? 1 : 0));
            writeLine("RAM_start=" + juce::String(PerfMonitor::readProcessMemoryMB(), 1) + " MB");

            if (audioFile.existsAsFile() && SpleeterStemEngine::isModelSetAvailable())
            {
                juce::AudioFormatManager fm;
                ProjectAudioFormats::registerAll(fm);
                juce::TimeSliceThread dt("DiagDiskThread");
                dt.startThread();
                DeckPlayer d1(fm, dt);
                d1.prepareToPlay(512, 48000.0);
                d1.loadFile(audioFile);
                d1.setPosition(25.0);
                d1.play();
                d1.applyVocalKnobControl(-1.0f);

                juce::AudioBuffer<float> blockBuf(2, 512);
                juce::AudioSourceChannelInfo info(&blockBuf, 0, 512);
                bool cov1 = false;
                const auto wait0 = juce::Time::getMillisecondCounterHiRes();
                while (juce::Time::getMillisecondCounterHiRes() - wait0 < 20000.0)
                {
                    juce::Thread::sleep(20);
                    d1.getNextAudioBlock(info);
                    if (d1.isStemsCursorCovered())
                    {
                        cov1 = true;
                        break;
                    }
                }
                const double firstCoverMs = juce::Time::getMillisecondCounterHiRes() - wait0;

                auto measureRms = [&](float bal) -> double
                {
                    d1.applyVocalKnobControl(bal);
                    for (int b = 0; b < 6; ++b)
                        d1.getNextAudioBlock(info);
                    double e = 0.0;
                    int cnt = 0;
                    for (int b = 0; b < 16; ++b)
                    {
                        d1.getNextAudioBlock(info);
                        for (int ch = 0; ch < 2; ++ch)
                        {
                            const float* p = blockBuf.getReadPointer(ch);
                            for (int i = 0; i < 512; ++i)
                                e += (double) p[i] * (double) p[i];
                        }
                        cnt += 1024;
                    }
                    return cnt > 0 ? std::sqrt(e / (double) cnt) : 0.0;
                };
                const double instRms = cov1 ? measureRms(-1.0f) : 0.0;
                const double vocRms = cov1 ? measureRms(+1.0f) : 0.0;
                const double ram1Deck = (double) d1.getStems4RamBytes() / (1024.0 * 1024.0);

                // Esperar fin completo de D1 (~9s)
                while (!d1.isStemsReady() && juce::Time::getMillisecondCounterHiRes() - wait0 < 30000.0)
                    juce::Thread::sleep(50);

                const double rss1 = PerfMonitor::readProcessMemoryMB();

                DeckPlayer d2(fm, dt);
                d2.prepareToPlay(512, 48000.0);
                d2.loadFile(audioFile);
                d2.setPosition(60.0);
                d2.play();
                d2.applyVocalKnobControl(+1.0f);
                juce::AudioBuffer<float> b2(2, 512);
                juce::AudioSourceChannelInfo i2(&b2, 0, 512);
                bool cov2 = false;
                const auto w20 = juce::Time::getMillisecondCounterHiRes();
                while (juce::Time::getMillisecondCounterHiRes() - w20 < 20000.0)
                {
                    juce::Thread::sleep(20);
                    d2.getNextAudioBlock(i2);
                    if (d2.isStemsCursorCovered())
                    {
                        cov2 = true;
                        break;
                    }
                }
                while (!d2.isStemsReady() && juce::Time::getMillisecondCounterHiRes() - w20 < 30000.0)
                    juce::Thread::sleep(50);

                const double ram2Decks = (double) (d1.getStems4RamBytes() + d2.getStems4RamBytes()) / (1024.0 * 1024.0);
                const double rss2 = PerfMonitor::readProcessMemoryMB();

                d1.unloadFile();
                d2.unloadFile();
                const size_t freedRem = d1.getStems4RamBytes() + d2.getStems4RamBytes();

                writeLine("Deck1E2E cov=" + juce::String(cov1 ? 1 : 0)
                          + " firstCoverMs=" + juce::String(firstCoverMs, 1)
                          + " rms(-1_inst)=" + juce::String(instRms, 5)
                          + " rms(+1_voc)=" + juce::String(vocRms, 5)
                          + " stemRam1MB=" + juce::String(ram1Deck, 1)
                          + " RSS_1deck=" + juce::String(rss1, 1) + " MB");
                writeLine("DualDeckE2E cov2=" + juce::String(cov2 ? 1 : 0)
                          + " stemRam2MB=" + juce::String(ram2Decks, 1)
                          + " RSS_2decks=" + juce::String(rss2, 1) + " MB"
                          + " freedBytesRemaining=" + juce::String((int) freedRem));

                d1.releaseResources();
                d2.releaseResources();
                dt.stopThread(2000);
            }
            StemSeparationService::getInstance().shutdown();
            quit();
            return;
        }

        if (commandLineParameters.contains("--bench-stems"))
        {
            auto rest = commandLineParameters.fromFirstOccurrenceOf("--bench-stems", false, false).trim();
            if (rest.startsWithChar('='))
                rest = rest.substring(1).trim();
            rest = rest.unquoted();
            juce::File audioFile(rest);

            SpleeterStemEngine engine;
            const auto stats = engine.separateTrackInMemory(audioFile, 0.0, {}, {});
            const auto summary = "BENCH_SPLEETER ok=" + juce::String(stats.ok ? 1 : 0)
                               + " initMs=" + juce::String(stats.initMs, 1)
                               + " totalMs=" + juce::String(stats.totalMs, 1)
                               + " xRealtime=" + juce::String(stats.xRealtime, 2)
                               + " peakRamMB=" + juce::String(stats.peakRamMB, 1)
                               + " err=" + stats.error;
            juce::Logger::writeToLog(summary);
            juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                .getSiblingFile("stems-bench.txt")
                .replaceWithText(summary + "\n");
            quit();
            return;
        }

        if (commandLineParameters.contains("--diag-live-perf"))
        {
            auto reportFile = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                                  .getSiblingFile("live-perf-report.txt");
            reportFile.deleteFile();
            juce::Timer::callAfterDelay(600, [this, reportFile]()
            {
                if (mainWindow != nullptr)
                {
                    if (auto* mc = dynamic_cast<MainComponent*>(mainWindow->getContentComponent()))
                        mc->runLivePerfDiagnostic(reportFile, [this]() { quit(); });
                }
            });
            return;
        }

        // Arrancar en pantalla completa (modo kiosco): tapa la barra de tareas.
        if (commandLineParameters.contains("--fullscreen"))
            juce::Desktop::getInstance().setKioskModeComponent (mainWindow.get(), false);

        if (commandLineParameters.contains("--snapshot"))
        {
            auto path = commandLineParameters.fromFirstOccurrenceOf("--snapshot", false, false).trim();
            if (path.startsWithChar('='))
                path = path.substring(1).trim();
            if (path.contains(" "))
                path = path.upToFirstOccurrenceOf(" ", false, false).trim();
            path = path.unquoted();
            if (path.isEmpty())
                path = "/tmp/discnativepro_snap.png";

            if (commandLineParameters.contains("--snap-1920"))
                mainWindow->centreWithSize(1920, 1080);
            else if (commandLineParameters.contains("--snap-1917"))
                mainWindow->centreWithSize(1917, 831);
            else if (commandLineParameters.contains("--snap-1912"))
                mainWindow->centreWithSize(1912, 864);
            else if (commandLineParameters.contains("--snap-1600"))
                mainWindow->centreWithSize(1600, 920);
            else if (commandLineParameters.contains("--snap-1366"))
                mainWindow->centreWithSize(1366, 768);
            else if (commandLineParameters.contains("--snap-1280"))
                mainWindow->centreWithSize(1280, 720);
            else if (commandLineParameters.contains("--snap-1024"))
                mainWindow->centreWithSize(1024, 600);

            if (auto* mc = dynamic_cast<MainComponent*>(mainWindow->getContentComponent()))
            {
                if (commandLineParameters.contains("--snap-ddj200"))
                    mc->setSnapshotConsoleMode(TopBarComponent::LayoutMode::Ddj200,
                                               commandLineParameters.contains("--snap-curvamix"));
                else if (commandLineParameters.contains("--snap-waves"))
                    mc->setSnapshotConsoleMode(TopBarComponent::LayoutMode::Waves,
                                               commandLineParameters.contains("--snap-curvamix"));
                else if (commandLineParameters.contains("--snap-2decks"))
                    mc->setSnapshotConsoleMode(TopBarComponent::LayoutMode::TwoDecks,
                                               commandLineParameters.contains("--snap-curvamix"));
                mc->applyUiScaleFromSettings();
            }

            if (commandLineParameters.contains("--snap-recommended"))
            {
                juce::Timer::callAfterDelay(250, [this, path]() {
                    if (mainWindow != nullptr)
                    {
                        if (auto* mc = dynamic_cast<MainComponent*>(mainWindow->getContentComponent()))
                        {
                            mc->runRecommendedDialogSnapshotDiagnostic(juce::File(path), [this]() { quit(); });
                            return;
                        }
                    }
                    quit();
                });
                return;
            }

            if (commandLineParameters.contains("--snap-automix"))
            {
                const bool openCurvaMix = commandLineParameters.contains("--snap-curvamix");
                juce::Timer::callAfterDelay(250, [this, path, openCurvaMix]() {
                    if (mainWindow != nullptr)
                    {
                        if (auto* mc = dynamic_cast<MainComponent*>(mainWindow->getContentComponent()))
                        {
                            mc->runAutomixVisualSnapshotDiagnostic(juce::File(path), [this]() { quit(); }, openCurvaMix);
                            return;
                        }
                    }
                    quit();
                });
                return;
            }

            juce::Timer::callAfterDelay(500, [this, path]() {
                if (mainWindow != nullptr && mainWindow->getContentComponent() != nullptr)
                {
                    auto* comp = mainWindow->getContentComponent();
                    auto img = comp->createComponentSnapshot(comp->getLocalBounds());
                    juce::File outFile(path);
                    outFile.deleteFile();
                    juce::FileOutputStream stream(outFile);
                    if (stream.openedOk())
                    {
                        juce::PNGImageFormat png;
                        png.writeImageToStream(img, stream);
                    }
                }
                quit();
            });
        }
    }

    void shutdown() override
    {
        // P30 (Windows Setup): si hay una actualización descargada y confirmada,
        // el instalador Inno se lanza /VERYSILENT justo antes de morir el
        // proceso — /CloseApplications=force termina esta instancia.
        UpdateService::runPendingInstaller();

       #if JUCE_MAC
        SparkleBridge::shutdown();
       #endif
        // ORT antes que nada: libera la sesión en contexto vivo (el teardown
        // estático de exit() la mata con abort()).
        StemSeparationService::getInstance().shutdown();
        // P67: fuentes embebidas antes de que el registro de CoreText muera en
        // el teardown estático de exit() (mismo patrón que ORT arriba).
        AppFonts::shutdown();
        // P80: la caché temporal de YouTube es desechable; al cerrar se borra
        // por completo. La carpeta de Descargas (audio guardado) se conserva.
        YouTubeAudioDownloader::getInstance().clearCache();
        mainWindow = nullptr;
    }

    void systemRequestedQuit() override
    {
        quit();
    }

    void anotherInstanceStarted(const juce::String& /*commandLine*/) override
    {
        if (mainWindow == nullptr)
            return;

        if (mainWindow->isMinimised())
            mainWindow->setMinimised(false);

        mainWindow->setVisible(true);
        mainWindow->toFront(true);
    }

    class MainWindow : public juce::DocumentWindow
    {
    public:
        MainWindow(juce::String name)
            : DocumentWindow(name,
                             juce::Colour::fromRGB(12, 13, 16),
                             DocumentWindow::allButtons)
        {
           #if JUCE_WINDOWS
            setUsingNativeTitleBar(true);
           #else
            // P70: en macOS el kiosco (F11/ESC/--fullscreen) no sale del
            // fullscreen nativo si la title bar es nativa (JUCE vuelve a
            // setFullScreen(true) al salir). Con barra interna funciona.
            setUsingNativeTitleBar(false);
           #endif
            setContentOwned(new MainComponent(), true);

           #if JUCE_IOS || JUCE_ANDROID
            setFullScreen(true);
           #else
            setResizable(true, true);
            // M2: la fila de performance de la bandeja pide ~218 px fijos (modo
            // clasico) o ~273 px (ONDA) ademas de ROLL. Con 900 px de minimo cada
            // bandeja tenia 168/236 px utiles y JUCE dejaba SLIP en ~26 px y
            // ROLL/LoopRollSize en ancho 0. 1120 es el ancho donde toda la fila
            // cabe con holgura para ROLL (umbral calculado: ~1120 clasico,
            // ~1094 ONDA).
            setResizeLimits(1024, 560, 3840, 2160);

            // P27: el tamaño natural del layout (1360x860) puede exceder el
            // área de trabajo lógica en pantallas chicas o con scaling de
            // Windows al 125/150 %; se acota al display antes de centrar.
            juce::Rectangle<int> workArea(0, 0, 1360, 860);
            if (auto* disp = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
                workArea = disp->userArea;
            // P27-bis: arrancar ocupando toda el area util (antes se limitaba a
            // 1360x860 y en pantallas grandes quedaba una ventana pequena con
            // franjas negras alrededor). F11 sigue dando pantalla completa real.
            const int w = juce::jlimit(900, 3840, workArea.getWidth());
            int h = juce::jlimit(600, 2160, workArea.getHeight());
           #if JUCE_WINDOWS
            // P70: la title bar nativa se dibuja FUERA del content view; sin
            // este margen el borde inferior (biblioteca) queda bajo la barra
            // de tareas de Windows.
            h = juce::jmax(600, h - 40);
           #endif
            centreWithSize(w, h);
           #endif

            setVisible(true);
           #if JUCE_WINDOWS
            enableWindowsImmersiveDarkTitleBar(getPeer());
           #endif
        }

       #if JUCE_WINDOWS
        void activeWindowStatusChanged() override
        {
            enableWindowsImmersiveDarkTitleBar(getPeer());
        }
       #endif

        void closeButtonPressed() override
        {
            JUCEApplication::getInstance()->systemRequestedQuit();
        }

    private:
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainWindow)
    };

private:
    // Declarado antes que mainWindow: los componentes se destruyen primero y
    // el LookAndFeel global sigue vivo mientras alguien lo referencia.
    AppLookAndFeel appLookAndFeel;
    std::unique_ptr<MainWindow> mainWindow;
};

START_JUCE_APPLICATION(DiscNativeProApplication)
