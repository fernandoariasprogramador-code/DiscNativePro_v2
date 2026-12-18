#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objidl.h>
#include <wrl/client.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

using Microsoft::WRL::ComPtr;

namespace detail_mf
{
inline uint32_t readU32BE(const uint8_t* p) noexcept
{
    return (static_cast<uint32_t>(p[0]) << 24)
         | (static_cast<uint32_t>(p[1]) << 16)
         | (static_cast<uint32_t>(p[2]) << 8)
         |  static_cast<uint32_t>(p[3]);
}

inline uint64_t readU64BE(const uint8_t* p) noexcept
{
    return (static_cast<uint64_t>(readU32BE(p)) << 32)
         |  static_cast<uint64_t>(readU32BE(p + 4));
}

inline bool tagEquals(const uint8_t* p, const char* tag) noexcept
{
    return p[0] == static_cast<uint8_t>(tag[0])
        && p[1] == static_cast<uint8_t>(tag[1])
        && p[2] == static_cast<uint8_t>(tag[2])
        && p[3] == static_cast<uint8_t>(tag[3]);
}

// Inspects an MP4/M4A file header bounded by box sizes to detect YouTube DASH
// fragmented MP4 files (`moov -> mvex`) carrying `edts` edit-list boxes, which
// cause Windows Media Foundation's MP4 source to emit ENDOFSTREAM at sample 0.
inline std::vector<juce::int64> findFragmentedMp4EdtsTagOffsets(const juce::File& file)
{
    std::vector<juce::int64> edtsOffsets;
    const juce::int64 fileLen = file.getSize();
    if (fileLen < 24)
        return edtsOffsets;

    juce::FileInputStream in(file);
    if (!in.openedOk())
        return edtsOffsets;

    const juce::int64 headerLimit = juce::jmin<juce::int64>(fileLen, 256 * 1024);
    std::vector<uint8_t> buf(static_cast<size_t>(headerLimit));
    const int bytesRead = in.read(buf.data(), static_cast<int>(headerLimit));
    if (bytesRead < 24)
        return edtsOffsets;

    const size_t limit = static_cast<size_t>(bytesRead);
    size_t pos = 0;
    size_t moovContentStart = 0;
    size_t moovEnd = 0;
    bool hasFtyp = false;

    while (pos + 8 <= limit)
    {
        uint64_t boxSize = readU32BE(&buf[pos]);
        size_t hdrSize = 8;
        if (boxSize == 1)
        {
            if (pos + 16 > limit)
                break;
            boxSize = readU64BE(&buf[pos + 8]);
            hdrSize = 16;
        }
        else if (boxSize == 0)
        {
            boxSize = static_cast<uint64_t>(fileLen) - pos;
        }

        if (boxSize < hdrSize)
            break;

        if (tagEquals(&buf[pos + 4], "ftyp"))
        {
            hasFtyp = true;
        }
        else if (tagEquals(&buf[pos + 4], "moov"))
        {
            if (pos + boxSize <= limit)
            {
                moovContentStart = pos + hdrSize;
                moovEnd = pos + static_cast<size_t>(boxSize);
            }
            break;
        }

        if (pos + boxSize > limit)
            break;
        pos += static_cast<size_t>(boxSize);
    }

    if (!hasFtyp || moovContentStart == 0 || moovEnd <= moovContentStart)
        return edtsOffsets;

    bool hasMvex = false;
    std::vector<juce::int64> candidateEdts;

    size_t mPos = moovContentStart;
    while (mPos + 8 <= moovEnd)
    {
        const uint32_t sz = readU32BE(&buf[mPos]);
        if (sz < 8 || mPos + sz > moovEnd)
            break;

        if (tagEquals(&buf[mPos + 4], "mvex"))
        {
            hasMvex = true;
        }
        else if (tagEquals(&buf[mPos + 4], "trak"))
        {
            const size_t trakEnd = mPos + sz;
            size_t tPos = mPos + 8;
            while (tPos + 8 <= trakEnd)
            {
                const uint32_t tSz = readU32BE(&buf[tPos]);
                if (tSz < 8 || tPos + tSz > trakEnd)
                    break;
                if (tagEquals(&buf[tPos + 4], "edts"))
                    candidateEdts.push_back(static_cast<juce::int64>(tPos + 4));
                tPos += tSz;
            }
        }
        mPos += sz;
    }

    if (hasMvex && !candidateEdts.empty())
        edtsOffsets = std::move(candidateEdts);

    return edtsOffsets;
}

// Read-only IStream that streams directly from disk and masks `'edts'` tags
// to `'free'` in memory only when Media Foundation reads those header bytes.
class PatchedM4aIStream final : public IStream
{
public:
    PatchedM4aIStream(const juce::File& file, std::vector<juce::int64> edtsTagOffsetsIn)
        : stream(std::make_unique<juce::FileInputStream>(file)),
          fileLength(file.getSize()),
          edtsTagOffsets(std::move(edtsTagOffsetsIn))
    {
    }

