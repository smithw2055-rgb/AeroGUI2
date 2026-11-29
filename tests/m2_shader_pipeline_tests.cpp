#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "aero/foundation/ColorEncoding.hpp"
#include "aero/render/BakedShaders.hpp"
#include "aero/render/PagedRenderTree.hpp"
#include "aero/render/RenderDevice.hpp"
#include "aero/render/RenderFramePacket.hpp"
#include "aero/render/SoftwareRasterizer.hpp"
#include "aero/render/SoftwareRenderDevice.hpp"
#include "aero/render/UIResourceStore.hpp"
#include "aero/render/UploadRing.hpp"
#include "aero/render/ZeroCopyGpuStream.hpp"
#include "aero/visual/VisualRenderAdapter.hpp"
#include "aero/visual/VisualTree.hpp"

#ifndef AERO_SHADER_BAKER_EXE
#define AERO_SHADER_BAKER_EXE ""
#endif
#ifndef AERO_SHADERS_DIR
#define AERO_SHADERS_DIR ""
#endif
#ifndef AERO_TEST_TEMP_DIR
#define AERO_TEST_TEMP_DIR "."
#endif

namespace {

namespace fs = std::filesystem;

#define M2_CHECK(cond)                                                                         \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #cond "\n";          \
            return false;                                                                      \
        }                                                                                      \
    } while (false)

int RunCommand(const std::string& cmd) {
#if defined(_WIN32)
    return std::system(("\"" + cmd + "\"").c_str());
#else
    return std::system(cmd.c_str());
#endif
}

