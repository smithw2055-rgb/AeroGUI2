#include "aero/foundation/IAllocator.hpp"
#include "aero/foundation/IAudioProvider.hpp"
#include "aero/foundation/IFontProvider.hpp"
#include "aero/foundation/IStreamProvider.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#if defined(_WIN32)
#include <malloc.h>
#endif

#include "aero/asset/AssetUriResolver.hpp"

namespace aero {

namespace {

[[nodiscard]] std::size_t NormalizeAlignment(std::size_t alignment) noexcept {
    std::size_t a = std::max<std::size_t>(alignment, sizeof(void*));
    // Round up to next power of two.
    if ((a & (a - 1u)) != 0u) {
        std::size_t p = sizeof(void*);
        while (p < a && p < (std::size_t{1} << (sizeof(std::size_t) * 8u - 1u))) {
            p <<= 1u;
        }
        a = p;
    }
    return a;
}

std::atomic<IAllocator*>& GlobalAllocatorSlot() noexcept {
    static std::atomic<IAllocator*> sGlobalAllocator{&DefaultAllocator::Instance()};
    return sGlobalAllocator;
}

class FileReadStream final : public IReadStream {
public:
    explicit FileReadStream(std::FILE* fp, std::size_t totalSize) noexcept
        : fp_(fp)
        , size_(totalSize) {}

    ~FileReadStream() override {
        if (fp_) {
            std::fclose(fp_);
            fp_ = nullptr;
        }
    }

    FileReadStream(const FileReadStream&) = delete;
    FileReadStream& operator=(const FileReadStream&) = delete;

    [[nodiscard]] std::size_t Size() const noexcept override {
        return size_;
    }

    [[nodiscard]] std::size_t Position() const noexcept override {
        return pos_;
    }

    static int Seek64(std::FILE* fp, std::int64_t offset, int origin) noexcept {
#if defined(_WIN32)
        return _fseeki64(fp, offset, origin);
#else
        return fseeko(fp, static_cast<off_t>(offset), origin);
#endif
    }

    static std::int64_t Tell64(std::FILE* fp) noexcept {
#if defined(_WIN32)
        return _ftelli64(fp);
#else
        return static_cast<std::int64_t>(ftello(fp));
#endif
    }

    bool Seek(std::size_t offset) noexcept override {
        if (!fp_ || offset > size_ ||
            offset > static_cast<std::size_t>((std::numeric_limits<std::int64_t>::max)())) {
            return false;
        }
        if (Seek64(fp_, static_cast<std::int64_t>(offset), SEEK_SET) != 0) {
            return false;
        }
        pos_ = offset;
        return true;
    }

    std::size_t Read(void* dst, std::size_t byteCount) noexcept override {
        if (!fp_ || !dst || byteCount == 0u) {
            return 0u;
        }
        const std::size_t remaining = (pos_ < size_) ? (size_ - pos_) : 0u;
        const std::size_t toRead = std::min(byteCount, remaining);
        if (toRead == 0u) {
            return 0u;
        }
        const std::size_t n = std::fread(dst, 1u, toRead, fp_);
        pos_ += n;
        return n;
    }

private:
    std::FILE* fp_ = nullptr;
    std::size_t size_ = 0u;
    std::size_t pos_ = 0u;
};

[[nodiscard]] bool TryOpenFileRead(
    const std::string& path,
    std::FILE*& outFp,
    std::size_t& outSize) noexcept {
    outFp = nullptr;
    outSize = 0u;
    if (path.empty()) {
        return false;
    }
#if defined(__EMSCRIPTEN__)
    return false;
#else
    std::FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) {
        return false;
    }
    if (FileReadStream::Seek64(fp, 0, SEEK_END) != 0) {
        std::fclose(fp);
        return false;
    }
    const std::int64_t sz = FileReadStream::Tell64(fp);
    if (sz < 0) {
        std::fclose(fp);
        return false;
    }
    if (FileReadStream::Seek64(fp, 0, SEEK_SET) != 0) {
        std::fclose(fp);
        return false;
    }
    outFp = fp;
    outSize = static_cast<std::size_t>(sz);
    return true;
#endif
}

[[nodiscard]] std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

[[nodiscard]] bool HasFontExtension(std::string_view path) noexcept {
    if (path.size() < 4u) {
        return false;
    }
    const std::string ext = ToLowerAscii(path.substr(path.size() - 4u));
    return ext == ".ttf" || ext == ".otf" || ext == ".ttc";
}

} // namespace