    bool isOpen() const noexcept { return stream != nullptr && stream->openedOk(); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override
    {
        if (ppvObject == nullptr)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ISequentialStream) || riid == __uuidof(IStream))
        {
            *ppvObject = static_cast<IStream*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++refCount;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG next = --refCount;
        if (next == 0)
            delete this;
        return next;
    }

    HRESULT STDMETHODCALLTYPE Read(void* pv, ULONG cb, ULONG* pcbRead) override
    {
        if (pv == nullptr)
            return STG_E_INVALIDPOINTER;
        if (pcbRead != nullptr)
            *pcbRead = 0;
        if (cb == 0)
            return S_OK;

        const std::lock_guard<std::mutex> guard(ioMutex);
        if (stream == nullptr || !stream->openedOk())
            return E_FAIL;

        const juce::int64 startOffset = cursor;
        if (startOffset >= fileLength)
            return S_FALSE;

        if (stream->getPosition() != startOffset)
            stream->setPosition(startOffset);

        const int toRead = static_cast<int>(std::min<juce::int64>(cb, fileLength - startOffset));
        const int actual = stream->read(pv, toRead);
        if (actual < 0)
            return E_FAIL;

        if (actual > 0 && !edtsTagOffsets.empty())
        {
            static constexpr uint8_t kFreeTag[4] = { 'f', 'r', 'e', 'e' };
            auto* outBytes = static_cast<uint8_t*>(pv);
            const juce::int64 readEnd = startOffset + actual;
            for (const juce::int64 tagStart : edtsTagOffsets)
            {
                const juce::int64 tagEnd = tagStart + 4;
                const juce::int64 overlapStart = std::max(startOffset, tagStart);
                const juce::int64 overlapEnd = std::min(readEnd, tagEnd);
                for (juce::int64 p = overlapStart; p < overlapEnd; ++p)
                    outBytes[static_cast<size_t>(p - startOffset)] = kFreeTag[static_cast<size_t>(p - tagStart)];
            }
        }

        cursor = startOffset + actual;
        if (pcbRead != nullptr)
            *pcbRead = static_cast<ULONG>(actual);
        return (static_cast<ULONG>(actual) < cb) ? S_FALSE : S_OK;
    }

    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return E_NOTIMPL; }

    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER dlibMove, DWORD dwOrigin, ULARGE_INTEGER* plibNewPosition) override
    {
        const std::lock_guard<std::mutex> guard(ioMutex);
        if (stream == nullptr || !stream->openedOk())
            return E_FAIL;

        juce::int64 base = 0;
        switch (dwOrigin)
        {
            case STREAM_SEEK_SET: base = 0; break;
            case STREAM_SEEK_CUR: base = cursor; break;
            case STREAM_SEEK_END: base = fileLength; break;
            default: return STG_E_INVALIDFUNCTION;
        }

        const juce::int64 nextPos = base + dlibMove.QuadPart;
        if (nextPos < 0)
            return STG_E_INVALIDFUNCTION;

        cursor = nextPos;
        if (cursor <= fileLength)
            stream->setPosition(cursor);

        if (plibNewPosition != nullptr)
            plibNewPosition->QuadPart = static_cast<ULONGLONG>(cursor);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }

    HRESULT STDMETHODCALLTYPE Stat(STATSTG* pstatstg, DWORD) override
    {
        if (pstatstg == nullptr)
            return STG_E_INVALIDPOINTER;
        std::memset(pstatstg, 0, sizeof(STATSTG));
        pstatstg->type = STGTY_STREAM;
        pstatstg->cbSize.QuadPart = static_cast<ULONGLONG>(fileLength);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Clone(IStream**) override { return E_NOTIMPL; }

private:
    ~PatchedM4aIStream() = default;

    std::atomic<ULONG> refCount { 1 };
    std::mutex ioMutex;
    std::unique_ptr<juce::FileInputStream> stream;
    juce::int64 fileLength { 0 };
    juce::int64 cursor { 0 };
    std::vector<juce::int64> edtsTagOffsets;
};
} // namespace detail_mf

