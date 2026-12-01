#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace aero {

class IReadStream {
public:
    virtual ~IReadStream() = default;

    [[nodiscard]] virtual std::size_t Size() const noexcept = 0;
    [[nodiscard]] virtual std::size_t Position() const noexcept = 0;
    virtual bool Seek(std::size_t offset) noexcept = 0;
    virtual std::size_t Read(void* dst, std::size_t byteCount) noexcept = 0;

    // Optional zero-RTTI direct contiguous memory view (returns non-null for ARPK / .aerors streams).
    [[nodiscard]] virtual const std::uint8_t* TryDataView() const noexcept { return nullptr; }
};

class MemoryViewReadStream final : public IReadStream {
public:
    MemoryViewReadStream(
        const std::uint8_t* data,
        std::size_t size,
        std::shared_ptr<const void> backingPin = nullptr) noexcept
        : data_(data)
        , size_(data ? size : 0u)
        , backingPin_(std::move(backingPin)) {}

    explicit MemoryViewReadStream(std::vector<std::uint8_t>&& ownedBytes) noexcept
        : owned_(std::move(ownedBytes)) {
        data_ = owned_.data();
        size_ = owned_.size();
    }

    [[nodiscard]] std::size_t Size() const noexcept override { return size_; }
    [[nodiscard]] std::size_t Position() const noexcept override { return pos_; }

    bool Seek(std::size_t offset) noexcept override {
        if (offset > size_) {
            return false;
        }
        pos_ = offset;
        return true;
    }

    std::size_t Read(void* dst, std::size_t byteCount) noexcept override;
    [[nodiscard]] const std::uint8_t* TryDataView() const noexcept override { return data_; }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0u;
    std::size_t pos_ = 0u;
    std::shared_ptr<const void> backingPin_;
    std::vector<std::uint8_t> owned_;
};

class IStreamProvider {
public:
    virtual ~IStreamProvider() = default;

    [[nodiscard]] virtual bool Exists(std::string_view uri) const noexcept = 0;
    [[nodiscard]] virtual std::unique_ptr<IReadStream> OpenRead(std::string_view uri) const = 0;

    virtual bool ReadAll(std::string_view uri, std::vector<std::uint8_t>& outBytes) const;
};

class FileStreamProvider final : public IStreamProvider {
public:
    [[nodiscard]] static FileStreamProvider& Default() noexcept;

    void SetBaseDirectory(std::string_view baseDir);
    [[nodiscard]] std::string BaseDirectory() const;
    void AddSearchDirectory(std::string_view dirPath);
    void ClearSearchDirectories() noexcept;

    [[nodiscard]] bool Exists(std::string_view uri) const noexcept override;
    [[nodiscard]] std::unique_ptr<IReadStream> OpenRead(std::string_view uri) const override;
    bool ReadAll(std::string_view uri, std::vector<std::uint8_t>& outBytes) const override;

    [[nodiscard]] std::string ResolvePath(std::string_view uri) const;

private:
    mutable std::mutex mutex_;
    std::string baseDirectory_;
    std::vector<std::string> searchDirectories_;
};

} // namespace aero
