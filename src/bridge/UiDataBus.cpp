#include "aero/bridge/UiDataBus.hpp"

#include <algorithm>
#include <cstring>

namespace aero {

bool UiDataBus::IsValidUtf8(std::string_view text) noexcept {
    const std::size_t n = text.size();
    std::size_t i = 0u;
    while (i < n) {
        const std::uint8_t b0 = static_cast<std::uint8_t>(text[i]);
        if (b0 <= 0x7Fu) {
            ++i;
            continue;
        }
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            if (i + 1u >= n) return false;
            const std::uint8_t b1 = static_cast<std::uint8_t>(text[i + 1u]);
            if ((b1 & 0xC0u) != 0x80u) return false;
            i += 2u;
            continue;
        }
        if (b0 >= 0xE0u && b0 <= 0xEFu) {
            if (i + 2u >= n) return false;
            const std::uint8_t b1 = static_cast<std::uint8_t>(text[i + 1u]);
            const std::uint8_t b2 = static_cast<std::uint8_t>(text[i + 2u]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
            if (b0 == 0xE0u && b1 < 0xA0u) return false;
            if (b0 == 0xEDu && b1 >= 0xA0u) return false; // UTF-16 surrogate range
            i += 3u;
            continue;
        }
        if (b0 >= 0xF0u && b0 <= 0xF4u) {
            if (i + 3u >= n) return false;
            const std::uint8_t b1 = static_cast<std::uint8_t>(text[i + 1u]);
            const std::uint8_t b2 = static_cast<std::uint8_t>(text[i + 2u]);
            const std::uint8_t b3 = static_cast<std::uint8_t>(text[i + 3u]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
            if (b0 == 0xF0u && b1 < 0x90u) return false;
            if (b0 == 0xF4u && b1 > 0x8Fu) return false;
            i += 4u;
            continue;
        }
        return false;
    }
    return true;
}

UiBusResult UiDataBus::DefineSlot(
    std::uint32_t slotId,
    std::string_view name,
    UiDataSlotKind kind,
    std::size_t structBytes,
    std::uint64_t typeTag) {
    if (!IsValidUtf8(name)) {
        return UiBusResult::InvalidUtf8;
    }
    std::size_t resolvedBytes = ExpectedKindBytes(kind);
    if (kind == UiDataSlotKind::Utf8String) {
        resolvedBytes = (structBytes > 0u) ? std::min(structBytes, kMaxSlotBytes) : kMaxSlotBytes;
    } else if (kind == UiDataSlotKind::StructBytes) {
        if (structBytes == 0u || structBytes > kMaxSlotBytes) {
            return UiBusResult::SizeMismatch;
        }
        resolvedBytes = structBytes;
    } else if (structBytes != 0u && structBytes != resolvedBytes) {
        return UiBusResult::SizeMismatch;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    SlotRecord& rec = slots_[slotId];
    rec.kind = kind;
    rec.byteSize = resolvedBytes;
    rec.typeTag = typeTag;
    rec.revision = 0u;
    rec.data.fill(0u);
    rec.name.fill('\0');
    const std::size_t copyNameLen = std::min(name.size(), kMaxSlotNameBytes - 1u);
    if (copyNameLen > 0u) {
        std::memcpy(rec.name.data(), name.data(), copyNameLen);
    }
    rec.nameLength = copyNameLen;
    return UiBusResult::Ok;
}

bool UiDataBus::HasSlot(std::uint32_t slotId) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return slots_.find(slotId) != slots_.end();
}

std::size_t UiDataBus::SlotCount() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return slots_.size();
}

std::uint64_t UiDataBus::SlotRevision(std::uint32_t slotId) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = slots_.find(slotId);
    return (it != slots_.end()) ? it->second.revision : 0u;
}