bool ReadBytes(const fs::path& p, std::vector<std::uint8_t>& out) {
    std::ifstream ifs(p, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return false;
    const auto sz = ifs.tellg();
    if (sz <= 0) return false;
    out.resize(static_cast<std::size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    return static_cast<bool>(ifs.read(reinterpret_cast<char*>(out.data()), sz));
}

std::string ReadText(const fs::path& p) {
    std::vector<std::uint8_t> b;
    if (!ReadBytes(p, b)) return {};
    return std::string(b.begin(), b.end());
}

void EmitTestQuad(
    std::vector<aero::AeroVertex>& dst,
    float x0,
    float y0,
    float x1,
    float y1,
    std::uint32_t rgba,
    aero::AeroPrimType prim,
    std::uint16_t flags = 0u) {
    const float hw = (x1 - x0) * 0.5f;
    const float hh = (y1 - y0) * 0.5f;
    const bool useUv01 = (prim == aero::AeroPrimType::TexturedQuad ||
                          prim == aero::AeroPrimType::SdfTextGlyph ||
                          prim == aero::AeroPrimType::MsdfVectorPath);
    const std::uint16_t rawPrim = (prim == aero::AeroPrimType::GradientRoundedRect)
        ? static_cast<std::uint16_t>(0x0008u)
        : static_cast<std::uint16_t>(prim);
    aero::AeroVertex v0{x0, y0, useUv01 ? 0.0f : -hw, useUv01 ? 0.0f : -hh, rgba, rawPrim, flags};
    aero::AeroVertex v1{x1, y0, useUv01 ? 1.0f :  hw, useUv01 ? 0.0f : -hh, rgba, rawPrim, flags};
    aero::AeroVertex v2{x1, y1, useUv01 ? 1.0f :  hw, useUv01 ? 1.0f :  hh, rgba, rawPrim, flags};
    aero::AeroVertex v3{x0, y1, useUv01 ? 0.0f : -hw, useUv01 ? 1.0f :  hh, rgba, rawPrim, flags};
    dst.push_back(v0);
    dst.push_back(v1);
    dst.push_back(v2);
    dst.push_back(v3);
}

bool VerifySpirvStructural(const void* data, std::size_t sizeBytes) {
    if (!data || sizeBytes < 20u || (sizeBytes % 4u) != 0u) return false;
    const std::size_t wordCount = sizeBytes / 4u;
    std::vector<std::uint32_t> words(wordCount);
    std::memcpy(words.data(), data, sizeBytes);
    if (words[0] != 0x07230203u || words[1] < 0x00010000u || words[3] == 0u) return false;

    std::unordered_set<std::uint32_t> voidTypes;
    std::unordered_map<std::uint32_t, std::uint32_t> valTypes;
    std::uint32_t curFuncRet = 0u;
    bool inFunc = false;

    auto isTypedOp = [](std::uint16_t op) {
        if (op == 12u || op == 55u || op == 57u || op == 59u || op == 61u || op == 65u ||
            op == 79u || op == 80u || op == 81u || op == 86u || op == 87u || op == 88u ||
            op == 95u || op == 103u || op == 124u || op == 148u || op == 209u) return true;
        if (op >= 41u && op <= 44u) return true;
        if (op >= 109u && op <= 112u) return true;
        if (op >= 126u && op <= 140u) return true;
        if (op >= 164u && op <= 200u) return true;
        return false;
    };

    std::size_t idx = 5u;
    while (idx < wordCount) {
        const std::uint32_t wc = words[idx] >> 16u;
        const std::uint16_t op = static_cast<std::uint16_t>(words[idx] & 0xFFFFu);
        if (wc == 0u || idx + wc > wordCount) return false;
        if (op == 19u && wc >= 2u) voidTypes.insert(words[idx + 1u]);
        if (op == 23u && wc >= 4u) {
            const std::uint32_t compCount = words[idx + 3u];
            if (compCount < 2u || compCount > 4u) return false;
        }
        if (isTypedOp(op) && wc >= 3u) valTypes[words[idx + 2u]] = words[idx + 1u];
        if (op == 54u && wc >= 5u) {
            inFunc = true;
            curFuncRet = words[idx + 1u];
        } else if (op == 56u) {
            inFunc = false;
            curFuncRet = 0u;
        } else if (op == 253u) {
            if (!inFunc || voidTypes.find(curFuncRet) == voidTypes.end()) return false;
        } else if (op == 254u) {
            if (!inFunc || voidTypes.find(curFuncRet) != voidTypes.end()) return false;
            if (wc >= 2u) {
                auto it = valTypes.find(words[idx + 1u]);
                if (it != valTypes.end() && it->second != curFuncRet) return false;
            }
        }
        idx += wc;
    }
    return !inFunc;
}

bool HasWordToken(std::string_view sv, std::string_view tok) {
    std::size_t pos = 0u;
    while ((pos = sv.find(tok, pos)) != std::string_view::npos) {
        const bool leftOk = (pos == 0u) || (!std::isalnum(static_cast<unsigned char>(sv[pos - 1u])) && sv[pos - 1u] != '_');
        const std::size_t endP = pos + tok.size();
        const bool rightOk = (endP == sv.size()) || (!std::isalnum(static_cast<unsigned char>(sv[endP])) && sv[endP] != '_');
        if (leftOk && rightOk) return true;
        pos += tok.size();
    }
    return false;
}

bool TestBuiltinBakedShadersContract() {
    const aero::BuiltinShaderId ids[] = {
        aero::BuiltinShaderId::UberUi,
        aero::BuiltinShaderId::EffectPostProcess,
        aero::BuiltinShaderId::PlasmaBrush,
    };
    const aero::ShaderTargetFormat fmts[] = {
        aero::ShaderTargetFormat::Dxbc,
        aero::ShaderTargetFormat::Dxil,
        aero::ShaderTargetFormat::Spirv,
        aero::ShaderTargetFormat::Msl,
        aero::ShaderTargetFormat::Glsl330,
        aero::ShaderTargetFormat::GlslEs300,
        aero::ShaderTargetFormat::Wgsl,
    };
    for (const auto id : ids) {
        for (const auto fmt : fmts) {
            for (const auto st : {aero::ShaderStage::Vertex, aero::ShaderStage::Pixel}) {
                const aero::ShaderBlobView view = aero::GetBuiltinShaderBlob(id, fmt, st);
                M2_CHECK(view.IsValid());
                M2_CHECK(view.size >= 16u);
                if (fmt == aero::ShaderTargetFormat::Spirv) {
                    M2_CHECK(VerifySpirvStructural(view.data, view.size));
                } else if (fmt == aero::ShaderTargetFormat::Dxbc || fmt == aero::ShaderTargetFormat::Dxil) {
                    const auto* b = static_cast<const char*>(view.data);
                    M2_CHECK(b[0] == 'D' && b[1] == 'X' && b[2] == 'B' && b[3] == 'C');
                } else if (fmt == aero::ShaderTargetFormat::Glsl330) {
                    const std::string_view sv(static_cast<const char*>(view.data), view.size);
                    M2_CHECK(sv.find("#version 330 core") != std::string_view::npos);
                } else if (fmt == aero::ShaderTargetFormat::GlslEs300) {
                    const std::string_view sv(static_cast<const char*>(view.data), view.size);
                    M2_CHECK(sv.find("#version 300 es") != std::string_view::npos);
                } else if (fmt == aero::ShaderTargetFormat::Msl) {
                    const std::string_view sv(static_cast<const char*>(view.data), view.size);
                    M2_CHECK(sv.find("#include <metal_stdlib>") != std::string_view::npos);
                    for (const char* badTok : {"vec2", "vec3", "vec4", "ivec2", "uvec2", "bvec2"}) {
                        M2_CHECK(!HasWordToken(sv, badTok));
                    }
                    M2_CHECK(sv.find("textureLod(") == std::string_view::npos);
                    M2_CHECK(sv.find("texelFetch(") == std::string_view::npos);
                    M2_CHECK(sv.find("textureSize(") == std::string_view::npos);
                    M2_CHECK(sv.find("dFdx(") == std::string_view::npos);
                    M2_CHECK(sv.find("dFdy(") == std::string_view::npos);
                    M2_CHECK(sv.find("uintBitsToFloat(") == std::string_view::npos);
                    M2_CHECK(sv.find("floatBitsToUint(") == std::string_view::npos);
                    // Ensure no bare GLSL texture( call (distinct from [[texture(N)]])
                    std::size_t tp = 0u;
                    while ((tp = sv.find("texture(", tp)) != std::string_view::npos) {
                        const bool isAttr = (tp >= 2u && sv[tp - 1u] == '[' && sv[tp - 2u] == '[');
                        M2_CHECK(isAttr);
                        tp += 8u;
                    }
                    // Ensure [[buffer]] / [[texture]] / [[sampler]] appear ONLY on vertex/fragment entry signatures
                    std::istringstream iss{std::string(sv)};
                    std::string line;
                    while (std::getline(iss, line)) {
                        if (line.find("[[buffer(") != std::string::npos ||
                            line.find("[[texture(") != std::string::npos ||
                            line.find("[[sampler(") != std::string::npos) {
                            M2_CHECK(line.rfind("vertex ", 0u) == 0u || line.rfind("fragment ", 0u) == 0u);
                        }
                    }
                    M2_CHECK(sv.find("AeroBuildVertex(_in, _vertexId") != std::string_view::npos);
                } else if (fmt == aero::ShaderTargetFormat::Wgsl) {
                    const std::string_view sv(static_cast<const char*>(view.data), view.size);
                    M2_CHECK(sv.find("@vertex") != std::string_view::npos);
                    M2_CHECK(sv.find("@fragment") != std::string_view::npos);
                    M2_CHECK(sv.find("clamp(mix(vec3<f32>(lum, lum, lum), straight, sat), 0.0, 1.0)") == std::string_view::npos);
                    if (id == aero::BuiltinShaderId::UberUi) {
                        const std::size_t fragPos = sv.find("@fragment");
                        M2_CHECK(fragPos != std::string_view::npos);
                        const std::string_view fragSv = sv.substr(fragPos);
                        M2_CHECK(fragSv.find("textureSample(") == std::string_view::npos);
                        std::istringstream iss{std::string(fragSv)};
                        std::string line;
                        while (std::getline(iss, line)) {
                            if (line.rfind("        ", 0u) == 0u) {
                                M2_CHECK(line.find("fwidth(") == std::string::npos);
                            }
                        }
                    }
                }
            }
        }
    }

    aero::CustomShaderPackage plasmaPkg{};
    M2_CHECK(aero::BuildBuiltinCustomShaderPackage(aero::BuiltinShaderId::PlasmaBrush, aero::BackendKind::OpenGL, plasmaPkg));
    M2_CHECK(plasmaPkg.shaderKey == aero::kBuiltinPlasmaShaderKey);
    M2_CHECK(plasmaPkg.userParamBytes == 64u);
    M2_CHECK(plasmaPkg.customTextureSlots == 2u);
    M2_CHECK(aero::ValidateCustomShaderPackage(plasmaPkg));
    return true;
}

bool TestShaderBakerCliAndNegativeCases() {
    const fs::path baker(AERO_SHADER_BAKER_EXE);
    const fs::path shadersDir(AERO_SHADERS_DIR);
    M2_CHECK(fs::is_regular_file(baker));
    M2_CHECK(fs::is_directory(shadersDir));

    const fs::path workDir = fs::path(AERO_TEST_TEMP_DIR) / "m2_baker_cli";
    std::error_code ec;
    fs::remove_all(workDir, ec);
    fs::create_directories(workDir, ec);

    // 1. --help mentions all target names
    const fs::path helpTxt = workDir / "help.txt";
    M2_CHECK(RunCommand("\"" + baker.string() + "\" --help > \"" + helpTxt.string() + "\" 2>&1") == 0);
    const std::string help = ReadText(helpTxt);
    for (const char* tok : {"dxbc", "dxil", "spirv", "msl", "glsl", "wgsl"}) {
        M2_CHECK(help.find(tok) != std::string::npos);
    }

    // 2. --out-dir emits >= 7 non-empty backend files for AeroUber.hlsl
    const fs::path outDir = workDir / "uber_out";
    M2_CHECK(RunCommand("\"" + baker.string() + "\" --in \"" + (shadersDir / "AeroUber.hlsl").string() +
                        "\" --out-dir \"" + outDir.string() + "\"") == 0);
    int nonEmpty = 0;
    for (const auto& entry : fs::recursive_directory_iterator(outDir, ec)) {
        if (entry.is_regular_file() && entry.file_size() > 0u) {
            ++nonEmpty;
        }
    }
    M2_CHECK(nonEmpty >= 7);

    // 3. --out-ashader emits valid ASHD container for AeroPlasmaBrush.hlsl
    const fs::path ashaderPath = workDir / "plasma.ashader";
    M2_CHECK(RunCommand("\"" + baker.string() + "\" --in \"" + (shadersDir / "AeroPlasmaBrush.hlsl").string() +
                        "\" --entry CustomBrushMain --out-ashader \"" + ashaderPath.string() + "\"") == 0);
    std::vector<std::uint8_t> ashaderBytes;
    M2_CHECK(ReadBytes(ashaderPath, ashaderBytes));
    M2_CHECK(ashaderBytes.size() > 32u);

    std::string entryStorage;
    std::string err;
    for (const auto bk : {aero::BackendKind::D3D11, aero::BackendKind::D3D12, aero::BackendKind::Vulkan,
                          aero::BackendKind::Metal, aero::BackendKind::OpenGL, aero::BackendKind::WebGL2,
                          aero::BackendKind::WebGPU}) {
        aero::CustomShaderPackage pkg{};
        M2_CHECK(aero::ParseAshaderPackage(ashaderBytes.data(), ashaderBytes.size(), bk, pkg, &entryStorage, &err));
        M2_CHECK(entryStorage == "CustomBrushMain");
        M2_CHECK(pkg.userParamBytes == 64u);
        M2_CHECK(pkg.customTextureSlots <= 2u);
        M2_CHECK(pkg.pixelBytecode != nullptr && pkg.pixelBytecodeSize > 0u);
    }

    // 4. Negative cases: missing file, malformed HLSL, unknown target, oversized UserParams
    M2_CHECK(RunCommand("\"" + baker.string() + "\" --in \"" + (workDir / "missing_xyz.hlsl").string() +
                        "\" --out-dir \"" + outDir.string() + "\"") != 0);
    {
        const fs::path badHlsl = workDir / "broken.hlsl";
        std::ofstream ofs(badHlsl, std::ios::binary);
        ofs << "float4 main( : SV_Position { return @@@; }";
    }
    M2_CHECK(RunCommand("\"" + baker.string() + "\" --in \"" + (workDir / "broken.hlsl").string() +
                        "\" --out-dir \"" + outDir.string() + "\"") != 0);
    M2_CHECK(RunCommand("\"" + baker.string() + "\" --in \"" + (shadersDir / "AeroUber.hlsl").string() +
                        "\" --target invalid_xyz --out-dir \"" + outDir.string() + "\"") != 0);
    {
        const fs::path bigCb = workDir / "too_big_cb.hlsl";
        std::ofstream ofs(bigCb, std::ios::binary);
        ofs << "cbuffer UserParams : register(b1) {\n";
        for (int i = 0; i < 9; ++i) ofs << "    float4 v" << i << ";\n"; // 144B > 128B
        ofs << "};\n"
               "float4 VSMain(float2 p : POSITION) : SV_Position { return float4(p, 0.0, 1.0); }\n"
               "float4 CustomBrushMain(float4 p : SV_Position) : SV_Target { return v0; }\n";
    }
    M2_CHECK(RunCommand("\"" + baker.string() + "\" --in \"" + (workDir / "too_big_cb.hlsl").string() +
                        "\" --entry CustomBrushMain --out-ashader \"" + (workDir / "big.ashader").string() + "\"") != 0);

    // 5. Custom --vs-entry MyVS --entry MyPS compilation (no AeroBuildVertex) & arbitrary b1 > 128B rejection
    {
        const fs::path customHlsl = workDir / "custom_entries.hlsl";
        {
            std::ofstream ofs(customHlsl, std::ios::binary);
            ofs << "cbuffer CustomCB : register(b1) {\n"
                   "    float4 u_Tint;\n"
                   "};\n"
                   "float4 MyVS(float2 p : POSITION) : SV_Position {\n"
                   "    return float4(p, 0.0, 1.0);\n"
                   "}\n"
                   "float4 MyPS(float4 pos : SV_Position) : SV_Target {\n"
                   "    return u_Tint;\n"
                   "}\n";
        }
        const fs::path customOut = workDir / "custom_out";
        M2_CHECK(RunCommand("\"" + baker.string() + "\" --in \"" + customHlsl.string() +
                            "\" --vs-entry MyVS --entry MyPS --out-dir \"" + customOut.string() + "\"") == 0);
        const std::string vsGlsl = ReadText(customOut / "custom_entries.vs.glsl330");
        const std::string psGlsl = ReadText(customOut / "custom_entries.ps.glsl330");
        M2_CHECK(vsGlsl.find("MyPS") == std::string::npos);
        M2_CHECK(vsGlsl.find("gl_Position =") != std::string::npos);
        M2_CHECK(psGlsl.find("MyVS") == std::string::npos);
        std::vector<std::uint8_t> customVsSpv, customPsSpv;
        M2_CHECK(ReadBytes(customOut / "custom_entries.vs.spv", customVsSpv));
        M2_CHECK(ReadBytes(customOut / "custom_entries.ps.spv", customPsSpv));
        M2_CHECK(VerifySpirvStructural(customVsSpv.data(), customVsSpv.size()));
        M2_CHECK(VerifySpirvStructural(customPsSpv.data(), customPsSpv.size()));

        const fs::path bigCustomCb = workDir / "too_big_custom_cb.hlsl";
        {
            std::ofstream ofs(bigCustomCb, std::ios::binary);
            ofs << "cbuffer CustomCB : register(b1) {\n";
            for (int i = 0; i < 9; ++i) ofs << "    float4 c" << i << ";\n"; // 144B > 128B
            ofs << "};\n"
                   "float4 MyVS(float2 p : POSITION) : SV_Position { return float4(p, 0.0, 1.0); }\n"
                   "float4 CustomBrushMain(float4 p : SV_Position) : SV_Target { return c0; }\n";
        }
        M2_CHECK(RunCommand("\"" + baker.string() + "\" --in \"" + bigCustomCb.string() +
                            "\" --vs-entry MyVS --entry CustomBrushMain --out-ashader \"" + (workDir / "big_custom.ashader").string() + "\"") != 0);
    }

    fs::remove_all(workDir, ec);
    return true;
}

bool TestCustomShaderValidationAndLifecycle() {
    aero::SoftwareRenderDevice dev;

    // 1. Reject > 128B UserParams (144B)
    const std::uint8_t dummyCode[16]{1, 2, 3, 4};
    {
        aero::CustomShaderPackage pkg{};
        pkg.shaderKey = 1001u;
        pkg.pixelBytecode = dummyCode;
        pkg.pixelBytecodeSize = sizeof(dummyCode);
        pkg.userParamBytes = 144u;
        pkg.customTextureSlots = 1u;
        M2_CHECK(!aero::ValidateCustomShaderPackage(pkg));
        M2_CHECK(!dev.RegisterCustomShader(pkg).IsValid());
    }

    // 2. Reject > 2 custom textures (3)
    {
        aero::CustomShaderPackage pkg{};
        pkg.shaderKey = 1002u;
        pkg.pixelBytecode = dummyCode;
        pkg.pixelBytecodeSize = sizeof(dummyCode);
        pkg.userParamBytes = 64u;
        pkg.customTextureSlots = 3u;
        M2_CHECK(!aero::ValidateCustomShaderPackage(pkg));
        M2_CHECK(!dev.RegisterCustomShader(pkg).IsValid());
    }

    // 3. Reject corrupted .ashader magic / truncated payload
    {
        aero::CustomShaderPackage outPkg{};
        std::string err;
        std::uint8_t badMagic[64]{'B', 'A', 'D', '!'};
        M2_CHECK(!aero::ParseAshaderPackage(badMagic, sizeof(badMagic), aero::BackendKind::Software, outPkg, nullptr, &err));

        aero::AshaderFileHeader truncHdr{};
        truncHdr.shaderKey = 77u;
        truncHdr.userParamBytes = 64u;
        truncHdr.customTextureSlots = 1u;
        truncHdr.entryPointBytes = 4u;
        truncHdr.blobCount = 1u;
        std::vector<std::uint8_t> truncBuf(sizeof(truncHdr), 0u);
        std::memcpy(truncBuf.data(), &truncHdr, sizeof(truncHdr));
        M2_CHECK(!aero::ParseAshaderPackage(truncBuf.data(), truncBuf.size(), aero::BackendKind::Software, outPkg, nullptr, &err));

        // Passing corrupted ASHD container directly in pixelBytecode must also be rejected
        aero::CustomShaderPackage rawPkg{};
        rawPkg.shaderKey = 77u;
        rawPkg.pixelBytecode = truncBuf.data();
        rawPkg.pixelBytecodeSize = truncBuf.size();
        M2_CHECK(!dev.RegisterCustomShader(rawPkg).IsValid());
    }

    // 4. Native PSO/shader handle injection (nativePipelineOrShader != nullptr)
    {
        int fakeNativeObj = 42;
        aero::CustomShaderPackage nativePkg{};
        nativePkg.shaderKey = 2001u;
        nativePkg.backend = aero::BackendKind::CustomEngine;
        nativePkg.nativePipelineOrShader = &fakeNativeObj;
        nativePkg.userParamBytes = 64u;
        nativePkg.customTextureSlots = 2u;
        const aero::CustomShaderHandle h = dev.RegisterCustomShader(nativePkg);
        M2_CHECK(h.IsValid());
        dev.UnregisterCustomShader(h);
    }

    // 5. Unregistered / destroyed CustomShaderHandle DrawBatch is safely ignored
    aero::RenderTargetDesc rtDesc{};
    rtDesc.width = 64u;
    rtDesc.height = 64u;
    rtDesc.format = aero::TextureFormat::RGBA8_UNORM;
    const aero::RenderTargetHandle rt = dev.CreateRenderTarget(rtDesc);
    M2_CHECK(rt.IsValid());
    dev.SetDefaultRenderTarget(rt);

    aero::CustomShaderPackage plasmaPkg{};
    M2_CHECK(aero::BuildBuiltinCustomShaderPackage(aero::BuiltinShaderId::PlasmaBrush, aero::BackendKind::Software, plasmaPkg));
    const aero::CustomShaderHandle plasmaHandle = dev.RegisterCustomShader(plasmaPkg);
    M2_CHECK(plasmaHandle.IsValid());

    std::vector<aero::AeroVertex> quad;
    EmitTestQuad(quad, 0.0f, 0.0f, 64.0f, 64.0f, 0xFFFFFFFFu, aero::AeroPrimType::TexturedQuad);

    auto renderPlasmaAtTime = [&](float tSec, aero::CustomShaderHandle handle, std::vector<std::uint8_t>& outPixels) -> bool {
        dev.BeginFrame(1u, 0u);
        std::size_t off = 0u;
        void* mapped = dev.MapVertices(quad.size() * sizeof(aero::AeroVertex), off);
        M2_CHECK(mapped != nullptr);
        std::memcpy(mapped, quad.data(), quad.size() * sizeof(aero::AeroVertex));
        dev.UnmapVertices();

        aero::NativeCommandContext ctx{};
        ctx.backend = aero::BackendKind::Software;
        aero::ClearDesc clr{};
        clr.color = aero::Color{0.0f, 0.0f, 0.0f, 1.0f};
        dev.BeginOffscreenPass(ctx, rt, clr);

        aero::RenderBatchCommand cmd{};
        cmd.pipeline = aero::RenderPipelineKind::CustomBrush;
        cmd.vertexByteOffset = off;
        cmd.vertexCount = 4u;
        cmd.indexCount = 6u;
        cmd.customShader = handle;
        cmd.viewportWidth = 64.0f;
        cmd.viewportHeight = 64.0f;
        const float cb16[16] = {
            32.0f, 32.0f, tSec, 100.0f,
            0.05f, 0.74f, 1.0f, 1.0f,
            64.0f, 64.0f, 1.0f, 0.0f,
            0.0f, 0.0f, 1.0f, 1.0f};
        std::memcpy(cmd.customUserParams.data(), cb16, sizeof(cb16));
        cmd.customUserParamBytes = 64u;
        dev.DrawBatch(ctx, cmd);
        dev.EndOffscreenPass(ctx, rt);
        dev.EndFrame();

        std::uint32_t rw = 0u, rh = 0u;
        return dev.ReadbackRenderTargetRgba8(rt, outPixels, rw, rh) && rw == 64u && rh == 64u;
    };

    std::vector<std::uint8_t> frameA, frameB;
    M2_CHECK(renderPlasmaAtTime(0.0f, plasmaHandle, frameA));
    M2_CHECK(renderPlasmaAtTime(5.0f, plasmaHandle, frameB));
    M2_CHECK(frameA != frameB); // Live animation delta!

    // Unregister handle -> DrawBatch must no-op (keep clear color)
    dev.UnregisterCustomShader(plasmaHandle);
    std::vector<std::uint8_t> afterUnreg;
    M2_CHECK(renderPlasmaAtTime(1.0f, plasmaHandle, afterUnreg));
    bool allClearBlack = true;
    for (std::size_t i = 0u; i < afterUnreg.size(); i += 4u) {
        if (afterUnreg[i] != 0u || afterUnreg[i + 1u] != 0u || afterUnreg[i + 2u] != 0u) {
            allClearBlack = false;
            break;
        }
    }
    M2_CHECK(allClearBlack);
    dev.DestroyRenderTarget(rt);
    return true;
}

bool TestOutputColorEncodingPipeline() {
    aero::SoftwareRenderDevice dev;
    aero::NativeCommandContext ctx{};
    ctx.backend = aero::BackendKind::Software;

    // 1. GammaSRGB vs LinearSRGB 50% overlay blend + _SRGB texture view vs UNORM SDF parity
    aero::TextureDesc srgbTexDesc{};
    srgbTexDesc.width = 4u;
    srgbTexDesc.height = 4u;
    srgbTexDesc.format = aero::TextureFormat::RGBA8_UNORM;
    std::vector<std::uint8_t> srgbPx(4u * 4u * 4u, 0u);
    for (std::size_t i = 0u; i < srgbPx.size(); i += 4u) {
        srgbPx[i + 0u] = 128u; // sRGB 128 (~0.502) -> linear ~0.216
        srgbPx[i + 1u] = 128u;
        srgbPx[i + 2u] = 128u;
        srgbPx[i + 3u] = 255u;
    }
    const aero::TextureHandle imgTex = dev.CreateTexture(srgbTexDesc, srgbPx.data());
    M2_CHECK(imgTex.IsValid());

    aero::RenderTargetDesc rtUnormDesc{};
    rtUnormDesc.width = 16u;
    rtUnormDesc.height = 16u;
    rtUnormDesc.format = aero::TextureFormat::RGBA8_UNORM;
    const aero::RenderTargetHandle rtGamma = dev.CreateRenderTarget(rtUnormDesc);

    aero::RenderTargetDesc rtLinDesc = rtUnormDesc;
    rtLinDesc.format = aero::TextureFormat::RGBA8_UNORM;
    rtLinDesc.outputEncoding = aero::OutputColorEncoding::LinearSRGB;
    const aero::RenderTargetHandle rtLin = dev.CreateRenderTarget(rtLinDesc);

    std::vector<aero::AeroVertex> quad;
    EmitTestQuad(quad, 0.0f, 0.0f, 16.0f, 16.0f, 0x80808080u, aero::AeroPrimType::SolidQuad); // 50% gray @ 50% alpha

    auto drawSolid = [&](aero::RenderTargetHandle rt, aero::OutputColorEncoding enc, float whiteNits) {
        dev.BeginFrame(1u, 0u);
        std::size_t off = 0u;
        void* p = dev.MapVertices(quad.size() * sizeof(aero::AeroVertex), off);
        std::memcpy(p, quad.data(), quad.size() * sizeof(aero::AeroVertex));
        dev.UnmapVertices();
        aero::ClearDesc clr{};
        clr.color = aero::Color{0.0f, 0.0f, 0.0f, 1.0f};
        dev.BeginOffscreenPass(ctx, rt, clr);
        aero::RenderBatchCommand cmd{};
        cmd.pipeline = aero::RenderPipelineKind::UberUi;
        cmd.vertexByteOffset = off;
        cmd.vertexCount = 4u;
        cmd.indexCount = 6u;
        cmd.outputEncoding = enc;
        cmd.paperWhiteNits = whiteNits;
        cmd.viewportWidth = 16.0f;
        cmd.viewportHeight = 16.0f;
        dev.DrawBatch(ctx, cmd);
        dev.EndOffscreenPass(ctx, rt);
        dev.EndFrame();
    };

    drawSolid(rtGamma, aero::OutputColorEncoding::GammaSRGB, 80.0f);
    drawSolid(rtLin, aero::OutputColorEncoding::LinearSRGB, 80.0f);
    std::vector<std::uint8_t> gPx, lPx;
    std::uint32_t w = 0u, h = 0u;
    M2_CHECK(dev.ReadbackRenderTargetRgba8(rtGamma, gPx, w, h));
    M2_CHECK(dev.ReadbackRenderTargetRgba8(rtLin, lPx, w, h));
    // GammaSRGB blends ~0.5 * 0.5 = 0.25 (~64), LinearSRGB blends ~0.216 * 0.5 = 0.108 (~28)
    M2_CHECK(gPx[0] > lPx[0] + 20u);

    // 2. HdrScRgb (RGBA16F) paperWhiteNits scaling & boundary checks (0, -50, 10000, NaN)
    aero::RenderTargetDesc rtHdrDesc{};
    rtHdrDesc.width = 8u;
    rtHdrDesc.height = 8u;
    rtHdrDesc.format = aero::TextureFormat::RGBA16F;
    rtHdrDesc.outputEncoding = aero::OutputColorEncoding::HdrScRgb;
    const aero::RenderTargetHandle rtHdr = dev.CreateRenderTarget(rtHdrDesc);
    M2_CHECK(rtHdr.IsValid());

    std::vector<aero::AeroVertex> whiteQuad;
    EmitTestQuad(whiteQuad, 0.0f, 0.0f, 8.0f, 8.0f, 0xFFFFFFFFu, aero::AeroPrimType::SolidQuad);
    auto runHdrTest = [&](aero::RenderTargetHandle rt, aero::OutputColorEncoding enc, float nits) {
        dev.BeginFrame(2u, 0u);
        std::size_t off = 0u;
        void* p = dev.MapVertices(whiteQuad.size() * sizeof(aero::AeroVertex), off);
        std::memcpy(p, whiteQuad.data(), whiteQuad.size() * sizeof(aero::AeroVertex));
        dev.UnmapVertices();
        aero::ClearDesc clr{};
        clr.color = aero::Color{0.0f, 0.0f, 0.0f, 0.0f};
        dev.BeginOffscreenPass(ctx, rt, clr);
        aero::RenderBatchCommand cmd{};
        cmd.pipeline = aero::RenderPipelineKind::UberUi;
        cmd.vertexByteOffset = off;
        cmd.vertexCount = 4u;
        cmd.indexCount = 6u;
        cmd.outputEncoding = enc;
        cmd.paperWhiteNits = nits;
        cmd.viewportWidth = 8.0f;
        cmd.viewportHeight = 8.0f;
        dev.DrawBatch(ctx, cmd);
        dev.EndOffscreenPass(ctx, rt);
        dev.EndFrame();
    };

    runHdrTest(rtHdr, aero::OutputColorEncoding::HdrScRgb, 200.0f);
    // Read raw RGBA16F via ReadbackRenderTargetRgba8 -> check clamped 255 for 2.5f scRGB, plus raw half check via ColorEncoding
    const aero::Color sc = aero::LinearToHdrScRgb(aero::Color{1.0f, 1.0f, 1.0f, 1.0f}, 200.0f);
    M2_CHECK(std::fabs(sc.r - 2.5f) < 1e-4f);

    // Boundary values (0, -50, 10000, NaN, +Inf) must never crash or produce NaN/Inf
    for (float badNits : {0.0f, -50.0f, 10000.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        const aero::Color scBad = aero::LinearToHdrScRgb(aero::Color{1.0f, 0.5f, 0.25f, 1.0f}, badNits);
        M2_CHECK(std::isfinite(scBad.r) && std::isfinite(scBad.g) && std::isfinite(scBad.b) && std::isfinite(scBad.a));
        runHdrTest(rtHdr, aero::OutputColorEncoding::HdrScRgb, badNits);
        std::vector<std::uint8_t> out;
        M2_CHECK(dev.ReadbackRenderTargetRgba8(rtHdr, out, w, h));
        M2_CHECK(out[0] == 255u && out[3] == 255u);
    }

    // 3. HdrPq10 (RGB10A2_UNORM) ST.2084 PQ encoding
    aero::RenderTargetDesc rtPqDesc{};
    rtPqDesc.width = 8u;
    rtPqDesc.height = 8u;
    rtPqDesc.format = aero::TextureFormat::RGB10A2_UNORM;
    rtPqDesc.outputEncoding = aero::OutputColorEncoding::HdrPq10;
    const aero::RenderTargetHandle rtPq = dev.CreateRenderTarget(rtPqDesc);
    M2_CHECK(rtPq.IsValid());
    runHdrTest(rtPq, aero::OutputColorEncoding::HdrPq10, 200.0f);
    const aero::Color pqExpected = aero::LinearToHdrPq10(aero::Color{1.0f, 1.0f, 1.0f, 1.0f}, 200.0f);
    std::vector<std::uint8_t> pqOut;
    M2_CHECK(dev.ReadbackRenderTargetRgba8(rtPq, pqOut, w, h));
    const float pqActualR = static_cast<float>(pqOut[0]) / 255.0f;
    M2_CHECK(std::fabs(pqActualR - pqExpected.r) < 0.02f); // ~0.58 for 200 nits PQ!

    // 4. R8_UNORM SdfTextGlyph sampling reads .a (~134 alpha for texel 128, NOT 255)
    {
        aero::TextureDesc r8Desc{};
        r8Desc.width = 1u;
        r8Desc.height = 1u;
        r8Desc.format = aero::TextureFormat::R8_UNORM;
        const std::uint8_t r8Val = 128u;
        const aero::TextureHandle r8Tex = dev.CreateTexture(r8Desc, &r8Val);
        M2_CHECK(r8Tex.IsValid());

        aero::RenderTargetDesc r8RtDesc{};
        r8RtDesc.width = 4u;
        r8RtDesc.height = 4u;
        r8RtDesc.format = aero::TextureFormat::RGBA8_UNORM;
        r8RtDesc.outputEncoding = aero::OutputColorEncoding::LinearSRGB;
        const aero::RenderTargetHandle r8Rt = dev.CreateRenderTarget(r8RtDesc);
        M2_CHECK(r8Rt.IsValid());

        std::vector<aero::AeroVertex> sdfQuad;
        EmitTestQuad(sdfQuad, 0.0f, 0.0f, 4.0f, 4.0f, 0xFFFFFFFFu, aero::AeroPrimType::SdfTextGlyph);
        dev.BeginFrame(3u, 0u);
        std::size_t off = 0u;
        void* p = dev.MapVertices(sdfQuad.size() * sizeof(aero::AeroVertex), off);
        std::memcpy(p, sdfQuad.data(), sdfQuad.size() * sizeof(aero::AeroVertex));
        dev.UnmapVertices();

        aero::ClearDesc clr{};
        clr.color = aero::Color{0.0f, 0.0f, 0.0f, 0.0f};
        dev.BeginOffscreenPass(ctx, r8Rt, clr);
        aero::RenderBatchCommand cmd{};
        cmd.pipeline = aero::RenderPipelineKind::UberUi;
        cmd.vertexByteOffset = off;
        cmd.vertexCount = 4u;
        cmd.indexCount = 6u;
        cmd.uiAtlasTex = r8Tex;
        cmd.outputEncoding = aero::OutputColorEncoding::LinearSRGB;
        cmd.viewportWidth = 4.0f;
        cmd.viewportHeight = 4.0f;
        dev.DrawBatch(ctx, cmd);
        dev.EndOffscreenPass(ctx, r8Rt);
        dev.EndFrame();

        std::vector<std::uint8_t> r8Out;
        M2_CHECK(dev.ReadbackRenderTargetRgba8(r8Rt, r8Out, w, h));
        // 128/255 = 0.50196 -> smoothstep(0.45, 0.55, 0.50196) ~ 0.5294 -> ~135 alpha (NOT 255)
        M2_CHECK(r8Out[3] >= 120u && r8Out[3] <= 150u);

        dev.DestroyRenderTarget(r8Rt);
        dev.DestroyTexture(r8Tex);
    }

    dev.DestroyTexture(imgTex);
    dev.DestroyRenderTarget(rtGamma);
    dev.DestroyRenderTarget(rtLin);
    dev.DestroyRenderTarget(rtHdr);
    dev.DestroyRenderTarget(rtPq);
    return true;
}

bool TestVisualAdapterPlasmaCustomBrushEndToEnd() {
    auto store = std::make_shared<aero::UIResourceStore>();
    aero::VisualWorld world(nullptr, store.get());

    const aero::VisualNodeId root = world.CreateNode(aero::VisualKind::Box);
    world.SetRoot(root);
    world.SetSize(root, 300.0f, 120.0f);

    const aero::VisualNodeId pathNode = world.CreateNode(aero::VisualKind::Vector);
    world.AddChild(root, pathNode);
    world.SetSize(pathNode, 260.0f, 88.0f);
    world.SetVectorShape(
        pathNode,
        aero::VectorShapeKind::SvgPath,
        "M 0,0 L 260,0 L 240,88 L 0,88 Z",
        0u,
        -1,
        0u,
        -1,
        0.0f,
        aero::Stretch::None,
        0.0f,
        1.0f);
    world.SetImageViewport(pathNode, 0.0f, 0.0f, 300.0f, 90.0f, true, true);
    world.SetImageTileMode(pathNode, true);

    aero::VisualRenderAdapter adapter;
    auto makePacketAndRaster = [&](float timeSec, std::shared_ptr<const aero::RenderFramePacket>& outPacket, std::vector<std::uint8_t>& outRgba) -> bool {
        world.SetPlasmaImage(
            pathNode,
            64.0f,
            64.0f,
            timeSec,
            100.0f,
            0xFFFFBC01u,
            300.0f,
            90.0f,
            aero::Stretch::Uniform,
            aero::StretchDirection::Both,
            0xFFFFFFFFu);
        world.UpdateLayout(300.0f, 120.0f);

        aero::PagedRenderTree tree;
        tree.SetResourceStore(store.get());
        tree.SetUseGpuCustomShaders(true);
        M2_CHECK(adapter.BuildPagedRenderTree(world, nullptr, tree, store.get()) > 0u);

        bool foundCustomPage = false;
        for (const auto& pg : tree.Pages()) {
            if ((pg.header.flags & aero::CommandPageFlag_CustomShader) != 0u && pg.header.customBrushId > 0u) {
                foundCustomPage = true;
                const auto* cb = tree.GetCustomBrushState(pg.header.customBrushId);
                M2_CHECK(cb != nullptr);
                M2_CHECK(cb->shaderKey == aero::kBuiltinPlasmaShaderKey);
                M2_CHECK(cb->userParamBytes == 64u);
                M2_CHECK(cb->textureId0 > 0u);
            }
        }
        M2_CHECK(foundCustomPage);

        aero::RenderFramePacketBuildDesc bdesc{};
        bdesc.viewportWidth = 300u;
        bdesc.viewportHeight = 120u;
        outPacket = aero::RenderFramePacketBuilder::Build(tree, bdesc);
        M2_CHECK(outPacket != nullptr);

        bool foundCustomBatch = false;
        for (const auto& rec : outPacket->mainBatches) {
            if (rec.pipeline == aero::RenderPipelineKind::CustomBrush) {
                foundCustomBatch = true;
                M2_CHECK(rec.customShaderKey == aero::kBuiltinPlasmaShaderKey);
                M2_CHECK(rec.customUserParamBytes == 64u);
                M2_CHECK(rec.imageSlotId > 0u);
            }
        }
        M2_CHECK(foundCustomBatch);

        aero::SoftwareRasterizer::RasterizeTreeToRgba8(
            tree, 300u, 120u, outRgba, aero::Color{0.0f, 0.0f, 0.0f, 1.0f});
        return !outRgba.empty();
    };

    std::shared_ptr<const aero::RenderFramePacket> pkt0, pkt1;
    std::vector<std::uint8_t> rgba0, rgba1;
    M2_CHECK(makePacketAndRaster(0.0f, pkt0, rgba0));
    M2_CHECK(makePacketAndRaster(4.0f, pkt1, rgba1));
    M2_CHECK(rgba0 != rgba1);

    // Verify center pixels inside the plasma path are non-black
    int nonBlackCenter = 0;
    for (int y = 30; y < 80; ++y) {
        for (int x = 40; x < 200; ++x) {
            const std::size_t o = (static_cast<std::size_t>(y) * 300u + static_cast<std::size_t>(x)) * 4u;
            if (rgba0[o] >= 8u || rgba0[o + 1u] >= 8u || rgba0[o + 2u] >= 8u) {
                ++nonBlackCenter;
            }
        }
    }
    M2_CHECK(nonBlackCenter > 1000);
    return true;
}

} // namespace

int main() {
    struct Case { const char* name; bool (*fn)(); };
    const Case cases[] = {
        {"TestBuiltinBakedShadersContract", &TestBuiltinBakedShadersContract},
        {"TestShaderBakerCliAndNegativeCases", &TestShaderBakerCliAndNegativeCases},
        {"TestCustomShaderValidationAndLifecycle", &TestCustomShaderValidationAndLifecycle},
        {"TestOutputColorEncodingPipeline", &TestOutputColorEncodingPipeline},
        {"TestVisualAdapterPlasmaCustomBrushEndToEnd", &TestVisualAdapterPlasmaCustomBrushEndToEnd},
    };
    int passed = 0;
    for (const auto& c : cases) {
        if (!c.fn()) {
            std::cerr << "[FAIL] " << c.name << "\n";
            return 1;
        }
        std::cout << "[PASS] " << c.name << "\n";
        ++passed;
    }
    std::cout << "m2_shader_pipeline_tests: " << passed << "/" << (sizeof(cases) / sizeof(cases[0])) << " passed.\n";
    return 0;
}