// ============================================================================
// DefaultAllocator & Global Allocator Hooks
// ============================================================================

DefaultAllocator& DefaultAllocator::Instance() noexcept {
    static DefaultAllocator sInstance;
    return sInstance;
}

void* DefaultAllocator::Alloc(std::size_t size, std::size_t alignment) noexcept {
    if (size == 0u) {
        return nullptr;
    }
    const std::size_t normAlign = NormalizeAlignment(alignment);
#if defined(_WIN32)
    return _aligned_malloc(size, normAlign);
#else
    if (normAlign <= alignof(std::max_align_t)) {
        return std::malloc(size);
    }
    void* ptr = nullptr;
    if (posix_memalign(&ptr, normAlign, size) != 0) {
        return nullptr;
    }
    return ptr;
#endif
}

void* DefaultAllocator::Realloc(
    void* ptr,
    std::size_t oldSize,
    std::size_t newSize,
    std::size_t alignment) noexcept {
    if (newSize == 0u) {
        Free(ptr, alignment);
        return nullptr;
    }
    if (ptr == nullptr) {
        return Alloc(newSize, alignment);
    }
    const std::size_t normAlign = NormalizeAlignment(alignment);
#if defined(_WIN32)
    (void)oldSize;
    return _aligned_realloc(ptr, newSize, normAlign);
#else
    if (normAlign <= alignof(std::max_align_t)) {
        (void)oldSize;
        return std::realloc(ptr, newSize);
    }
    void* newPtr = Alloc(newSize, normAlign);
    if (!newPtr) {
        return nullptr;
    }
    const std::size_t copyBytes = std::min(oldSize, newSize);
    if (copyBytes > 0u) {
        std::memcpy(newPtr, ptr, copyBytes);
    }
    Free(ptr, normAlign);
    return newPtr;
#endif
}

void DefaultAllocator::Free(void* ptr, std::size_t alignment) noexcept {
    if (!ptr) {
        return;
    }
    const std::size_t normAlign = NormalizeAlignment(alignment);
#if defined(_WIN32)
    (void)normAlign;
    _aligned_free(ptr);
#else
    (void)normAlign;
    std::free(ptr);
#endif
}

void SetGlobalAllocator(IAllocator* allocator) noexcept {
    GlobalAllocatorSlot().store(
        allocator != nullptr ? allocator : &DefaultAllocator::Instance(),
        std::memory_order_release);
}

IAllocator& GetGlobalAllocator() noexcept {
    IAllocator* cur = GlobalAllocatorSlot().load(std::memory_order_acquire);
    return cur != nullptr ? *cur : DefaultAllocator::Instance();
}

// ============================================================================
// IStreamProvider & FileStreamProvider
// ============================================================================

std::size_t MemoryViewReadStream::Read(void* dst, std::size_t byteCount) noexcept {
    if (!dst || byteCount == 0u || pos_ >= size_ || !data_) {
        return 0u;
    }
    const std::size_t avail = size_ - pos_;
    const std::size_t toCopy = (byteCount < avail) ? byteCount : avail;
    std::memcpy(dst, data_ + pos_, toCopy);
    pos_ += toCopy;
    return toCopy;
}

bool IStreamProvider::ReadAll(std::string_view uri, std::vector<std::uint8_t>& outBytes) const {
    outBytes.clear();
    std::unique_ptr<IReadStream> stream = OpenRead(uri);
    if (!stream) {
        return false;
    }
    const std::size_t totalSize = stream->Size();
    if (const std::uint8_t* view = stream->TryDataView()) {
        outBytes.assign(view, view + totalSize);
        return true;
    }
    outBytes.resize(totalSize);
    std::size_t totalRead = 0u;
    while (totalRead < totalSize) {
        const std::size_t chunk = stream->Read(outBytes.data() + totalRead, totalSize - totalRead);
        if (chunk == 0u) {
            break;
        }
        totalRead += chunk;
    }
    if (totalRead != totalSize) {
        outBytes.clear();
        return false;
    }
    return true;
}

FileStreamProvider& FileStreamProvider::Default() noexcept {
    static FileStreamProvider sDefault;
    return sDefault;
}

void FileStreamProvider::SetBaseDirectory(std::string_view baseDir) {
    std::lock_guard<std::mutex> lock(mutex_);
    baseDirectory_ = NormalizeAssetUriPath(baseDir);
}

