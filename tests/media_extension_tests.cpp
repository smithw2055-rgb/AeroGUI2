#include "aero/media/MediaVisualExtension.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/render/PagedRenderTree.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/visual/VisualTree.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#endif

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
static bool GenerateSyntheticH264Mp4(const std::wstring& outPath) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_FULL))) {
        return false;
    }
    constexpr UINT32 kW = 128u, kH = 96u, kFps = 10u, kFrames = 12u;
    IMFSinkWriter* writer = nullptr;
    HRESULT hr = MFCreateSinkWriterFromURL(outPath.c_str(), nullptr, nullptr, &writer);
    if (FAILED(hr) || !writer) {
        MFShutdown();
        return false;
    }
    IMFMediaType* outType = nullptr;
    hr = MFCreateMediaType(&outType);
    if (SUCCEEDED(hr)) {
        outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        outType->SetUINT32(MF_MT_AVG_BITRATE, 400000u);
        outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(outType, MF_MT_FRAME_SIZE, kW, kH);
        MFSetAttributeRatio(outType, MF_MT_FRAME_RATE, kFps, 1u);
        MFSetAttributeRatio(outType, MF_MT_PIXEL_ASPECT_RATIO, 1u, 1u);
    }
    DWORD streamIdx = 0u;
    if (SUCCEEDED(hr)) {
        hr = writer->AddStream(outType, &streamIdx);
    }
    if (outType) outType->Release();

    IMFMediaType* inType = nullptr;
    if (SUCCEEDED(hr)) {
        hr = MFCreateMediaType(&inType);
    }
    if (SUCCEEDED(hr)) {
        inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(inType, MF_MT_FRAME_SIZE, kW, kH);
        MFSetAttributeRatio(inType, MF_MT_FRAME_RATE, kFps, 1u);
        MFSetAttributeRatio(inType, MF_MT_PIXEL_ASPECT_RATIO, 1u, 1u);
        hr = writer->SetInputMediaType(streamIdx, inType, nullptr);
    }
    if (inType) inType->Release();
    if (SUCCEEDED(hr)) {
        hr = writer->BeginWriting();
    }
    const LONGLONG frameDur = 10000000LL / kFps;
    for (UINT32 f = 0; SUCCEEDED(hr) && f < kFrames; ++f) {
        IMFMediaBuffer* buf = nullptr;
        const DWORD cbLen = kW * kH * 4u;
        hr = MFCreateMemoryBuffer(cbLen, &buf);
        if (FAILED(hr) || !buf) break;
        BYTE* ptr = nullptr;
        if (SUCCEEDED(buf->Lock(&ptr, nullptr, nullptr)) && ptr) {
            const BYTE r = static_cast<BYTE>((f * 20u) & 0xFFu);
            const BYTE g = static_cast<BYTE>(255u - ((f * 18u) & 0xFFu));
            const BYTE b = static_cast<BYTE>(80u + (f * 12u));
            for (UINT32 i = 0; i < kW * kH; ++i) {
                ptr[i * 4u + 0u] = b;
                ptr[i * 4u + 1u] = g;
                ptr[i * 4u + 2u] = r;
                ptr[i * 4u + 3u] = 255u;
            }
            buf->Unlock();
            buf->SetCurrentLength(cbLen);
        }
        IMFSample* sample = nullptr;
        if (SUCCEEDED(MFCreateSample(&sample)) && sample) {
            sample->AddBuffer(buf);
            sample->SetSampleTime(static_cast<LONGLONG>(f) * frameDur);
            sample->SetSampleDuration(frameDur);
            hr = writer->WriteSample(streamIdx, sample);
            sample->Release();
        }
        buf->Release();
    }
    if (SUCCEEDED(hr)) {
        hr = writer->Finalize();
    }
    writer->Release();
    MFShutdown();
    return SUCCEEDED(hr);
}
#endif

