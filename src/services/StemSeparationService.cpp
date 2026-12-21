#include "StemSeparationService.h"
#include "LibraryCacheManager.h"
#include "OnnxStemEngine.h"
#include "../audio/ProjectAudioFormats.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <mutex>
#include <vector>

std::atomic<int> StemSeparationService::modelAvailable { 0 };
std::atomic<bool> StemSeparationService::audioPlaybackActive { false };

namespace
{
std::mutex& cacheOpsMutex()
{
    static std::mutex m;
    return m;
}

struct StemCacheEntry
{
    juce::File dir;
    juce::int64 bytes = 0;
    juce::Time lastUsed;
};

juce::int64 directorySizeBytes(const juce::File& dir)
{
    juce::int64 total = 0;
    juce::Array<juce::File> files;
    dir.findChildFiles(files, juce::File::findFiles, true);
    for (const auto& f : files)
        total += f.getSize();
    return total;
}

bool isDirActivelyStreaming(const juce::File& dir)
{
    return dir.getChildFile("vocals.part.wav").existsAsFile()
        || dir.getChildFile("instrumental.part.wav").existsAsFile();
}
// Las dos raíces se calculan sin efectos secundarios: la migración necesita leer la
// vieja mientras stemsRoot() se está inicializando, y reentrarla desde ahí sería una
// inicialización recursiva de su static (UB).

juce::File currentStemsRootPath()
{
#if JUCE_MAC
    // macOS: ~/Library/Application Support/DiscNativePro/stems — no cambia nada, los
    // datos ya viven ahí.
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
               .getChildFile("Application Support/DiscNativePro/stems");
#else
    // Windows/Linux: userApplicationDataDirectory ya es %APPDATA% o ~/.config, así que
    // añadirle "Application Support" (convención de macOS) creaba una ruta duplicada.
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
               .getChildFile("DiscNativePro/stems");
#endif
}

juce::File legacyStemsRootPath()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
               .getChildFile("Application Support/DiscNativePro/stems");
}

// Trae los subdirectorios de una raíz a la otra. Solo mueve si el destino no existe
// (nunca pisa) y nunca borra la carpeta vieja: una migración fallida queda
// recuperable a mano. moveFileTo es rename()/MoveFile, que mueve el árbol completo.
void migrateStemsChildren(const juce::File& from, const juce::File& to)
{
    if (from == to || !from.isDirectory())
        return;

    juce::Array<juce::File> dirs;
    from.findChildFiles(dirs, juce::File::findDirectories, false);
    if (dirs.isEmpty())
        return;

    to.createDirectory();
    for (const auto& d : dirs)
    {
        const auto target = to.getChildFile(d.getFileName());
        if (target.exists())
            continue;
        d.moveFileTo(target);
    }
}

void migrateLegacyStemsDirs()
{
    const auto legacy = legacyStemsRootPath();
    const auto current = currentStemsRootPath();

    migrateStemsChildren(legacy, current);
    // stems2 vive como hermano de stems (stemsRoot().getParentDirectory()/stems2),
    // no adentro, así que tiene su propia carpeta que traer.
    migrateStemsChildren(legacy.getParentDirectory().getChildFile("stems2"),
                         current.getParentDirectory().getChildFile("stems2"));
}
} // namespace

StemSeparationService& StemSeparationService::getInstance()
{
    static StemSeparationService instance;
    return instance;
}

StemSeparationService::StemSeparationService()
    : juce::Thread("StemSeparation"), engine(std::make_unique<OnnxStemEngine>())
{
    startThread(juce::Thread::Priority::background);
}

StemSeparationService::~StemSeparationService()
{
    stopThread(3000);
}

juce::File StemSeparationService::stemsRoot()
{
    // Una vez por proceso, antes de createDirectory(): todo lector de caché pasa por
    // acá, así que la ruta nueva ya existe cuando alguien la consulta.
    static const bool migrated = []
    {
        migrateLegacyStemsDirs();
        return true;
    }();
    juce::ignoreUnused(migrated);

    auto dir = currentStemsRootPath();
    dir.createDirectory();
    return dir;
}