class MediaFoundationAudioReader final : public juce::AudioFormatReader
{
public:
    MediaFoundationAudioReader(juce::InputStream* in, const juce::File& file)
        : juce::AudioFormatReader(in, "Media Foundation")
    {
        const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        comInitialized = (coHr == S_OK || coHr == S_FALSE);

        const HRESULT mfHr = MFStartup(MF_VERSION);
        mfStarted = SUCCEEDED(mfHr);
        if (!mfStarted)
            return;

        HRESULT hr = E_FAIL;
        auto edtsOffsets = detail_mf::findFragmentedMp4EdtsTagOffsets(file);
        if (!edtsOffsets.empty())
        {
            ComPtr<IStream> patchedStream;
            patchedStream.Attach(new detail_mf::PatchedM4aIStream(file, std::move(edtsOffsets)));
            if (static_cast<detail_mf::PatchedM4aIStream*>(patchedStream.Get())->isOpen())
            {
                hr = MFCreateMFByteStreamOnStream(patchedStream.Get(), byteStream.ReleaseAndGetAddressOf());
                if (SUCCEEDED(hr) && byteStream != nullptr)
                {
                    ComPtr<IMFAttributes> bsAttrs;
                    if (SUCCEEDED(byteStream.As(&bsAttrs)) && bsAttrs != nullptr)
                    {
                        const auto ext = file.getFileExtension().toLowerCase();
                        const wchar_t* mime = (ext == ".aac") ? L"audio/aac" : L"audio/mp4";
                        bsAttrs->SetString(MF_BYTESTREAM_CONTENT_TYPE, mime);
                        bsAttrs->SetString(MF_BYTESTREAM_ORIGIN_NAME, file.getFileName().toWideCharPointer());
                    }
                    hr = MFCreateSourceReaderFromByteStream(byteStream.Get(), nullptr, reader.ReleaseAndGetAddressOf());
                }
            }
        }

        if (FAILED(hr) || reader == nullptr)
        {
            byteStream = nullptr;
            hr = MFCreateSourceReaderFromURL(file.getFullPathName().toWideCharPointer(),
                                             nullptr,
                                             reader.ReleaseAndGetAddressOf());
        }

        if (FAILED(hr) || reader == nullptr)
            return;

        // Configure reader for uncompressed 16-bit PCM output
        ComPtr<IMFMediaType> partialType;
        hr = MFCreateMediaType(partialType.ReleaseAndGetAddressOf());
        if (FAILED(hr) || partialType == nullptr)
            return;

        partialType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        partialType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        partialType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);