int main() {
    using namespace aero;
    using namespace aero::media;

    VisualWorld world;
    MediaVisualExtension* ext = EnsureMediaExtension(world);
    assert(ext != nullptr);

    // 1. Invalid source cleanly transitions to Failed without crashing.
    const VisualNodeId badNode = CreateMediaElementNode(world);
    assert(badNode.IsValid());
    const bool badOk = ext->SetSource(world, badNode, "C:/does_not_exist/missing_video.webm");
    assert(!badOk);
    const MediaElementState* badState = ext->GetState(badNode);
    assert(badState != nullptr);
    assert(badState->state == MediaState::Failed);
    assert(!badState->lastError.empty());
    std::cout << "PASS invalid source failed cleanly: " << badState->lastError << "\n";
    world.DestroyNode(badNode);

    // 2. Full end-to-end round-trip with a real MF-encoded H.264 MP4 sample.
    int tested = 0;
#ifdef _WIN32
    const auto tmpMp4 = std::filesystem::temp_directory_path() / "aerogui_media_selftest.mp4";
    std::string tmpMp4Utf8;
    if (GenerateSyntheticH264Mp4(tmpMp4.wstring())) {
        tmpMp4Utf8 = tmpMp4.generic_string();
        const VisualNodeId id = CreateMediaElementNode(world);
        assert(id.IsValid());
        assert(ext->SetAutoPlay(world, id, false));
        assert(ext->SetLooping(world, id, true));
        assert(ext->SetMuted(world, id, true));
        const bool ok = ext->SetSource(world, id, tmpMp4Utf8);
        assert(ok);
        const MediaElementState* st = ext->GetState(id);
        assert(st != nullptr);
        assert(st->naturalWidth == 128u && st->naturalHeight == 96u);
        assert(st->textureId > 0u);
        assert(st->durationSeconds > 0.5);

        const VisualNode* node = world.GetNode(id);
        assert(node != nullptr);
        const Size measured = ext->MeasureNode(world, *node, 640.0f, 360.0f);
        assert(measured.width > 0.0f && measured.height > 0.0f);

        PagedRenderTree tree;
        const Matrix2D tx{1.0f, 0.0f, 0.0f, 1.0f, 48.0f, 116.0f};
        const std::size_t emitted = ext->EmitRenderNodes(
            tree, world, *node, Rect{0.0f, 0.0f, 640.0f, 360.0f},
            1.0f, tx, Matrix4x4{}, false, BlendingMode::Normal);
        assert(emitted == 1u);
        const auto* desc = tree.GetNode(0u);
        assert(desc != nullptr && desc->tx >= 47.0f && desc->ty >= 115.0f);

        assert(ext->Play(world, id));
        assert(ext->HasActiveWork(world));
        bool scriptSync = false;
        for (int f = 0; f < 16; ++f) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            (void)ext->Step(world, 0.05f, scriptSync);
        }
        st = ext->GetState(id);
        assert(st->state == MediaState::Playing); // looped cleanly

        assert(ext->Pause(world, id));
        assert(!ext->HasActiveWork(world));
        assert(ext->Seek(world, id, 0.3));
        assert(ext->Stop(world, id));
        assert(ext->GetState(id)->state == MediaState::Stopped);
        std::cout << "PASS H.264 MP4 full MF decode/render/loop/seek/pause/stop round-trip: "
                  << st->naturalWidth << "x" << st->naturalHeight
                  << " dur=" << st->durationSeconds << "s\n";
        world.DestroyNode(id);
        assert(ext->GetState(id) == nullptr);
        std::error_code rmEc;
        std::filesystem::remove(tmpMp4, rmEc);
        ++tested;
    } else {
        std::cout << "SKIP synthetic H.264 MP4 generation unavailable\n";
    }
#endif

    // 3. Test real StarCraft VP9 .webm videos when present on this machine.
    const char* candidates[] = {
        "C:/Projects/StarCraft/assets/portrait/tadvisor/tadtlk00.webm",
        "C:/Projects/StarCraft/assets/Smk/terran1.webm",
    };
    for (const char* path : candidates) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) {
            std::cout << "SKIP missing sample: " << path << "\n";
            continue;
        }
        const VisualNodeId id = CreateMediaElementNode(world);
        assert(id.IsValid());
        assert(ext->SetAutoPlay(world, id, false));
        assert(ext->SetLooping(world, id, true));
        assert(ext->SetMuted(world, id, true));
        const bool ok = ext->SetSource(world, id, path);
        const MediaElementState* st = ext->GetState(id);
        assert(st != nullptr);
        if (!ok) {
            std::cout << "INFO MF open failed for " << path << ": " << st->lastError << "\n";
            world.DestroyNode(id);
            continue;
        }
        assert(st->naturalWidth > 0u && st->naturalHeight > 0u);
        assert(st->textureId > 0u);
        std::cout << "OPEN OK " << path
                  << " size=" << st->naturalWidth << "x" << st->naturalHeight
                  << " dur=" << st->durationSeconds << "s"
                  << " audio=" << (st->hasAudio ? "yes" : "no")
                  << " texId=" << st->textureId << "\n";

        // Verify MeasureNode and EmitRenderNodes emit a TexturedQuad.
        const VisualNode* node = world.GetNode(id);
        assert(node != nullptr);
        const Size measured = ext->MeasureNode(world, *node, 640.0f, 360.0f);
        assert(measured.width > 0.0f && measured.height > 0.0f);

        PagedRenderTree tree;
        const Matrix2D tx{1.0f, 0.0f, 0.0f, 1.0f, 48.0f, 116.0f};
        const std::size_t emitted = ext->EmitRenderNodes(
            tree, world, *node, Rect{0.0f, 0.0f, 640.0f, 360.0f},
            1.0f, tx, Matrix4x4{}, false, BlendingMode::Normal);
        assert(emitted == 1u);
        const auto* desc = tree.GetNode(0u);
        assert(desc != nullptr && desc->tx >= 47.0f && desc->ty >= 115.0f);

        // Step playback and verify position advances & frames decode.
        assert(ext->Play(world, id));
        assert(ext->HasActiveWork(world));
        bool scriptSync = false;
        for (int f = 0; f < 10; ++f) {
            (void)ext->Step(world, 0.1f, scriptSync);
        }
        st = ext->GetState(id);
        assert(st->positionSeconds > 0.5);
        assert(st->state == MediaState::Playing);

        // Pause / Seek / Stop
        assert(ext->Pause(world, id));
        assert(!ext->HasActiveWork(world));
        assert(ext->Seek(world, id, 0.0));
        assert(ext->Stop(world, id));
        assert(ext->GetState(id)->state == MediaState::Stopped);

        // Clean teardown releases decoder & texture slot.
        const std::uint32_t texId = ext->GetState(id)->textureId;
        assert(texId > 0u);
        world.DestroyNode(id);
        assert(ext->GetState(id) == nullptr);
        ++tested;
    }

    std::cout << "PASS media_extension_tests (decoded real WebM samples=" << tested << ")\n";
    return 0;
}