juce::File StemSeparationService::legacyStemsRoot()
{
    return legacyStemsRootPath();
}

juce::String StemSeparationService::signatureFor(const juce::File& audioFile)
{
    const auto canonical = audioFile.getFullPathName();
    const auto modTime = audioFile.getLastModificationTime().toMilliseconds();
    const auto size = audioFile.getSize();
    return juce::String::toHexString(canonical.hashCode64()) + "-"
         + juce::String(modTime) + "-" + juce::String(size);
}

juce::String StemSeparationService::stemsDirFor(const juce::File& audioFile)
{
    if (!audioFile.existsAsFile())
        return {};
    auto dir = stemsRoot().getChildFile(signatureFor(audioFile));
    static const char* names[] = { "vocals.wav", "drums.wav", "bass.wav", "other.wav" };
    for (auto* n : names)
        if (!dir.getChildFile(n).existsAsFile())
            return {};
    return dir.getFullPathName();
}

juce::File StemSeparationService::stems2CacheDirFor(const juce::File& audioFile)
{
    return stemsRoot().getParentDirectory().getChildFile("stems2")
               .getChildFile(signatureFor(audioFile));
}

juce::File StemSeparationService::stems2DirFor(const juce::File& audioFile)
{
    if (!audioFile.existsAsFile())
        return {};
    auto dir = stems2CacheDirFor(audioFile);
    if (!dir.getChildFile("vocals.wav").existsAsFile()
        || !dir.getChildFile("instrumental.wav").existsAsFile())
        return {};
    return dir;
}

juce::File StemSeparationService::stems2Root()
{
    auto dir = stemsRoot().getParentDirectory().getChildFile("stems2");
    dir.createDirectory();
    return dir;
}

void StemSeparationService::touchCacheDir(const juce::File& dir)
{
    if (!dir.isDirectory())
        return;
    const auto now = juce::Time::getCurrentTime();
    (void) dir.setLastModificationTime(now);
    auto vocals = dir.getChildFile("vocals.wav");
    if (vocals.existsAsFile())
        (void) vocals.setLastModificationTime(now);
}

void StemSeparationService::enforceCacheLimit(int maxMB)
{
    std::lock_guard<std::mutex> lock(cacheOpsMutex());

    const juce::int64 limitBytes = (juce::int64) juce::jmax(0, maxMB) * 1024 * 1024;
    std::vector<StemCacheEntry> entries;
    juce::int64 totalBytes = 0;

    auto collectRoot = [&](const juce::File& root)
    {
        if (!root.isDirectory())
            return;
        juce::Array<juce::File> dirs;
        root.findChildFiles(dirs, juce::File::findDirectories, false);
        for (const auto& d : dirs)
        {
            if (isDirActivelyStreaming(d))
                continue;
            const juce::int64 bytes = directorySizeBytes(d);
            auto used = d.getLastModificationTime();
            const auto vocals = d.getChildFile("vocals.wav");
            if (vocals.existsAsFile())
            {
                const auto vTime = vocals.getLastModificationTime();
                if (vTime > used)
                    used = vTime;
            }
            entries.push_back({ d, bytes, used });
            totalBytes += bytes;
        }
    };

    collectRoot(stemsRoot());
    collectRoot(stems2Root());

    if (totalBytes <= limitBytes)
        return;

    std::sort(entries.begin(), entries.end(), [](const StemCacheEntry& a, const StemCacheEntry& b) {
        return a.lastUsed < b.lastUsed;
    });

    int removed = 0;
    for (const auto& e : entries)
    {
        if (totalBytes <= limitBytes)
            break;
        if (e.dir.deleteRecursively())
        {
            totalBytes -= e.bytes;
            ++removed;
        }
    }

    if (removed > 0)
    {
        juce::Logger::writeToLog("StemSeparationService: caché LRU podada a "
                                 + juce::String(maxMB) + " MB (" + juce::String(removed)
                                 + " carpetas eliminadas)");
    }
}