        hr = reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, partialType.Get());
        if (FAILED(hr))
            return;

        ComPtr<IMFMediaType> uncompressedType;
        hr = reader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, uncompressedType.ReleaseAndGetAddressOf());
        if (FAILED(hr) || uncompressedType == nullptr)
            return;

        UINT32 sRate = 44100;
        UINT32 channels = 2;
        UINT32 bits = 16;
        uncompressedType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sRate);
        uncompressedType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
        uncompressedType->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);

        sampleRate = static_cast<double>(sRate);
        numChannels = static_cast<unsigned int>(channels);
        bitsPerSample = static_cast<unsigned int>(bits);

        // Extract total duration in 100-nanosecond units
        PROPVARIANT var;
        PropVariantInit(&var);
        hr = reader->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &var);
        if (SUCCEEDED(hr))
            lengthInSamples = static_cast<juce::int64>((var.hVal.QuadPart * static_cast<LONGLONG>(sampleRate)) / 10000000LL);
        PropVariantClear(&var);

        currentPosition = 0;
    }

    ~MediaFoundationAudioReader() override
    {
        reader = nullptr;
        byteStream = nullptr;
        if (mfStarted)
            MFShutdown();
        if (comInitialized)
            CoUninitialize();
    }

    bool readSamples(int* const* destSamples, int numDestChannels, int startOffsetInDestBuffer,
                     juce::int64 startSampleInFile, int numSamples) override
    {
        if (reader == nullptr || sampleRate <= 0.0 || numChannels == 0)
            return false;

        if (numSamples <= 0)
            return true;

        clearSamplesBeyondAvailableLength(destSamples, numDestChannels, startOffsetInDestBuffer,
                                          startSampleInFile, numSamples, lengthInSamples);

        if (startSampleInFile < 0 || startSampleInFile >= lengthInSamples)
            return true;

        const int targetSamples = static_cast<int>(juce::jmin<juce::int64>(
            static_cast<juce::int64>(numSamples), lengthInSamples - startSampleInFile));
        if (targetSamples <= 0)
            return true;

        // Seek if requested position is different from current position
        if (startSampleInFile != currentPosition)
        {
            PROPVARIANT var;
            PropVariantInit(&var);
            var.vt = VT_I8;
            var.hVal.QuadPart = static_cast<LONGLONG>((startSampleInFile * 10000000LL) / static_cast<juce::int64>(sampleRate));
            const HRESULT seekHr = reader->SetCurrentPosition(GUID_NULL, var);
            PropVariantClear(&var);
            residualBuffer.clear();
            residualReadOffset = 0;
            if (FAILED(seekHr))
                return false;
            currentPosition = startSampleInFile;
        }

        int samplesRead = 0;

        // Drain residual buffer first in O(1) per sample
        const size_t chCount = static_cast<size_t>(numChannels);
        while (samplesRead < targetSamples && (residualReadOffset + chCount) <= residualBuffer.size())
        {
            for (int ch = 0; ch < numDestChannels; ++ch)
            {
                if (destSamples[ch] != nullptr)
                {
                    const size_t srcCh = static_cast<size_t>(juce::jmin(ch, static_cast<int>(numChannels) - 1));
                    const uint32_t raw = static_cast<uint16_t>(residualBuffer[residualReadOffset + srcCh]);
                    destSamples[ch][startOffsetInDestBuffer + samplesRead] = static_cast<int>(raw << 16);
                }
            }
            residualReadOffset += chCount;
            ++samplesRead;
            ++currentPosition;
        }

        if (residualReadOffset >= residualBuffer.size())
        {
            residualBuffer.clear();
            residualReadOffset = 0;
        }

        bool readError = false;

        // Read samples from Media Foundation
        while (samplesRead < targetSamples)
        {
            DWORD streamFlags = 0;
            LONGLONG timestamp = 0;
            ComPtr<IMFSample> mfSample;

            HRESULT hr = reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                                            0, nullptr, &streamFlags, &timestamp,
                                            mfSample.ReleaseAndGetAddressOf());
            if (FAILED(hr))
            {
                readError = true;
                break;
            }

            if (mfSample != nullptr)
            {
                ComPtr<IMFMediaBuffer> mediaBuffer;
                hr = mfSample->ConvertToContiguousBuffer(mediaBuffer.ReleaseAndGetAddressOf());
                if (SUCCEEDED(hr) && mediaBuffer != nullptr)
                {
                    BYTE* audioData = nullptr;
                    DWORD maxLength = 0;
                    DWORD currentLength = 0;
                    hr = mediaBuffer->Lock(&audioData, &maxLength, &currentLength);
                    if (SUCCEEDED(hr) && audioData != nullptr && currentLength > 0)
                    {
                        const auto* pcm16 = reinterpret_cast<const int16_t*>(audioData);
                        const int availableSamples = static_cast<int>(currentLength / (sizeof(int16_t) * numChannels));

                        for (int s = 0; s < availableSamples; ++s)
                        {
                            if (samplesRead < targetSamples)
                            {
                                for (int ch = 0; ch < numDestChannels; ++ch)
                                {
                                    if (destSamples[ch] != nullptr)
                                    {
                                        const int srcCh = juce::jmin(ch, static_cast<int>(numChannels) - 1);
                                        const uint32_t raw = static_cast<uint16_t>(pcm16[s * static_cast<int>(numChannels) + srcCh]);
                                        destSamples[ch][startOffsetInDestBuffer + samplesRead] = static_cast<int>(raw << 16);
                                    }
                                }
                                ++samplesRead;
                                ++currentPosition;
                            }
                            else
                            {
                                for (int ch = 0; ch < static_cast<int>(numChannels); ++ch)
                                    residualBuffer.push_back(pcm16[s * static_cast<int>(numChannels) + ch]);
                            }
                        }

                        mediaBuffer->Unlock();
                    }
                }
            }

            if ((streamFlags & MF_SOURCE_READERF_ENDOFSTREAM) != 0)
                break;
        }

        // Clean AAC EOF slightly before MF_PD_DURATION estimate: zero-pad remainder
        // and return true so sequential analyzers (TrackStructureAnalyzer,
        // SectionAnalyzer, KeyDetector) keep all valid audio up to EOF.
        for (int ch = 0; ch < numDestChannels; ++ch)
        {
            if (destSamples[ch] != nullptr && samplesRead < targetSamples)
            {
                std::memset(destSamples[ch] + startOffsetInDestBuffer + samplesRead, 0,
                            static_cast<size_t>(targetSamples - samplesRead) * sizeof(int));
            }
        }

        return !(readError && samplesRead == 0);
    }