std::string FileStreamProvider::BaseDirectory() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return baseDirectory_;
}

void FileStreamProvider::AddSearchDirectory(std::string_view dirPath) {
    const std::string norm = NormalizeAssetUriPath(dirPath);
    if (norm.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (std::find(searchDirectories_.begin(), searchDirectories_.end(), norm) == searchDirectories_.end()) {
        searchDirectories_.push_back(norm);
    }
}

void FileStreamProvider::ClearSearchDirectories() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    searchDirectories_.clear();
}

std::string FileStreamProvider::ResolvePath(std::string_view uri) const {
    const std::string clean = NormalizeAssetUriPath(uri);
    if (clean.empty()) {
        return {};
    }

    auto probeCandidate = [](const std::string& candidate) noexcept -> bool {
        if (candidate.empty()) {
            return false;
        }
#if defined(__EMSCRIPTEN__)
        return false;
#else
        std::FILE* fp = std::fopen(candidate.c_str(), "rb");
        if (!fp) {
            return false;
        }
        std::fclose(fp);
        return true;
#endif
    };

    if (probeCandidate(clean)) {
        return clean;
    }

    std::string baseDirCopy;
    std::vector<std::string> searchDirsCopy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        baseDirCopy = baseDirectory_;
        searchDirsCopy = searchDirectories_;
    }

    if (!baseDirCopy.empty()) {
        const std::string joined = NormalizeAssetUriPath(clean, baseDirCopy);
        if (probeCandidate(joined)) {
            return joined;
        }
    }

    for (const std::string& dir : searchDirsCopy) {
        const std::string joined = NormalizeAssetUriPath(clean, dir);
        if (probeCandidate(joined)) {
            return joined;
        }
    }

    return {};
}

bool FileStreamProvider::Exists(std::string_view uri) const noexcept {
    return !ResolvePath(uri).empty();
}

std::unique_ptr<IReadStream> FileStreamProvider::OpenRead(std::string_view uri) const {
    const std::string resolved = ResolvePath(uri);
    if (resolved.empty()) {
        return nullptr;
    }
    std::FILE* fp = nullptr;
    std::size_t fileSize = 0u;
    if (!TryOpenFileRead(resolved, fp, fileSize)) {
        return nullptr;
    }
    return std::make_unique<FileReadStream>(fp, fileSize);
}

bool FileStreamProvider::ReadAll(std::string_view uri, std::vector<std::uint8_t>& outBytes) const {
    outBytes.clear();
    const std::string resolved = ResolvePath(uri);
    if (resolved.empty()) {
        return false;
    }
    std::FILE* fp = nullptr;
    std::size_t fileSize = 0u;
    if (!TryOpenFileRead(resolved, fp, fileSize)) {
        return false;
    }
    outBytes.resize(fileSize);
    const std::size_t nRead = (fileSize > 0u) ? std::fread(outBytes.data(), 1u, fileSize, fp) : 0u;
    std::fclose(fp);
    if (nRead != fileSize) {
        outBytes.clear();
        return false;
    }
    return true;
}

// ============================================================================
// DefaultFontProvider
// ============================================================================

DefaultFontProvider::DefaultFontProvider(const IStreamProvider* streamProvider) noexcept
    : streamProvider_(streamProvider) {}

DefaultFontProvider& DefaultFontProvider::Instance() noexcept {
    static DefaultFontProvider sInstance;
    return sInstance;
}

void DefaultFontProvider::SetStreamProvider(const IStreamProvider* streamProvider) noexcept {
    streamProvider_ = streamProvider;
}

bool DefaultFontProvider::LoadFontBytes(
    std::string_view uriOrFamily,
    std::vector<std::uint8_t>& outFontBytes) const {
    outFontBytes.clear();
    if (uriOrFamily.empty()) {
        return false;
    }
    const IStreamProvider& stream = streamProvider_ ? *streamProvider_ : FileStreamProvider::Default();
    if (stream.ReadAll(uriOrFamily, outFontBytes) && !outFontBytes.empty()) {
        return true;
    }
    if (!HasFontExtension(uriOrFamily)) {
        const std::string ttfUri = std::string(uriOrFamily) + ".ttf";
        if (stream.ReadAll(ttfUri, outFontBytes) && !outFontBytes.empty()) {
            return true;
        }
        const std::string otfUri = std::string(uriOrFamily) + ".otf";
        if (stream.ReadAll(otfUri, outFontBytes) && !outFontBytes.empty()) {
            return true;
        }
    }
    return false;
}