void StemSeparationService::clearAllStemsCache()
{
    std::lock_guard<std::mutex> lock(cacheOpsMutex());

    int removed = 0;
    auto wipeRoot = [&](const juce::File& root)
    {
        if (!root.isDirectory())
            return;
        juce::Array<juce::File> dirs;
        root.findChildFiles(dirs, juce::File::findDirectories, false);
        for (const auto& d : dirs)
        {
            if (isDirActivelyStreaming(d))
                continue;
            if (d.deleteRecursively())
                ++removed;
        }
    };

    wipeRoot(stemsRoot());
    wipeRoot(stems2Root());

    juce::Logger::writeToLog("StemSeparationService: caché de stems limpiada manualmente ("
                             + juce::String(removed) + " carpetas eliminadas)");
}

void StemSeparationService::setAudioPlaybackActive(bool active)
{
    audioPlaybackActive.store(active, std::memory_order_relaxed);
}

bool StemSeparationService::isAudioPlaybackActive()
{
    return audioPlaybackActive.load(std::memory_order_relaxed);
}

bool StemSeparationService::isModelAvailable()
{
    int expected = 0;
    if (modelAvailable.compare_exchange_strong(expected, -1))
        modelAvailable.store(OnnxStemEngine::isModelAvailable() ? 1 : 2);

    while (modelAvailable.load() == -1)
        juce::Thread::sleep(10);
    return modelAvailable.load() == 1;
}

void StemSeparationService::resetModelAvailabilityCache()
{
    int expected = modelAvailable.load();
    while (expected != 0)
    {
        if (expected == -1)
        {
            juce::Thread::sleep(1);
            expected = modelAvailable.load();
        }
        else if (modelAvailable.compare_exchange_strong(expected, 0))
            return;
    }
}

juce::File StemSeparationService::modelFile()
{
    static const juce::String name = "htdemucs_fp32.onnx";
    // Misma prioridad que OnnxStemEngine::modelFile(): bundle → exe → app support.
    return OnnxStemEngine::modelFile();
}

void StemSeparationService::downloadModelIfMissingAsync(
    const juce::String& url,
    const juce::String& name,
    juce::int64 expectedBytes,
    std::function<void(bool, const juce::String&)> onComplete,
    std::function<void(float)> onProgress)
{
    if (url.isEmpty())
    {
        if (onComplete)
            juce::MessageManager::callAsync([onComplete]() { onComplete(false, "URL de descarga vacía."); });
        return;
    }

    juce::Thread::launch([url, name, expectedBytes, onComplete, onProgress]()
    {
        const auto destDir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
#if JUCE_MAC
                                 .getChildFile("Application Support/DiscNativePro/models");
#else
                                 .getChildFile("DiscNativePro/models");
#endif
        destDir.createDirectory();
        auto target = destDir.getChildFile(name);

        if (target.existsAsFile() && target.getSize() == expectedBytes)
        {
            resetModelAvailabilityCache();
            if (onProgress)
                juce::MessageManager::callAsync([onProgress]() { onProgress(1.0f); });
            if (onComplete)
                juce::MessageManager::callAsync([onComplete]() { onComplete(true, {}); });
            return;
        }

        juce::TemporaryFile download(target);

        juce::URL dlUrl(url);
        std::unique_ptr<juce::InputStream> stream(dlUrl.createInputStream(
            juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                .withConnectionTimeoutMs(20000)
                .withNumRedirectsToFollow(10)
                .withExtraHeaders("User-Agent: DiscNativePro-ModelDownloader\r\n"
                                  "Accept: application/octet-stream\r\n")));

        if (stream == nullptr)
        {
            if (onComplete)
                juce::MessageManager::callAsync([onComplete]() { onComplete(false, "No se pudo conectar al servidor de descargas."); });
            return;
        }

        std::unique_ptr<juce::FileOutputStream> out(download.getFile().createOutputStream());
        if (out == nullptr || !out->openedOk())
        {
            if (onComplete)
                juce::MessageManager::callAsync([onComplete]() { onComplete(false, "No se pudo escribir el modelo en disco."); });
            return;
        }

        constexpr juce::int64 bufferSize = 64 * 1024;
        juce::HeapBlock<char> buffer((size_t)bufferSize);
        juce::int64 bytesWritten = 0;
        const juce::int64 totalBytes = expectedBytes > 0 ? expectedBytes : stream->getTotalLength();
        int lastPct = -1;
        while (!stream->isExhausted())
        {
            int read = stream->read(buffer.get(), (int)bufferSize);
            if (read <= 0)
                break;
            if (!out->write(buffer.get(), (size_t)read))
                break;
            bytesWritten += read;
            if (onProgress && totalBytes > 0)
            {
                const float frac = juce::jlimit(0.0f, 1.0f, (float)((double)bytesWritten / (double)totalBytes));
                const int pct = (int)(frac * 100.0f);
                if (pct != lastPct)
                {
                    lastPct = pct;
                    juce::MessageManager::callAsync([onProgress, frac]() { onProgress(frac); });
                }
            }
        }
        out->flush();
        const bool written = out->getStatus().wasOk() && bytesWritten == expectedBytes;
        out.reset();

        const bool ok = written && download.getFile().getSize() == expectedBytes
                                && download.overwriteTargetFileWithTemporary();
        if (ok)
            resetModelAvailabilityCache();

        if (onComplete)
        {
            const juce::String err = ok ? juce::String()
                                        : juce::String("La descarga no completó: ") + juce::String(bytesWritten / (1024 * 1024)) + " MB.";
            juce::MessageManager::callAsync([onComplete, ok, err]() { onComplete(ok, err); });
        }
    });
}

