#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>

namespace aero {

enum class UiDataSlotKind : std::uint8_t {
    Bool = 0,
    Int32 = 1,
    Int64 = 2,
    Float32 = 3,
    Float64 = 4,
    Vec2 = 5,
    Vec3 = 6,
    Vec4 = 7,
    Utf8String = 8,
    StructBytes = 9,
};

enum class UiBusResult : std::uint8_t {
    Ok = 0,
    InvalidArg = 1,
    UnknownSlot = 2,
    TypeMismatch = 3,
    SizeMismatch = 4,
    InvalidUtf8 = 5,
};

struct UiBusEvent {
    std::uint32_t eventId = 0u;
    std::uint32_t payloadSize = 0u;
    std::array<char, 64> name{};
    std::array<std::uint8_t, 256> payload{};
};

class UiDataBus final {
public:
    static constexpr std::size_t kMaxSlotBytes = 512u;
    static constexpr std::size_t kMaxSlotNameBytes = 64u;
    static constexpr std::size_t kEventQueueCapacity = 64u;

    using RawEventCallbackFn = void (*)(const UiBusEvent& ev, void* userData);
    using EventCallbackFn = std::function<void(const UiBusEvent& ev)>;

    UiDataBus() = default;
    ~UiDataBus() = default;

    UiDataBus(const UiDataBus&) = delete;
    UiDataBus& operator=(const UiDataBus&) = delete;

    [[nodiscard]] static bool IsValidUtf8(std::string_view text) noexcept;

    UiBusResult DefineSlot(
        std::uint32_t slotId,
        std::string_view name,
        UiDataSlotKind kind,
        std::size_t structBytes = 0u,
        std::uint64_t typeTag = 0u);

    [[nodiscard]] bool HasSlot(std::uint32_t slotId) const noexcept;
    [[nodiscard]] std::size_t SlotCount() const noexcept;
    [[nodiscard]] std::uint64_t SlotRevision(std::uint32_t slotId) const noexcept;

    UiBusResult PushBool(std::uint32_t slotId, bool value) noexcept;
    UiBusResult PushInt32(std::uint32_t slotId, std::int32_t value) noexcept;
    UiBusResult PushInt64(std::uint32_t slotId, std::int64_t value) noexcept;
    UiBusResult PushFloat(std::uint32_t slotId, float value) noexcept;
    UiBusResult PushDouble(std::uint32_t slotId, double value) noexcept;
    UiBusResult PushVec2(std::uint32_t slotId, float x, float y) noexcept;
    UiBusResult PushVec3(std::uint32_t slotId, float x, float y, float z) noexcept;
    UiBusResult PushVec4(std::uint32_t slotId, float x, float y, float z, float w) noexcept;
    UiBusResult PushString(std::uint32_t slotId, std::string_view utf8) noexcept;
    UiBusResult PushStruct(
        std::uint32_t slotId,
        const void* data,
        std::size_t byteSize,
        std::uint64_t typeTag = 0u) noexcept;

    UiBusResult ReadBool(std::uint32_t slotId, bool& outValue, std::uint64_t* outRevision = nullptr) const noexcept;
    UiBusResult ReadInt32(std::uint32_t slotId, std::int32_t& outValue, std::uint64_t* outRevision = nullptr) const noexcept;
    UiBusResult ReadInt64(std::uint32_t slotId, std::int64_t& outValue, std::uint64_t* outRevision = nullptr) const noexcept;
    UiBusResult ReadFloat(std::uint32_t slotId, float& outValue, std::uint64_t* outRevision = nullptr) const noexcept;
    UiBusResult ReadDouble(std::uint32_t slotId, double& outValue, std::uint64_t* outRevision = nullptr) const noexcept;
    UiBusResult ReadVec2(std::uint32_t slotId, float& outX, float& outY, std::uint64_t* outRevision = nullptr) const noexcept;
    UiBusResult ReadVec3(std::uint32_t slotId, float& outX, float& outY, float& outZ, std::uint64_t* outRevision = nullptr) const noexcept;
    UiBusResult ReadVec4(std::uint32_t slotId, float& outX, float& outY, float& outZ, float& outW, std::uint64_t* outRevision = nullptr) const noexcept;
    UiBusResult ReadString(
        std::uint32_t slotId,
        char* outBuffer,
        std::size_t bufferCapacity,
        std::size_t* outLength = nullptr,
        std::uint64_t* outRevision = nullptr) const noexcept;
    UiBusResult ReadString(
        std::uint32_t slotId,
        std::string& outString,
        std::uint64_t* outRevision = nullptr) const;
    UiBusResult ReadStruct(
        std::uint32_t slotId,
        void* outData,
        std::size_t byteSize,
        std::uint64_t* outRevision = nullptr,
        std::uint64_t expectedTypeTag = 0u) const noexcept;

