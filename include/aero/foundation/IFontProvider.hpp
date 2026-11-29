#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace aero {

class IStreamProvider;

struct FontRequest {
    std::string_view familyName;
    std::uint16_t weight = 400u;
    bool italic = false;
    std::uint32_t codePointHint = 0u;
};

struct FontStreamResult {
    std::vector<std::uint8_t> bytes;
    std::string resolvedFamilyName;
    std::uint32_t faceIndex = 0u;
    bool isFallback = false;
};

class IFontProvider {
public:
    virtual ~IFontProvider() = default;

    virtual bool LoadFontBytes(
        std::string_view uriOrFamily,
        std::vector<std::uint8_t>& outFontBytes) const = 0;

    virtual bool ResolveSystemFont(
        const FontRequest& request,
        FontStreamResult& outResult) const = 0;
};

class DefaultFontProvider final : public IFontProvider {
public:
    explicit DefaultFontProvider(const IStreamProvider* streamProvider = nullptr) noexcept;

    [[nodiscard]] static DefaultFontProvider& Instance() noexcept;

    void SetStreamProvider(const IStreamProvider* streamProvider) noexcept;
    [[nodiscard]] const IStreamProvider* StreamProvider() const noexcept { return streamProvider_; }

    bool LoadFontBytes(
        std::string_view uriOrFamily,
        std::vector<std::uint8_t>& outFontBytes) const override;

    bool ResolveSystemFont(
        const FontRequest& request,
        FontStreamResult& outResult) const override;

private:
    const IStreamProvider* streamProvider_ = nullptr;
};

} // namespace aero