bool StemSeparationService::maybeEnqueue(const juce::File& audioFile)
{
    if (!audioFile.existsAsFile())
        return false;

    // Ya separada: solo asegura el estado en el caché.
    if (stemsDirFor(audioFile).isNotEmpty())
    {
        LibraryCacheManager::getInstance().updateStemsStatus(audioFile, "ready",
                                                             stemsDirFor(audioFile));
        return false;
    }

    // Misma política que DeckPlayer: los stems se cargan a RAM solo para
    // pistas ≤ 900 s; separar una mezcla larga sería trabajo (y ~50 bytes por
    // muestra) que nunca se va a usar.
    {
        juce::AudioFormatManager fmt;
        ProjectAudioFormats::registerAll(fmt);
        std::unique_ptr<juce::AudioFormatReader> r(fmt.createReaderFor(audioFile));
        if (r == nullptr)
            return false;
        const auto durSec = (double)r->lengthInSamples / juce::jmax(1.0, r->sampleRate);
        if (durSec <= 0.0 || durSec > 900.0)
            return false;
    }

    if (!isModelAvailable())
        return false; // sin modelo embebido: la cola no encola (Settings muestra el hint)

    const auto firma = signatureFor(audioFile);

    {
        std::lock_guard<std::mutex> lock(stateMutex);
        if (inQueue.count(firma) > 0 || firma == processingFirma || failed.count(firma) > 0)
            return false;
        queue.push_back(audioFile);
        inQueue.insert(firma);
    }

    LibraryCacheManager::getInstance().updateStemsStatus(audioFile, "processing", {});
    notify();
    return true;
}

int StemSeparationService::getQueueCount()
{
    std::lock_guard<std::mutex> lock(stateMutex);
    return (int)queue.size() + (processingFirma.isNotEmpty() ? 1 : 0);
}

void StemSeparationService::enqueueBatchAsync(const std::vector<juce::File>& files,
                                              std::function<void(int)> onDone)
{
    auto pending = std::make_shared<std::vector<juce::File>>(files);
    auto callback = std::make_shared<std::function<void(int)>>(std::move(onDone));
    juce::Thread::launch([this, pending, callback]()
    {
        int enqueued = 0;
        for (const auto& f : *pending)
            if (maybeEnqueue(f))
                ++enqueued;
        juce::MessageManager::callAsync([callback, enqueued]()
        {
            if (*callback)
                (*callback)(enqueued);
        });
    });
}