bool DefaultFontProvider::ResolveSystemFont(
    const FontRequest& request,
    FontStreamResult& outResult) const {
    outResult = FontStreamResult{};
    const IStreamProvider& stream = streamProvider_ ? *streamProvider_ : FileStreamProvider::Default();

    if (!request.familyName.empty()) {
        if (LoadFontBytes(request.familyName, outResult.bytes)) {
            outResult.resolvedFamilyName = std::string(request.familyName);
            outResult.isFallback = false;
            return true;
        }

        const std::string lowerFamily = ToLowerAscii(request.familyName);
        struct FamilyFileMapping {
            const char* familyLower;
            const char* candidatePath;
        };
        static constexpr FamilyFileMapping kKnownMappings[] = {
#if defined(_WIN32)
            {"segoe ui", "C:/Windows/Fonts/segoeui.ttf"},
            {"segoeui", "C:/Windows/Fonts/segoeui.ttf"},
            {"arial", "C:/Windows/Fonts/arial.ttf"},
            {"tahoma", "C:/Windows/Fonts/tahoma.ttf"},
            {"consolas", "C:/Windows/Fonts/consola.ttf"},
            {"courier new", "C:/Windows/Fonts/cour.ttf"},
#elif defined(__APPLE__)
            {"san francisco", "/System/Library/Fonts/SFNS.ttf"},
            {"helvetica", "/System/Library/Fonts/Helvetica.ttc"},
            {"menlo", "/System/Library/Fonts/Menlo.ttc"},
#else
            {"dejavu sans", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"},
            {"liberation sans", "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf"},
            {"noto sans", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf"},
#endif
        };

        for (const auto& m : kKnownMappings) {
            if (lowerFamily == m.familyLower && stream.ReadAll(m.candidatePath, outResult.bytes) &&
                !outResult.bytes.empty()) {
                outResult.resolvedFamilyName = std::string(request.familyName);
                outResult.isFallback = false;
                return true;
            }
        }
    }

    struct FallbackCandidate {
        const char* family;
        const char* path;
    };
    static constexpr FallbackCandidate kFallbacks[] = {
#if defined(_WIN32)
        {"Segoe UI", "C:/Windows/Fonts/segoeui.ttf"},
        {"Arial", "C:/Windows/Fonts/arial.ttf"},
        {"Tahoma", "C:/Windows/Fonts/tahoma.ttf"},
#elif defined(__APPLE__)
        {"SFNS", "/System/Library/Fonts/SFNS.ttf"},
        {"Helvetica", "/System/Library/Fonts/Helvetica.ttc"},
#else
        {"DejaVu Sans", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"},
        {"DejaVu Sans", "/usr/share/fonts/TTF/DejaVuSans.ttf"},
        {"Liberation Sans", "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf"},
#endif
    };

    for (const auto& fb : kFallbacks) {
        if (stream.ReadAll(fb.path, outResult.bytes) && !outResult.bytes.empty()) {
            outResult.resolvedFamilyName = fb.family;
            outResult.isFallback = true;
            return true;
        }
    }
    return false;
}

// ============================================================================
// NullAudioProvider
// ============================================================================

NullAudioProvider& NullAudioProvider::Instance() noexcept {
    static NullAudioProvider sInstance;
    return sInstance;
}

AudioVoiceHandle NullAudioProvider::PlaySound(const AudioTriggerDesc& desc) noexcept {
    if (desc.uri.empty()) {
        return 0u;
    }
    ++triggerCount_;
    ++activeVoiceCount_;
    return nextVoiceId_++;
}

void NullAudioProvider::StopSound(AudioVoiceHandle voice) noexcept {
    if (voice != 0u && activeVoiceCount_ > 0u) {
        --activeVoiceCount_;
    }
}

void NullAudioProvider::StopAll() noexcept {
    activeVoiceCount_ = 0u;
}

void NullAudioProvider::SetMasterVolume(float volume) noexcept {
    if (std::isnan(volume)) {
        return;
    }
    if (volume <= 0.0f) {
        masterVolume_ = 0.0f;
        return;
    }
    if (volume >= 4.0f) {
        masterVolume_ = 4.0f;
        return;
    }
    masterVolume_ = volume;
}

} // namespace aero