UiBusResult UiDataBus::PushScalarInternal(
    std::uint32_t slotId,
    UiDataSlotKind expectedKind,
    const void* data,
    std::size_t byteSize) noexcept {
    if (!data || byteSize == 0u || byteSize > kMaxSlotBytes) {
        return UiBusResult::InvalidArg;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = slots_.find(slotId);
    if (it == slots_.end()) {
        return UiBusResult::UnknownSlot;
    }
    SlotRecord& rec = it->second;
    if (rec.kind != expectedKind) {
        return UiBusResult::TypeMismatch;
    }
    if (rec.byteSize != byteSize) {
        return UiBusResult::SizeMismatch;
    }
    std::memcpy(rec.data.data(), data, byteSize);
    ++rec.revision;
    return UiBusResult::Ok;
}

UiBusResult UiDataBus::ReadScalarInternal(
    std::uint32_t slotId,
    UiDataSlotKind expectedKind,
    void* outData,
    std::size_t byteSize,
    std::uint64_t* outRevision) const noexcept {
    if (!outData || byteSize == 0u) {
        return UiBusResult::InvalidArg;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = slots_.find(slotId);
    if (it == slots_.end()) {
        return UiBusResult::UnknownSlot;
    }
    const SlotRecord& rec = it->second;
    if (rec.kind != expectedKind) {
        return UiBusResult::TypeMismatch;
    }
    if (rec.byteSize != byteSize) {
        return UiBusResult::SizeMismatch;
    }
    std::memcpy(outData, rec.data.data(), byteSize);
    if (outRevision) {
        *outRevision = rec.revision;
    }
    return UiBusResult::Ok;
}

UiBusResult UiDataBus::PushBool(std::uint32_t slotId, bool value) noexcept {
    const std::uint8_t b = value ? 1u : 0u;
    return PushScalarInternal(slotId, UiDataSlotKind::Bool, &b, 1u);
}

UiBusResult UiDataBus::PushInt32(std::uint32_t slotId, std::int32_t value) noexcept {
    return PushScalarInternal(slotId, UiDataSlotKind::Int32, &value, sizeof(value));
}

UiBusResult UiDataBus::PushInt64(std::uint32_t slotId, std::int64_t value) noexcept {
    return PushScalarInternal(slotId, UiDataSlotKind::Int64, &value, sizeof(value));
}

UiBusResult UiDataBus::PushFloat(std::uint32_t slotId, float value) noexcept {
    return PushScalarInternal(slotId, UiDataSlotKind::Float32, &value, sizeof(value));
}

UiBusResult UiDataBus::PushDouble(std::uint32_t slotId, double value) noexcept {
    return PushScalarInternal(slotId, UiDataSlotKind::Float64, &value, sizeof(value));
}

UiBusResult UiDataBus::PushVec2(std::uint32_t slotId, float x, float y) noexcept {
    const float v[2]{x, y};
    return PushScalarInternal(slotId, UiDataSlotKind::Vec2, v, sizeof(v));
}

UiBusResult UiDataBus::PushVec3(std::uint32_t slotId, float x, float y, float z) noexcept {
    const float v[3]{x, y, z};
    return PushScalarInternal(slotId, UiDataSlotKind::Vec3, v, sizeof(v));
}

UiBusResult UiDataBus::PushVec4(std::uint32_t slotId, float x, float y, float z, float w) noexcept {
    const float v[4]{x, y, z, w};
    return PushScalarInternal(slotId, UiDataSlotKind::Vec4, v, sizeof(v));
}

UiBusResult UiDataBus::PushString(std::uint32_t slotId, std::string_view utf8) noexcept {
    if (!IsValidUtf8(utf8)) {
        return UiBusResult::InvalidUtf8;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = slots_.find(slotId);
    if (it == slots_.end()) {
        return UiBusResult::UnknownSlot;
    }
    SlotRecord& rec = it->second;
    if (rec.kind != UiDataSlotKind::Utf8String) {
        return UiBusResult::TypeMismatch;
    }
    const std::size_t maxCopy = std::min(rec.byteSize, kMaxSlotBytes) > 0u
        ? (std::min(rec.byteSize, kMaxSlotBytes) - 1u)
        : 0u;
    if (utf8.size() > maxCopy) {
        return UiBusResult::SizeMismatch;
    }
    rec.data.fill(0u);
    if (!utf8.empty()) {
        std::memcpy(rec.data.data(), utf8.data(), utf8.size());
    }
    ++rec.revision;
    return UiBusResult::Ok;
}

UiBusResult UiDataBus::PushStruct(
    std::uint32_t slotId,
    const void* data,
    std::size_t byteSize,
    std::uint64_t typeTag) noexcept {
    if (!data || byteSize == 0u || byteSize > kMaxSlotBytes) {
        return UiBusResult::InvalidArg;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = slots_.find(slotId);
    if (it == slots_.end()) {
        return UiBusResult::UnknownSlot;
    }
    SlotRecord& rec = it->second;
    if (rec.kind != UiDataSlotKind::StructBytes) {
        return UiBusResult::TypeMismatch;
    }
    if (rec.byteSize != byteSize) {
        return UiBusResult::SizeMismatch;
    }
    if (rec.typeTag != 0u && typeTag != 0u && rec.typeTag != typeTag) {
        return UiBusResult::TypeMismatch;
    }
    std::memcpy(rec.data.data(), data, byteSize);
    ++rec.revision;
    return UiBusResult::Ok;
}

UiBusResult UiDataBus::ReadBool(std::uint32_t slotId, bool& outValue, std::uint64_t* outRevision) const noexcept {
    std::uint8_t b = 0u;
    const UiBusResult r = ReadScalarInternal(slotId, UiDataSlotKind::Bool, &b, 1u, outRevision);
    if (r == UiBusResult::Ok) {
        outValue = (b != 0u);
    }
    return r;
}

UiBusResult UiDataBus::ReadInt32(std::uint32_t slotId, std::int32_t& outValue, std::uint64_t* outRevision) const noexcept {
    return ReadScalarInternal(slotId, UiDataSlotKind::Int32, &outValue, sizeof(outValue), outRevision);
}

UiBusResult UiDataBus::ReadInt64(std::uint32_t slotId, std::int64_t& outValue, std::uint64_t* outRevision) const noexcept {
    return ReadScalarInternal(slotId, UiDataSlotKind::Int64, &outValue, sizeof(outValue), outRevision);
}

UiBusResult UiDataBus::ReadFloat(std::uint32_t slotId, float& outValue, std::uint64_t* outRevision) const noexcept {
    return ReadScalarInternal(slotId, UiDataSlotKind::Float32, &outValue, sizeof(outValue), outRevision);
}

UiBusResult UiDataBus::ReadDouble(std::uint32_t slotId, double& outValue, std::uint64_t* outRevision) const noexcept {
    return ReadScalarInternal(slotId, UiDataSlotKind::Float64, &outValue, sizeof(outValue), outRevision);
}

UiBusResult UiDataBus::ReadVec2(std::uint32_t slotId, float& outX, float& outY, std::uint64_t* outRevision) const noexcept {
    float v[2]{};
    const UiBusResult r = ReadScalarInternal(slotId, UiDataSlotKind::Vec2, v, sizeof(v), outRevision);
    if (r == UiBusResult::Ok) {
        outX = v[0];
        outY = v[1];
    }
    return r;
}

UiBusResult UiDataBus::ReadVec3(std::uint32_t slotId, float& outX, float& outY, float& outZ, std::uint64_t* outRevision) const noexcept {
    float v[3]{};
    const UiBusResult r = ReadScalarInternal(slotId, UiDataSlotKind::Vec3, v, sizeof(v), outRevision);
    if (r == UiBusResult::Ok) {
        outX = v[0];
        outY = v[1];
        outZ = v[2];
    }
    return r;
}

UiBusResult UiDataBus::ReadVec4(std::uint32_t slotId, float& outX, float& outY, float& outZ, float& outW, std::uint64_t* outRevision) const noexcept {
    float v[4]{};
    const UiBusResult r = ReadScalarInternal(slotId, UiDataSlotKind::Vec4, v, sizeof(v), outRevision);
    if (r == UiBusResult::Ok) {
        outX = v[0];
        outY = v[1];
        outZ = v[2];
        outW = v[3];
    }
    return r;
}

UiBusResult UiDataBus::ReadString(
    std::uint32_t slotId,
    char* outBuffer,
    std::size_t bufferCapacity,
    std::size_t* outLength,
    std::uint64_t* outRevision) const noexcept {
    if (!outBuffer || bufferCapacity == 0u) {
        return UiBusResult::InvalidArg;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = slots_.find(slotId);
    if (it == slots_.end()) {
        return UiBusResult::UnknownSlot;
    }
    const SlotRecord& rec = it->second;
    if (rec.kind != UiDataSlotKind::Utf8String) {
        return UiBusResult::TypeMismatch;
    }
    const char* raw = reinterpret_cast<const char*>(rec.data.data());
    const std::size_t maxLen = std::min(rec.byteSize, kMaxSlotBytes);
    const std::size_t len = ::strnlen(raw, maxLen);
    if (len + 1u > bufferCapacity) {
        return UiBusResult::SizeMismatch;
    }
    if (len > 0u) {
        std::memcpy(outBuffer, raw, len);
    }
    outBuffer[len] = '\0';
    if (outLength) *outLength = len;
    if (outRevision) *outRevision = rec.revision;
    return UiBusResult::Ok;
}

UiBusResult UiDataBus::ReadString(
    std::uint32_t slotId,
    std::string& outString,
    std::uint64_t* outRevision) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = slots_.find(slotId);
    if (it == slots_.end()) {
        return UiBusResult::UnknownSlot;
    }
    const SlotRecord& rec = it->second;
    if (rec.kind != UiDataSlotKind::Utf8String) {
        return UiBusResult::TypeMismatch;
    }
    const char* raw = reinterpret_cast<const char*>(rec.data.data());
    const std::size_t maxLen = std::min(rec.byteSize, kMaxSlotBytes);
    const std::size_t len = ::strnlen(raw, maxLen);
    outString.assign(raw, len);
    if (outRevision) *outRevision = rec.revision;
    return UiBusResult::Ok;
}

UiBusResult UiDataBus::ReadStruct(
    std::uint32_t slotId,
    void* outData,
    std::size_t byteSize,
    std::uint64_t* outRevision,
    std::uint64_t expectedTypeTag) const noexcept {
    if (!outData || byteSize == 0u) {
        return UiBusResult::InvalidArg;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = slots_.find(slotId);
    if (it == slots_.end()) {
        return UiBusResult::UnknownSlot;
    }
    const SlotRecord& rec = it->second;
    if (rec.kind != UiDataSlotKind::StructBytes) {
        return UiBusResult::TypeMismatch;
    }
    if (rec.byteSize != byteSize) {
        return UiBusResult::SizeMismatch;
    }
    if (rec.typeTag != 0u && expectedTypeTag != 0u && rec.typeTag != expectedTypeTag) {
        return UiBusResult::TypeMismatch;
    }
    std::memcpy(outData, rec.data.data(), byteSize);
    if (outRevision) *outRevision = rec.revision;
    return UiBusResult::Ok;
}

void UiDataBus::SetRawEventCallback(RawEventCallbackFn callback, void* userData) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    rawCallback_ = callback;
    rawUserData_ = userData;
}

void UiDataBus::SetEventCallback(EventCallbackFn callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    eventCallback_ = std::move(callback);
}

UiBusResult UiDataBus::EmitEvent(
    std::uint32_t eventId,
    std::string_view name,
    const void* payload,
    std::size_t payloadSize) {
    if (!IsValidUtf8(name)) {
        return UiBusResult::InvalidUtf8;
    }
    if (payloadSize > 0u && !payload) {
        return UiBusResult::InvalidArg;
    }
    if (payloadSize > sizeof(UiBusEvent::payload)) {
        return UiBusResult::SizeMismatch;
    }
    UiBusEvent ev{};
    ev.eventId = eventId;
    ev.payloadSize = static_cast<std::uint32_t>(payloadSize);
    const std::size_t copyName = std::min(name.size(), ev.name.size() - 1u);
    if (copyName > 0u) {
        std::memcpy(ev.name.data(), name.data(), copyName);
    }
    if (payloadSize > 0u) {
        std::memcpy(ev.payload.data(), payload, payloadSize);
    }

    RawEventCallbackFn rawCb = nullptr;
    void* rawUd = nullptr;
    EventCallbackFn cppCb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (eventCount_ == kEventQueueCapacity) {
            eventHead_ = (eventHead_ + 1u) % kEventQueueCapacity;
            --eventCount_;
        }
        eventQueue_[eventTail_] = ev;
        eventTail_ = (eventTail_ + 1u) % kEventQueueCapacity;
        ++eventCount_;
        rawCb = rawCallback_;
        rawUd = rawUserData_;
        cppCb = eventCallback_;
    }
    if (rawCb) {
        rawCb(ev, rawUd);
    }
    if (cppCb) {
        cppCb(ev);
    }
    return UiBusResult::Ok;
}

bool UiDataBus::PollEvent(UiBusEvent& outEvent) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (eventCount_ == 0u) {
        return false;
    }
    outEvent = eventQueue_[eventHead_];
    eventHead_ = (eventHead_ + 1u) % kEventQueueCapacity;
    --eventCount_;
    return true;
}

std::size_t UiDataBus::PendingEventCount() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return eventCount_;
}

} // namespace aero