private:
    ComPtr<IMFByteStream> byteStream;
    ComPtr<IMFSourceReader> reader;
    juce::int64 currentPosition { 0 };
    std::vector<int16_t> residualBuffer;
    size_t residualReadOffset { 0 };
    bool comInitialized { false };
    bool mfStarted { false };
};

class MediaFoundationAudioFormat final : public juce::AudioFormat
{
public:
    MediaFoundationAudioFormat()
        : juce::AudioFormat("Media Foundation Audio", juce::StringArray{ ".m4a", ".mp4", ".aac" })
    {
    }

    juce::Array<int> getPossibleSampleRates() override { return { 44100, 48000, 88200, 96000 }; }
    juce::Array<int> getPossibleBitDepths() override    { return { 16 }; }
    bool canDoStereo() override                        { return true; }
    bool canDoMono() override                          { return true; }

    juce::AudioFormatReader* createReaderFor(juce::InputStream* sourceStream, bool deleteStreamIfOpeningFails) override
    {
        if (auto* fis = dynamic_cast<juce::FileInputStream*>(sourceStream))
        {
            auto f = fis->getFile();
            auto* reader = new MediaFoundationAudioReader(sourceStream, f);
            if (reader->sampleRate > 0.0)
                return reader;

            delete reader;
        }

        if (deleteStreamIfOpeningFails)
            delete sourceStream;

        return nullptr;
    }

    juce::AudioFormatWriter* createWriterFor(juce::OutputStream*, double, unsigned int, int, const juce::StringPairArray&, int) override
    {
        return nullptr;
    }
};

#endif // JUCE_WINDOWS