bool StemSeparationService::isProcessingPath (const juce::String& fullPath) const
{
    const auto h = (juce::uint64) fullPath.hashCode64();
    return h != 0 && uiProcessingHash.load (std::memory_order_acquire) == h;
}

float StemSeparationService::getProgressForPath (const juce::String& fullPath) const
{
    // Sin mutex ni disco: solo atomics. Si viene vacio, devuelve el avance del
    // trabajo en curso sea cual sea.
    if (uiProcessingHash.load (std::memory_order_acquire) == 0)
        return -1.0f;
    if (fullPath.isNotEmpty() && ! isProcessingPath (fullPath))
        return -1.0f;
    return engine != nullptr ? engine->getProgress() : -1.0f;
}
StemSeparationService::Status StemSeparationService::getStatus(const juce::File& audioFile)
{
    if (stemsDirFor(audioFile).isNotEmpty())
        return Status::Ready;

    const auto firma = signatureFor(audioFile);
    std::lock_guard<std::mutex> lock(stateMutex);
    if (firma == processingFirma)
        return Status::Processing;
    if (inQueue.count(firma) > 0)
        return Status::Queued;
    if (failed.count(firma) > 0)
        return Status::Failed;
    return Status::None;
}

void StemSeparationService::run()
{
    // Poda LRU inicial en segundo plano sin bloquear el arranque de la UI.
    enforceCacheLimit(kDefaultMaxCacheMB);

    while (!threadShouldExit())
    {
        juce::File next;
        bool haveNext = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            processingFirma = {};
            if (!queue.empty())
            {
                next = queue.front();
                queue.pop_front();
                inQueue.erase(signatureFor(next));
                if (engine != nullptr) engine->resetProgress();   // sin esto se ve el 100% del trabajo anterior
                processingFirma = signatureFor(next);
                uiProcessingHash.store ((juce::uint64) next.getFullPathName().hashCode64(),
                                        std::memory_order_release);
                haveNext = true;
            }
        }

        // Sin trabajo: esperar SIN retener stateMutex (si se durmiera con el
        // lock tomado, maybeEnqueue del hilo de mensajes se bloquearía antes
        // de poder hacer notify() → deadlock de carga de deck).
        if (!haveNext)
        {
            wait(-1); // hasta notify() de maybeEnqueue
            continue;
        }

        const auto firma = processingFirma;

        const bool ok = separateOne(next, firma);

        {
            std::lock_guard<std::mutex> lock(stateMutex);
            processingFirma = {};
            uiProcessingHash.store (0, std::memory_order_release);
            if (!ok)
                failed.insert(firma);
        }

        // Pequeña pausa entre pistas para no mantener el CPU al 100 % seguido.
        wait(500);
    }
}

void StemSeparationService::shutdown()
{
    stopThread(5000); // la cancelación entre chunks termina en ≤ ~2.5 s
    engine->shutdown();
}

bool StemSeparationService::separateOne(const juce::File& audioFile, const juce::String& firma)
{
    if (threadShouldExit())
        return false;

    auto finalDir = stemsRoot().getChildFile(firma);
    finalDir.createDirectory();

    // El motor escribe los 4 WAVs (44.1 kHz PCM16) directo al caché definitivo.
    if (!engine->separate(audioFile, finalDir,
                          [this]() { return threadShouldExit(); },
                          []() { return isAudioPlaybackActive(); }))
    {
        finalDir.deleteRecursively();
        return false;
    }

    static const char* names[] = { "vocals.wav", "drums.wav", "bass.wav", "other.wav" };
    for (auto* n : names)
        if (!finalDir.getChildFile(n).existsAsFile())
        {
            finalDir.deleteRecursively();
            return false;
        }

    // Marcador de versión (de cara a futuras migraciones de formato).
    finalDir.getChildFile("stems.json").replaceWithText("{ \"version\": 1 }");
    touchCacheDir(finalDir);
    enforceCacheLimit(kDefaultMaxCacheMB);

    LibraryCacheManager::getInstance().updateStemsStatus(audioFile, "ready",
                                                         finalDir.getFullPathName());
    return true;
}