    template <typename T>
    UiBusResult Push(std::uint32_t slotId, const T& value, std::uint64_t typeTag = 0u) noexcept {
        static_assert(std::is_trivially_copyable_v<T>, "UiDataBus::Push<T> requires trivially copyable POD");
        static_assert(sizeof(T) <= kMaxSlotBytes, "UiDataBus::Push<T> exceeds kMaxSlotBytes");
        return PushStruct(slotId, &value, sizeof(T), typeTag);
    }

    template <typename T>
    UiBusResult Read(
        std::uint32_t slotId,
        T& outValue,
        std::uint64_t* outRevision = nullptr,
        std::uint64_t expectedTypeTag = 0u) const noexcept {
        static_assert(std::is_trivially_copyable_v<T>, "UiDataBus::Read<T> requires trivially copyable POD");
        static_assert(sizeof(T) <= kMaxSlotBytes, "UiDataBus::Read<T> exceeds kMaxSlotBytes");
        return ReadStruct(slotId, &outValue, sizeof(T), outRevision, expectedTypeTag);
    }

    void SetRawEventCallback(RawEventCallbackFn callback, void* userData) noexcept;
    void SetEventCallback(EventCallbackFn callback);
    UiBusResult EmitEvent(
        std::uint32_t eventId,
        std::string_view name,
        const void* payload = nullptr,
        std::size_t payloadSize = 0u);
    bool PollEvent(UiBusEvent& outEvent) noexcept;
    [[nodiscard]] std::size_t PendingEventCount() const noexcept;

private:
    struct SlotRecord {
        UiDataSlotKind kind = UiDataSlotKind::Bool;
        std::size_t byteSize = 0u;
        std::uint64_t typeTag = 0u;
        std::uint64_t revision = 0u;
        std::size_t nameLength = 0u;
        std::array<char, kMaxSlotNameBytes> name{};
        alignas(16) std::array<std::uint8_t, kMaxSlotBytes> data{};
    };

    static constexpr std::size_t ExpectedKindBytes(UiDataSlotKind kind) noexcept {
        switch (kind) {
            case UiDataSlotKind::Bool: return 1u;
            case UiDataSlotKind::Int32: return 4u;
            case UiDataSlotKind::Int64: return 8u;
            case UiDataSlotKind::Float32: return 4u;
            case UiDataSlotKind::Float64: return 8u;
            case UiDataSlotKind::Vec2: return 8u;
            case UiDataSlotKind::Vec3: return 12u;
            case UiDataSlotKind::Vec4: return 16u;
            default: return 0u;
        }
    }

    UiBusResult PushScalarInternal(
        std::uint32_t slotId,
        UiDataSlotKind expectedKind,
        const void* data,
        std::size_t byteSize) noexcept;
    UiBusResult ReadScalarInternal(
        std::uint32_t slotId,
        UiDataSlotKind expectedKind,
        void* outData,
        std::size_t byteSize,
        std::uint64_t* outRevision) const noexcept;

    mutable std::mutex mutex_;
    std::unordered_map<std::uint32_t, SlotRecord> slots_;

    std::array<UiBusEvent, kEventQueueCapacity> eventQueue_{};
    std::size_t eventHead_ = 0u;
    std::size_t eventTail_ = 0u;
    std::size_t eventCount_ = 0u;
    RawEventCallbackFn rawCallback_ = nullptr;
    void* rawUserData_ = nullptr;
    EventCallbackFn eventCallback_;
};

} // namespace aero
