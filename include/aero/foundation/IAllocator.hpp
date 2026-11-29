#pragma once

#include <cstddef>
#include <cstdint>

namespace aero {

class IAllocator {
public:
    virtual ~IAllocator() = default;

    [[nodiscard]] virtual void* Alloc(
        std::size_t size,
        std::size_t alignment = alignof(std::max_align_t)) noexcept = 0;

    [[nodiscard]] virtual void* Realloc(
        void* ptr,
        std::size_t oldSize,
        std::size_t newSize,
        std::size_t alignment = alignof(std::max_align_t)) noexcept = 0;

    virtual void Free(
        void* ptr,
        std::size_t alignment = alignof(std::max_align_t)) noexcept = 0;
};

class DefaultAllocator final : public IAllocator {
public:
    [[nodiscard]] static DefaultAllocator& Instance() noexcept;

    [[nodiscard]] void* Alloc(
        std::size_t size,
        std::size_t alignment = alignof(std::max_align_t)) noexcept override;

    [[nodiscard]] void* Realloc(
        void* ptr,
        std::size_t oldSize,
        std::size_t newSize,
        std::size_t alignment = alignof(std::max_align_t)) noexcept override;

    void Free(
        void* ptr,
        std::size_t alignment = alignof(std::max_align_t)) noexcept override;
};

// Passing nullptr restores DefaultAllocator::Instance().
void SetGlobalAllocator(IAllocator* allocator) noexcept;
[[nodiscard]] IAllocator& GetGlobalAllocator() noexcept;

} // namespace aero
