cmake_minimum_required(VERSION 3.20)

project(AeroGUI2 VERSION 3.0.0 LANGUAGES C CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

enable_testing()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT MSVC)
    set(CMAKE_C_STANDARD 99)
    set(CMAKE_C_STANDARD_REQUIRED ON)
endif()

if(EMSCRIPTEN)
    option(AERO_BUILD_COMPILER_TOOLS "Build host XAML+RealScript compiler & desktop compiler test suites" OFF)
else()
    option(AERO_BUILD_COMPILER_TOOLS "Build host XAML+RealScript compiler & desktop compiler test suites" ON)
endif()
option(AERO_BUILD_TESTS "Build AeroGUI conformance and slim-runtime test suites" ON)
option(AERO_BUILD_MOTION_EXTENSION "Build AeroGUI MotionView/MotionStage animation engine extension" ON)
option(AERO_BUILD_MEDIA_EXTENSION "Build AeroGUI Windows Media Foundation MediaElement extension (Win32 only)" ${WIN32})
option(AERO_ENABLE_STENCIL_JIT "Enable StencilJIT native codegen support in AeroGUI runtime" ON)
option(AERO_INSTALL_SDK "Generate installable AeroGUI2 SDK targets" ON)

if(NOT EMSCRIPTEN)
    find_package(Threads QUIET)
endif()

if(EMSCRIPTEN)
    get_filename_component(_aero_default_realscript_build_dir
        "${CMAKE_CURRENT_SOURCE_DIR}/../RealScript/build-wasm" ABSOLUTE)
else()
    get_filename_component(_aero_default_realscript_build_dir
        "${CMAKE_CURRENT_SOURCE_DIR}/../RealScript/build" ABSOLUTE)
endif()
set(REALSCRIPT_BUILD_DIR "${_aero_default_realscript_build_dir}"
    CACHE PATH "Path to a RealScript build tree or installed SDK prefix containing RealScriptConfig.cmake")

if(MSVC AND EXISTS "${REALSCRIPT_BUILD_DIR}/Release")
    if(NOT EXISTS "${REALSCRIPT_BUILD_DIR}/RelWithDebInfo" AND NOT DEFINED CMAKE_MAP_IMPORTED_CONFIG_RELWITHDEBINFO)
        set(CMAKE_MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release)
    endif()
    if(NOT EXISTS "${REALSCRIPT_BUILD_DIR}/MinSizeRel" AND NOT DEFINED CMAKE_MAP_IMPORTED_CONFIG_MINSIZEREL)
        set(CMAKE_MAP_IMPORTED_CONFIG_MINSIZEREL Release)
    endif()
endif()

if(NOT TARGET RealScript::SlimRuntime)
    set(_aero_find_rs_extra_args)
    if(EMSCRIPTEN)
        list(APPEND _aero_find_rs_extra_args NO_CMAKE_FIND_ROOT_PATH)
    endif()
    find_package(RealScript CONFIG REQUIRED
        HINTS
            "${REALSCRIPT_BUILD_DIR}"
            "${_aero_default_realscript_build_dir}"
            "C:/Projects/RealScript/build"
            "C:/Projects/RealScript/build/sdk"
            "${CMAKE_CURRENT_SOURCE_DIR}/../RealScript/build"
            "${CMAKE_CURRENT_SOURCE_DIR}/../RealScript/build/sdk"
        ${_aero_find_rs_extra_args}
    )
endif()

if(NOT TARGET RealScript::Frontend)
    set(AERO_BUILD_COMPILER_TOOLS OFF CACHE BOOL "Compiler tools require full RealScript frontend" FORCE)
endif()

get_filename_component(_aero_default_gamepack_build_dir
    "${CMAKE_CURRENT_SOURCE_DIR}/../Realscript-Gamepack/build" ABSOLUTE)
set(REALSCRIPT_GAMEPACK_BUILD_DIR "${_aero_default_gamepack_build_dir}"
    CACHE PATH "Path to a Realscript-Gamepack build tree containing RealScriptGamePackConfig.cmake")
if(NOT TARGET RealScript::GameRuntime AND NOT EMSCRIPTEN)
    find_package(RealScriptGamePack CONFIG QUIET
        HINTS
            "${REALSCRIPT_GAMEPACK_BUILD_DIR}"
            "${_aero_default_gamepack_build_dir}"
            "C:/Projects/Realscript-Gamepack/build"
            "${CMAKE_CURRENT_SOURCE_DIR}/../Realscript-Gamepack/build"
    )
endif()

function(aero_apply_no_rtti_options target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /utf-8 /GR-)
    else()
        target_compile_options(${target_name} PRIVATE -fno-rtti)
    endif()
endfunction()

function(aero_apply_default_rtti_options target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /utf-8)
    endif()
endfunction()

if(MSVC)
    add_link_options(/STACK:8388608)
endif()

# ============================================================================
# 1. Foundation (drawing + core + runtime + asset) [NO RTTI, SlimRuntime]
# ============================================================================
file(GLOB _aero_native_ffi_rs_sources CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/Aero.Native/*.rs"
)
set(_aero_native_ffi_hash_h "${CMAKE_CURRENT_BINARY_DIR}/generated/AeroNativeFfiHash.h")
add_custom_command(
    OUTPUT "${_aero_native_ffi_hash_h}"
    COMMAND "${CMAKE_COMMAND}"
        "-DINPUT_DIR=${CMAKE_CURRENT_SOURCE_DIR}/stdlib/Aero.Native"
        "-DOUTPUT_FILE=${_aero_native_ffi_hash_h}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenerateNativeFfiHash.cmake"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenerateNativeFfiHash.cmake"
        ${_aero_native_ffi_rs_sources}
    COMMENT "Generating deterministic Aero.Native FFI signature hash header"
    VERBATIM
)
add_custom_target(aero_native_ffi_hash DEPENDS "${_aero_native_ffi_hash_h}")

add_library(aerogui_foundation STATIC
    src/core/ArbcCodec.cpp
    src/core/ColorParser.cpp
    src/foundation/ColorEncoding.cpp
    src/foundation/DefaultProviders.cpp
    src/runtime/AeroExecutionDomains.cpp
    src/runtime/AeroObservableList.cpp
    src/runtime/AssemblyRuntimeRegistry.cpp
    src/runtime/ScriptBackendFacade.cpp
    src/asset/AeroPackageManifest.cpp
    src/asset/AeroResourcePack.cpp
    src/asset/AssetUriResolver.cpp
    src/asset/GradientBrush.cpp
    src/asset/MtsdfPathBaker.cpp
    src/visual/XamlBinaryStream.cpp
)
add_dependencies(aerogui_foundation aero_native_ffi_hash)
add_library(AeroGUI::Foundation ALIAS aerogui_foundation)
target_include_directories(aerogui_foundation
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/generated>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(aerogui_foundation
    PUBLIC
        RealScript::SlimRuntime
        $<$<BOOL:${Threads_FOUND}>:Threads::Threads>
)
target_compile_definitions(aerogui_foundation
    PUBLIC
        $<BUILD_INTERFACE:AERO_BUILD_PACKAGES_DIR="${CMAKE_CURRENT_BINARY_DIR}/packages">
        $<INSTALL_INTERFACE:AERO_BUILD_PACKAGES_DIR="$<INSTALL_PREFIX>/${CMAKE_INSTALL_DATADIR}/aerogui2/packages">
)
aero_apply_no_rtti_options(aerogui_foundation)

# ============================================================================
# 1b. Build-time Offline Shader Baker (NEVER linked into runtime libraries)
# ============================================================================
set(_aero_baked_shaders_inc "${CMAKE_CURRENT_SOURCE_DIR}/src/render/BakedShadersData.inc")
# A target-architecture shader baker cannot run on the build host. Cross
# builds consume the same checked-in shader data as the portable build.
if(NOT EMSCRIPTEN AND NOT CMAKE_CROSSCOMPILING)
    add_executable(aero-shader-baker
        tools/aero_shader_baker/main.cpp
    )
    target_compile_features(aero-shader-baker PRIVATE cxx_std_17)
    aero_apply_default_rtti_options(aero-shader-baker)

    set(_aero_shader_sources
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AeroCommon.hlsli"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AeroUber.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AeroEffect.hlsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/shaders/AeroPlasmaBrush.hlsl"
    )
    add_custom_command(
        OUTPUT "${_aero_baked_shaders_inc}"
        COMMAND $<TARGET_FILE:aero-shader-baker>
            --bake-builtins
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
            "${_aero_baked_shaders_inc}"
        DEPENDS
            aero-shader-baker
            ${_aero_shader_sources}
        COMMENT "Baking authoritative HLSL shaders via aero-shader-baker"
        VERBATIM
    )
    add_custom_target(aero_bake_shaders DEPENDS "${_aero_baked_shaders_inc}")
endif()

# ============================================================================
# 2. Render (atlases + PagedRenderTree + rasterizer + GPU) [NO RTTI]
# ============================================================================
add_library(aerogui_render STATIC
    src/render/UIResourceStore.cpp
    src/render/TrueTypeFontParser.cpp
    src/render/FontAtlas.cpp
    src/render/TextShapingBidi.cpp
    src/render/ImageDecoders.cpp
    src/render/ImageAtlas.cpp
    src/render/PagedRenderTree.cpp
    src/render/SoftwareRasterizer.cpp
    src/render/ZeroCopyGpuStream.cpp
    src/render/GpuBackend.cpp
    src/render/RenderDevice.cpp
    src/render/TextureProvider.cpp
    src/render/RenderFramePacket.cpp
    src/render/UploadRing.cpp
    src/render/SoftwareRenderDevice.cpp
    src/render/BakedShaders.cpp
)
if(TARGET aero_bake_shaders)
    add_dependencies(aerogui_render aero_bake_shaders)
endif()
add_library(AeroGUI::Render ALIAS aerogui_render)
target_link_libraries(aerogui_render
    PUBLIC
        aerogui_foundation
)
if(UNIX AND NOT EMSCRIPTEN AND CMAKE_DL_LIBS)
    target_link_libraries(aerogui_render PRIVATE ${CMAKE_DL_LIBS})
endif()
aero_apply_no_rtti_options(aerogui_render)

# ============================================================================
# 2b. RHI Backends (OpenGL 3.3 Core & WebGL2) [NO RTTI]
# ============================================================================
if(NOT EMSCRIPTEN)
    add_library(aerogui_rhi_gl STATIC
        src/render/rhi/GlRenderDevice.cpp
    )
    add_library(AeroGUI::RhiGL ALIAS aerogui_rhi_gl)
    target_link_libraries(aerogui_rhi_gl
        PUBLIC
            aerogui_render
    )
    aero_apply_no_rtti_options(aerogui_rhi_gl)
endif()

option(AERO_BUILD_PORTABLE_WEBGL2 "Build portable WebGl2RenderDevice for desktop C++17 tests" ON)
if(EMSCRIPTEN OR AERO_BUILD_PORTABLE_WEBGL2)
    add_library(aerogui_rhi_webgl2 STATIC
        src/render/rhi/WebGl2RenderDevice.cpp
    )
    add_library(AeroGUI::RhiWebGL2 ALIAS aerogui_rhi_webgl2)
    target_link_libraries(aerogui_rhi_webgl2
        PUBLIC
            aerogui_render
    )
    if(AERO_BUILD_PORTABLE_WEBGL2 AND NOT EMSCRIPTEN)
        target_compile_definitions(aerogui_rhi_webgl2 PUBLIC AERO_BUILD_PORTABLE_WEBGL2=1)
    endif()
    aero_apply_no_rtti_options(aerogui_rhi_webgl2)
endif()

if(WIN32)
    add_library(aerogui_rhi_d3d11 STATIC
        src/render/rhi/D3D11RenderDevice.cpp
    )
    add_library(AeroGUI::RhiD3D11 ALIAS aerogui_rhi_d3d11)
    target_link_libraries(aerogui_rhi_d3d11
        PUBLIC
            aerogui_render
    )
    aero_apply_no_rtti_options(aerogui_rhi_d3d11)

    add_library(aerogui_rhi_d3d12 STATIC
        src/render/rhi/D3D12RenderDevice.cpp
    )
    add_library(AeroGUI::RhiD3D12 ALIAS aerogui_rhi_d3d12)
    target_link_libraries(aerogui_rhi_d3d12
        PUBLIC
            aerogui_render
    )
    aero_apply_no_rtti_options(aerogui_rhi_d3d12)
endif()

# ============================================================================
# 2c. Phase 3 RHI Backends (Vulkan, Metal [APPLE], Portable WebGPU) [NO RTTI]
# ============================================================================
if(NOT EMSCRIPTEN)
    add_library(aerogui_rhi_vulkan STATIC
        src/render/rhi/VulkanRenderDevice.cpp
    )
    add_library(AeroGUI::RhiVulkan ALIAS aerogui_rhi_vulkan)
    target_link_libraries(aerogui_rhi_vulkan
        PUBLIC
            aerogui_render
    )
    if(UNIX AND NOT APPLE AND CMAKE_DL_LIBS)
        target_link_libraries(aerogui_rhi_vulkan PRIVATE ${CMAKE_DL_LIBS})
    endif()
    aero_apply_no_rtti_options(aerogui_rhi_vulkan)
endif()

if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 17)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
    set(CMAKE_OBJCXX_EXTENSIONS OFF)

    add_library(aerogui_rhi_metal STATIC
        src/render/rhi/MetalRenderDevice.mm
    )
    add_library(AeroGUI::RhiMetal ALIAS aerogui_rhi_metal)
    target_link_libraries(aerogui_rhi_metal
        PUBLIC
            aerogui_render
        PRIVATE
            "-framework Metal"
            "-framework QuartzCore"
            "-framework Foundation"
            "-framework Cocoa"
    )
    target_compile_options(aerogui_rhi_metal PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
        $<$<COMPILE_LANGUAGE:OBJCXX>:-fno-rtti -fobjc-arc>
    )
endif()

option(AERO_BUILD_PORTABLE_WEBGPU "Build portable WebGpuRenderDevice for desktop C++17 tests" ON)
option(AERO_ENABLE_EMSCRIPTEN_WEBGPU "Enable WebGPU RHI backend in Emscripten Wasm builds" OFF)
if((EMSCRIPTEN AND AERO_ENABLE_EMSCRIPTEN_WEBGPU) OR (NOT EMSCRIPTEN AND AERO_BUILD_PORTABLE_WEBGPU))
    add_library(aerogui_rhi_wgpu STATIC
        src/render/rhi/WebGpuRenderDevice.cpp
    )
    add_library(AeroGUI::RhiWebGPU ALIAS aerogui_rhi_wgpu)
    target_link_libraries(aerogui_rhi_wgpu
        PUBLIC
            aerogui_render
    )
    target_compile_definitions(aerogui_rhi_wgpu PUBLIC AERO_HAS_WEBGPU_RHI=1)
    if(UNIX AND NOT APPLE AND NOT EMSCRIPTEN AND CMAKE_DL_LIBS)
        target_link_libraries(aerogui_rhi_wgpu PRIVATE ${CMAKE_DL_LIBS})
    endif()
    if(AERO_BUILD_PORTABLE_WEBGPU AND NOT EMSCRIPTEN)
        target_compile_definitions(aerogui_rhi_wgpu PUBLIC AERO_BUILD_PORTABLE_WEBGPU=1)
    endif()
    aero_apply_no_rtti_options(aerogui_rhi_wgpu)
endif()

# ============================================================================
# 3. Visual Microkernel (VisualWorld + Drawing + Anim + Input + HostBindings + IView)
# ============================================================================
add_library(aerogui_visual STATIC
    src/visual/VisualTree.cpp
    src/visual/VisualLayoutSolver.cpp
    src/visual/SyntaxHighlighter.cpp
    src/visual/DrawingCommandBuffer.cpp
    src/visual/VisualAnimationEngine.cpp
    src/visual/VisualInputRouter.cpp
    src/visual/VisualRenderAdapter.cpp
    src/visual/NativeXmlDomBridge.cpp
    src/visual/VisualHostBindings.cpp
    src/visual/ViewRuntime.cpp
    src/bridge/UiDataBus.cpp
)
add_library(AeroGUI::Visual ALIAS aerogui_visual)
target_link_libraries(aerogui_visual
    PUBLIC
        aerogui_render
)
aero_apply_no_rtti_options(aerogui_visual)

if(AERO_BUILD_MOTION_EXTENSION)
    add_library(aerogui_motion STATIC
        src/asset/MotionBinaryDecoder.cpp
        src/compiler/MotionBinaryBuilder.cpp
        src/motion/MotionVectorHitTest.cpp
        src/motion/UnifiedMotionRuntime.cpp
        src/motion/MotionRenderEmitter.cpp
        src/motion/MotionVisualExtension.cpp
    )
    add_library(AeroGUI::Motion ALIAS aerogui_motion)
    target_link_libraries(aerogui_motion
        PUBLIC
            aerogui_visual
    )
    target_compile_definitions(aerogui_motion
        PUBLIC
            AERO_HAS_MOTION_EXTENSION=1
    )
    aero_apply_no_rtti_options(aerogui_motion)
endif()

if(WIN32 AND AERO_BUILD_MEDIA_EXTENSION)
    add_library(aerogui_media STATIC
        src/media/MediaFoundationDecoder.cpp
        src/media/MediaVisualExtension.cpp
    )
    add_library(AeroGUI::Media ALIAS aerogui_media)
    target_link_libraries(aerogui_media
        PUBLIC
            aerogui_visual
        PRIVATE
            mfplat
            mfreadwrite
            mfuuid
            d3d11
            dxgi
            ole32
            winmm
            shlwapi
    )
    target_compile_definitions(aerogui_media
        PUBLIC
            AERO_HAS_MEDIA_EXTENSION=1
    )
    aero_apply_no_rtti_options(aerogui_media)
endif()

# ============================================================================
# 3b. Pure C99 ABI Export (AeroGUI::C_API) [NO RTTI, NO HOST/RHI]
# ============================================================================
add_library(aerogui_c_api STATIC
    src/c_api/AeroCApi.cpp
)
add_library(AeroGUI::C_API ALIAS aerogui_c_api)
target_link_libraries(aerogui_c_api
    PUBLIC
        aerogui_visual
)
aero_apply_no_rtti_options(aerogui_c_api)

# ============================================================================
# 3c. Optional Realscript-Gamepack Bridge (AeroGUI::GamePackBridge) [NO RTTI]
# ============================================================================
if(TARGET RealScript::GameRuntime)
    add_library(aerogui_gamepack_bridge STATIC
        src/bridge/GamePackBridge.cpp
    )
    add_library(AeroGUI::GamePackBridge ALIAS aerogui_gamepack_bridge)
    target_link_libraries(aerogui_gamepack_bridge
        PUBLIC
            aerogui_visual
            RealScript::GameRuntime
    )
    aero_apply_no_rtti_options(aerogui_gamepack_bridge)
endif()

# ============================================================================
# 4. Platform Host (IDisplaySurface + IRenderContext + NativeWindowHost) [NO RTTI]
# ============================================================================
add_library(aerogui_host STATIC
    src/host/HostDrivers.cpp
    src/host/Win32AudioEngine.cpp
    src/host/DisplaySurfaceHeadless.cpp
    src/host/DisplaySurfaceWin32.cpp
    src/host/DisplaySurfacePosix.cpp
    src/host/DisplaySurfaceEmscripten.cpp
    src/host/RenderContext.cpp
    src/host/NativeWindowHost.cpp
)
add_library(AeroGUI::Host ALIAS aerogui_host)
target_link_libraries(aerogui_host
    PUBLIC
        aerogui_visual
)
if(TARGET aerogui_rhi_gl)
    target_link_libraries(aerogui_host PUBLIC aerogui_rhi_gl)
endif()
if(TARGET aerogui_rhi_webgl2)
    target_link_libraries(aerogui_host PUBLIC aerogui_rhi_webgl2)
endif()
if(TARGET aerogui_rhi_d3d11)
    target_link_libraries(aerogui_host PUBLIC aerogui_rhi_d3d11)
endif()
if(TARGET aerogui_rhi_d3d12)
    target_link_libraries(aerogui_host PUBLIC aerogui_rhi_d3d12)
endif()
if(TARGET aerogui_rhi_vulkan)
    target_link_libraries(aerogui_host PUBLIC aerogui_rhi_vulkan)
endif()
if(TARGET aerogui_rhi_metal)
    target_link_libraries(aerogui_host PUBLIC aerogui_rhi_metal)
endif()
if(TARGET aerogui_rhi_wgpu)
    target_link_libraries(aerogui_host PUBLIC aerogui_rhi_wgpu)
endif()
if(APPLE)
    target_sources(aerogui_host PRIVATE src/host/DisplaySurfaceCocoa.mm)
    target_link_libraries(aerogui_host PRIVATE "-framework Cocoa" "-framework QuartzCore" "-framework Metal")
    target_compile_options(aerogui_host PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fno-rtti -fobjc-arc>)
endif()
if(WIN32)
    target_link_libraries(aerogui_host PRIVATE user32 gdi32 winmm mfplat mfreadwrite mfuuid ole32)
endif()
aero_apply_no_rtti_options(aerogui_host)

# ============================================================================
# 5. Ahead-of-Time / XAML Compiler (ZERO GUI/render/host/Win32 deps)
# ============================================================================
if(AERO_BUILD_COMPILER_TOOLS AND TARGET RealScript::Frontend)
    add_library(aerogui_compiler STATIC
        src/compiler/StdlibModulePack.cpp
        src/compiler/StdlibDllLoader.cpp
        src/compiler/XmlPullLexer.cpp
        src/compiler/XamlDom.cpp
        src/compiler/XamlSchemaDef.cpp
        src/compiler/MarkupExtensionParser.cpp
        src/compiler/XamlResourcePruner.cpp
        src/compiler/XamlBrushAndStoryboardEmitter.cpp
        src/compiler/XamlToRsEmitter.cpp
        src/compiler/CSharpCompatLowerer.cpp
        src/compiler/MirReachabilityPruner.cpp
        src/compiler/AeroCompilerV3.cpp
    )
    add_library(AeroGUI::Compiler ALIAS aerogui_compiler)
    target_link_libraries(aerogui_compiler
        PUBLIC
            aerogui_foundation
            RealScript::Frontend
    )
    if(UNIX AND NOT EMSCRIPTEN AND CMAKE_DL_LIBS)
        target_link_libraries(aerogui_compiler PRIVATE ${CMAKE_DL_LIBS})
    endif()
    target_compile_definitions(aerogui_compiler
        PUBLIC
            $<BUILD_INTERFACE:AERO_STDLIB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/stdlib">
            $<INSTALL_INTERFACE:AERO_STDLIB_DIR="$<INSTALL_PREFIX>/${CMAKE_INSTALL_DATADIR}/aerogui2/stdlib">
    )
    aero_apply_default_rtti_options(aerogui_compiler)

    add_executable(aero-compiler
        tools/aero_compiler/main.cpp
    )
    target_link_libraries(aero-compiler PRIVATE aerogui_compiler)
    aero_apply_default_rtti_options(aero-compiler)

    if(NOT EMSCRIPTEN)
        file(GLOB_RECURSE _aero_stdlib_rs_sources CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/stdlib/*.rs"
        )
        set(_aero_stdlib_dll_cpp "${CMAKE_CURRENT_BINARY_DIR}/generated/aerogui_stdlib_data.cpp")
        add_custom_command(
            OUTPUT "${_aero_stdlib_dll_cpp}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
            COMMAND $<TARGET_FILE:aero-compiler>
                --emit-stdlib-dll-cpp "${_aero_stdlib_dll_cpp}"
                --stdlib "${CMAKE_CURRENT_SOURCE_DIR}/stdlib"
                --O2
            DEPENDS
                aero-compiler
                ${_aero_stdlib_rs_sources}
            COMMENT "Generating aerogui_stdlib precompiled frontend and lazy bytecode data unit"
            VERBATIM
        )
        add_library(aerogui_stdlib SHARED "${_aero_stdlib_dll_cpp}")
        add_library(AeroGUI::Stdlib ALIAS aerogui_stdlib)
        target_include_directories(aerogui_stdlib
            PUBLIC
                $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
                $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        )
        target_compile_features(aerogui_stdlib PUBLIC cxx_std_17)
        target_compile_definitions(aerogui_stdlib PRIVATE AERO_STDLIB_DLL_BUILD=1)
        if(MSVC)
            target_compile_options(aerogui_stdlib PRIVATE /utf-8 /GR- /Od /Ob0)
        else()
            target_compile_options(aerogui_stdlib PRIVATE -fno-rtti -O0)
        endif()
    endif()
endif()

# ============================================================================
# 6. App Runtime (Pure Slim /GR-, zero compiler) & Dev Host (+ Viewer Tool)
# ============================================================================
add_library(aerogui_app_runtime STATIC
    src/app/AppBootstrap.cpp
    src/app/AeroAppHost.cpp
)
add_library(AeroGUI::AppRuntime ALIAS aerogui_app_runtime)
target_link_libraries(aerogui_app_runtime
    PUBLIC
        aerogui_host
)
if(AERO_ENABLE_STENCIL_JIT AND TARGET RealScript::StencilJit AND NOT EMSCRIPTEN)
    target_link_libraries(aerogui_app_runtime PRIVATE RealScript::StencilJit)
    target_compile_definitions(aerogui_app_runtime PRIVATE AERO_HAS_STENCIL_JIT=1)
endif()
aero_apply_no_rtti_options(aerogui_app_runtime)

if(AERO_BUILD_COMPILER_TOOLS AND TARGET aerogui_compiler)
    add_library(aerogui_app_dev_host STATIC
        src/app/AeroAppDevHost.cpp
    )
    add_library(AeroGUI::AppDevHost ALIAS aerogui_app_dev_host)
    target_link_libraries(aerogui_app_dev_host
        PUBLIC
            aerogui_app_runtime
            aerogui_compiler
    )
    target_compile_definitions(aerogui_app_dev_host PUBLIC AERO_HAS_COMPILER_V3=1)
    aero_apply_default_rtti_options(aerogui_app_dev_host)
endif()

add_library(aerogui_app INTERFACE)
add_library(AeroGUI::App ALIAS aerogui_app)
if(TARGET aerogui_app_dev_host)
    target_link_libraries(aerogui_app INTERFACE aerogui_app_dev_host)
else()
    target_link_libraries(aerogui_app INTERFACE aerogui_app_runtime)
endif()

if(EMSCRIPTEN)
    add_executable(aero-wasm-runner
        tools/aero_wasm_runner/main.cpp
    )
    target_link_libraries(aero-wasm-runner PRIVATE AeroGUI::AppRuntime)
    if(TARGET aerogui_motion)
        target_link_libraries(aero-wasm-runner PRIVATE aerogui_motion)
    endif()
    aero_apply_no_rtti_options(aero-wasm-runner)
    set_target_properties(aero-wasm-runner PROPERTIES
        SUFFIX ".js"
    )
    target_link_options(aero-wasm-runner PRIVATE
        # LLVM LTO can introduce ldexpl after libc archive resolution.
        "-Wl,-u,scalbnl"
        "-sMODULARIZE=1"
        "-sEXPORT_NAME=createAeroWasmModule"
        "-sEXPORTED_RUNTIME_METHODS=cwrap,ccall,UTF8ToString,HEAPU8"
        "-sINITIAL_MEMORY=67108864"
        "-sTOTAL_STACK=2097152"
    )
    add_custom_command(TARGET aero-wasm-runner POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/aero_wasm_runner/index.html"
            "$<TARGET_FILE_DIR:aero-wasm-runner>/index.html"
        COMMENT "Staging WebGL2 sample runner index.html"
    )
endif()

if(NOT EMSCRIPTEN)
    add_executable(aero-viewer
        tools/aero_viewer/main.cpp
    )
    target_link_libraries(aero-viewer PRIVATE aerogui_app)
    if(TARGET aerogui_motion)
        target_link_libraries(aero-viewer PRIVATE aerogui_motion)
    endif()
    if(TARGET aerogui_media)
        target_link_libraries(aero-viewer PRIVATE aerogui_media)
    endif()
    if(WIN32)
        target_link_libraries(aero-viewer PRIVATE psapi)
    endif()
    if(TARGET aerogui_stdlib)
        add_dependencies(aero-viewer aerogui_stdlib)
    endif()
    if(AERO_BUILD_COMPILER_TOOLS AND TARGET aerogui_compiler)
        aero_apply_default_rtti_options(aero-viewer)
    else()
        aero_apply_no_rtti_options(aero-viewer)
    endif()

    if(AERO_BUILD_COMPILER_TOOLS AND TARGET aerogui_stdlib)
        include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/AeroAssembly.cmake")
        include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/AeroSampleApp.cmake")

        aero_add_package(
            aerogui_pkg_motion
            PACKAGE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/packages/Aero.UI.Motion"
            ASSEMBLY_NAME "Aero.UI.Motion"
            STDLIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/stdlib"
        )
        set(_aero_motion_pkg_target aerogui_pkg_motion)

        set(_aero_media_pkg_target)
        if(TARGET aerogui_media)
            aero_add_package(
                aerogui_pkg_media
                PACKAGE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/packages/Aero.UI.Media"
                ASSEMBLY_NAME "Aero.UI.Media"
                STDLIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/stdlib"
            )
            set(_aero_media_pkg_target aerogui_pkg_media)
        endif()

        aero_add_package(
            aerogui_pkg_toolkit
            PACKAGE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/packages/Aero.UI.Toolkit"
            ASSEMBLY_NAME "Aero.UI.Toolkit"
            STDLIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/stdlib"
        )
        aero_add_package(
            aerogui_pkg_sample_custom_controls
            PACKAGE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Samples/Packages/Aero.Samples.CustomControls"
            ASSEMBLY_NAME "Aero.Samples.CustomControls"
            STDLIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/stdlib"
        )

        aero_add_samples_assembly(
            aerogui_samples
            SAMPLES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Samples"
            ASSEMBLY_NAME "Aero.Samples"
            STDLIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/stdlib"
            PACKAGE_DIRS "${CMAKE_CURRENT_BINARY_DIR}/packages"
            PACKAGE_TARGETS ${_aero_motion_pkg_target} aerogui_pkg_toolkit aerogui_pkg_sample_custom_controls
        )
        add_library(AeroGUI::Samples ALIAS aerogui_samples)
        if(TARGET aero-viewer)
            add_dependencies(aero-viewer
                aerogui_samples
                ${_aero_motion_pkg_target}
                aerogui_pkg_toolkit
                aerogui_pkg_sample_custom_controls
            )
        endif()

        aero_add_sample_app(
            aero_sample_buttons
            SAMPLE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Samples/Buttons"
            TITLE "AeroGUI Buttons"
            WIDTH 1000
            HEIGHT 640
            PACKAGE_DIRS "${CMAKE_CURRENT_BINARY_DIR}/packages"
            PACKAGE_TARGETS aerogui_pkg_toolkit
        )
        aero_add_sample_app(
            aero_sample_gallery
            SAMPLE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Samples/Gallery"
            TITLE "AeroGUI Gallery"
            WIDTH 1280
            HEIGHT 760
            EXTRA_ASSET_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/Samples/Theme/Data/Theme:Data/Theme"
            PACKAGE_DIRS "${CMAKE_CURRENT_BINARY_DIR}/packages"
            PACKAGE_TARGETS aerogui_pkg_toolkit
        )
        aero_add_sample_app(
            aero_sample_inventory
            SAMPLE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Samples/Inventory"
            TITLE "AeroGUI Inventory"
            WIDTH 1280
            HEIGHT 720
            PACKAGE_DIRS "${CMAKE_CURRENT_BINARY_DIR}/packages"
            PACKAGE_TARGETS aerogui_pkg_toolkit
        )
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Samples/GameEngineIntegration/main.cpp")
        add_executable(GameEngineIntegration
            Samples/GameEngineIntegration/main.cpp
            Samples/GameEngineIntegration/Scene3DRenderer.cpp
        )
        target_include_directories(GameEngineIntegration PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}"
        )
        target_link_libraries(GameEngineIntegration PRIVATE aerogui_host)
        if(TARGET aerogui_gamepack_bridge)
            target_link_libraries(GameEngineIntegration PRIVATE aerogui_gamepack_bridge)
            target_compile_definitions(GameEngineIntegration PRIVATE AERO_HAS_GAMEPACK_BRIDGE=1)
        endif()
        aero_apply_no_rtti_options(GameEngineIntegration)
    endif()
endif()

# ============================================================================
# Pre-Registered Future v3 CTest Suites
# ============================================================================
if(AERO_BUILD_TESTS)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/microkernel_tests.cpp")
        add_executable(microkernel_tests tests/microkernel_tests.cpp)
        target_link_libraries(microkernel_tests PRIVATE aerogui_visual)
        aero_apply_no_rtti_options(microkernel_tests)
        add_test(NAME microkernel_tests COMMAND microkernel_tests)
    endif()

    if(TARGET aerogui_media AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/media_extension_tests.cpp")
        add_executable(media_extension_tests tests/media_extension_tests.cpp)
        target_link_libraries(media_extension_tests PRIVATE aerogui_media)
        aero_apply_default_rtti_options(media_extension_tests)
        add_test(NAME media_extension_tests COMMAND media_extension_tests)
    endif()

    if(TARGET aerogui_motion AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/motion_document_and_amob_tests.cpp")
        add_executable(motion_document_and_amob_tests tests/motion_document_and_amob_tests.cpp)
        target_link_libraries(motion_document_and_amob_tests PRIVATE aerogui_motion)
        aero_apply_default_rtti_options(motion_document_and_amob_tests)
        add_test(NAME motion_document_and_amob_tests COMMAND motion_document_and_amob_tests)
    endif()

    if(TARGET aerogui_motion AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unified_motion_runtime_tests.cpp")
        add_executable(unified_motion_runtime_tests tests/unified_motion_runtime_tests.cpp)
        target_link_libraries(unified_motion_runtime_tests PRIVATE aerogui_motion)
        target_compile_definitions(unified_motion_runtime_tests PRIVATE
            AERO_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Samples"
        )
        aero_apply_default_rtti_options(unified_motion_runtime_tests)
        add_test(NAME unified_motion_runtime_tests COMMAND unified_motion_runtime_tests)
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/m1_rhi_foundation_tests.cpp")
        add_executable(m1_rhi_foundation_tests tests/m1_rhi_foundation_tests.cpp)
        target_link_libraries(m1_rhi_foundation_tests PRIVATE aerogui_render)
        target_compile_definitions(m1_rhi_foundation_tests PRIVATE
            AERO_TEST_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/test_out"
        )
        aero_apply_no_rtti_options(m1_rhi_foundation_tests)
        add_test(NAME m1_rhi_foundation_tests COMMAND m1_rhi_foundation_tests)
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/m2_shader_pipeline_tests.cpp")
        add_executable(m2_shader_pipeline_tests tests/m2_shader_pipeline_tests.cpp)
        target_link_libraries(m2_shader_pipeline_tests PRIVATE aerogui_visual)
        if(TARGET aero-shader-baker)
            add_dependencies(m2_shader_pipeline_tests aero-shader-baker)
            target_compile_definitions(m2_shader_pipeline_tests PRIVATE
                AERO_SHADER_BAKER_EXE="$<TARGET_FILE:aero-shader-baker>"
            )
        endif()
        target_compile_definitions(m2_shader_pipeline_tests PRIVATE
            AERO_SHADERS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
            AERO_TEST_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/test_out"
        )
        aero_apply_no_rtti_options(m2_shader_pipeline_tests)
        add_test(NAME m2_shader_pipeline_tests COMMAND m2_shader_pipeline_tests)
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/render_host_tests.cpp")
        add_executable(render_host_tests tests/render_host_tests.cpp)
        target_link_libraries(render_host_tests PRIVATE aerogui_host)
        target_compile_definitions(render_host_tests PRIVATE
            AERO_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Samples"
        )
        aero_apply_no_rtti_options(render_host_tests)
        add_test(NAME render_host_tests COMMAND render_host_tests)
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/m3_rhi_iview_host_tests.cpp")
        add_executable(m3_rhi_iview_host_tests tests/m3_rhi_iview_host_tests.cpp)
        target_link_libraries(m3_rhi_iview_host_tests PRIVATE aerogui_host aerogui_app_runtime)
        if(TARGET aerogui_rhi_webgl2)
            target_link_libraries(m3_rhi_iview_host_tests PRIVATE aerogui_rhi_webgl2)
        endif()
        target_compile_definitions(m3_rhi_iview_host_tests PRIVATE
            AERO_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Samples"
            AERO_TEST_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/test_out"
        )
        aero_apply_no_rtti_options(m3_rhi_iview_host_tests)
        add_test(NAME m3_rhi_iview_host_tests COMMAND m3_rhi_iview_host_tests)
    endif()

    if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/m4_d3d_rhi_tests.cpp")
        add_executable(m4_d3d_rhi_tests tests/m4_d3d_rhi_tests.cpp)
        target_link_libraries(m4_d3d_rhi_tests PRIVATE aerogui_host aerogui_app_runtime)
        if(TARGET aero-viewer)
            add_dependencies(m4_d3d_rhi_tests aero-viewer)
            target_compile_definitions(m4_d3d_rhi_tests PRIVATE
                AERO_VIEWER_EXE="$<TARGET_FILE:aero-viewer>"
            )
        endif()
        target_compile_definitions(m4_d3d_rhi_tests PRIVATE
            AERO_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Samples"
            AERO_TEST_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/test_out"
        )
        aero_apply_no_rtti_options(m4_d3d_rhi_tests)
        add_test(NAME m4_d3d_rhi_tests COMMAND m4_d3d_rhi_tests)
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/m5_cross_platform_rhi_tests.cpp")
        add_executable(m5_cross_platform_rhi_tests tests/m5_cross_platform_rhi_tests.cpp)
        target_link_libraries(m5_cross_platform_rhi_tests PRIVATE aerogui_host aerogui_app_runtime)
        if(TARGET aerogui_rhi_vulkan)
            target_link_libraries(m5_cross_platform_rhi_tests PRIVATE aerogui_rhi_vulkan)
        endif()
        if(TARGET aerogui_rhi_wgpu)
            target_link_libraries(m5_cross_platform_rhi_tests PRIVATE aerogui_rhi_wgpu)
        endif()
        if(TARGET aerogui_rhi_metal)
            target_link_libraries(m5_cross_platform_rhi_tests PRIVATE aerogui_rhi_metal)
        endif()
        if(TARGET aero-viewer)
            add_dependencies(m5_cross_platform_rhi_tests aero-viewer)
            target_compile_definitions(m5_cross_platform_rhi_tests PRIVATE
                AERO_VIEWER_EXE="$<TARGET_FILE:aero-viewer>"
            )
        endif()
        target_compile_definitions(m5_cross_platform_rhi_tests PRIVATE
            AERO_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Samples"
            AERO_TEST_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/test_out"
        )
        aero_apply_no_rtti_options(m5_cross_platform_rhi_tests)
        add_test(NAME m5_cross_platform_rhi_tests COMMAND m5_cross_platform_rhi_tests)
    endif()

    if(AERO_BUILD_COMPILER_TOOLS AND TARGET aerogui_compiler AND
       EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/compiler_v3_tests.cpp")
        add_executable(compiler_v3_tests tests/compiler_v3_tests.cpp)
        target_link_libraries(compiler_v3_tests PRIVATE aerogui_compiler)
        if(TARGET aerogui_pkg_toolkit)
            add_dependencies(compiler_v3_tests
                ${_aero_motion_pkg_target}
                aerogui_pkg_toolkit
                aerogui_pkg_sample_custom_controls
            )
        endif()
        target_compile_definitions(compiler_v3_tests PRIVATE
            AERO_STDLIB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/stdlib"
            AERO_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Samples"
            AERO_TEST_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/test_out"
        )
        aero_apply_default_rtti_options(compiler_v3_tests)
        add_test(NAME compiler_v3_tests COMMAND compiler_v3_tests)
    endif()

    if(AERO_BUILD_COMPILER_TOOLS AND TARGET aerogui_app AND
       EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/v3_controls_and_samples_tests.cpp")
        add_executable(v3_controls_and_samples_tests tests/v3_controls_and_samples_tests.cpp)
        target_link_libraries(v3_controls_and_samples_tests PRIVATE aerogui_app)
        if(TARGET aerogui_motion)
            target_link_libraries(v3_controls_and_samples_tests PRIVATE aerogui_motion)
        endif()
        if(TARGET aerogui_pkg_toolkit)
            add_dependencies(v3_controls_and_samples_tests
                ${_aero_motion_pkg_target}
                aerogui_pkg_toolkit
                aerogui_pkg_sample_custom_controls
            )
        endif()
        target_compile_definitions(v3_controls_and_samples_tests PRIVATE
            AERO_STDLIB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/stdlib"
            AERO_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Samples"
            AERO_TEST_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/test_out"
        )
        aero_apply_default_rtti_options(v3_controls_and_samples_tests)
        add_test(NAME v3_controls_and_samples_tests COMMAND v3_controls_and_samples_tests)
    endif()

    if(AERO_BUILD_COMPILER_TOOLS AND TARGET aerogui_app AND
       EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/v3_baml_stream_tests.cpp")
        add_executable(v3_baml_stream_tests tests/v3_baml_stream_tests.cpp)
        target_link_libraries(v3_baml_stream_tests PRIVATE aerogui_app)
        target_compile_definitions(v3_baml_stream_tests PRIVATE
            AERO_STDLIB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/stdlib"
            AERO_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Samples"
            AERO_TEST_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/test_out"
        )
        aero_apply_default_rtti_options(v3_baml_stream_tests)
        add_test(NAME v3_baml_stream_tests COMMAND v3_baml_stream_tests)
    endif()

    if(AERO_BUILD_COMPILER_TOOLS AND TARGET aero-compiler AND
       EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/v3_slim_no_rtti_and_aot_tests.cpp")
        add_executable(v3_slim_no_rtti_and_aot_tests tests/v3_slim_no_rtti_and_aot_tests.cpp)
        target_link_libraries(v3_slim_no_rtti_and_aot_tests PRIVATE aerogui_app_runtime)
        add_dependencies(v3_slim_no_rtti_and_aot_tests aero-compiler)
        get_filename_component(_aero_rs_include_dir "${REALSCRIPT_BUILD_DIR}/../include" ABSOLUTE)
        target_compile_definitions(v3_slim_no_rtti_and_aot_tests PRIVATE
            AERO_COMPILER_EXE="$<TARGET_FILE:aero-compiler>"
            AERO_STDLIB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/stdlib"
            AERO_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Samples"
            AERO_TEST_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/test_out"
            AERO_REALSCRIPT_INCLUDE_DIR="${_aero_rs_include_dir}"
        )
        aero_apply_no_rtti_options(v3_slim_no_rtti_and_aot_tests)
        add_test(NAME v3_slim_no_rtti_and_aot_tests COMMAND v3_slim_no_rtti_and_aot_tests)
    endif()

    if(AERO_BUILD_COMPILER_TOOLS AND TARGET aerogui_app AND
       EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/v3_legacy_samples_tests.cpp")
        add_executable(v3_legacy_samples_tests tests/v3_legacy_samples_tests.cpp)
        target_link_libraries(v3_legacy_samples_tests PRIVATE aerogui_app)
        if(TARGET aerogui_motion)
            target_link_libraries(v3_legacy_samples_tests PRIVATE aerogui_motion)
        endif()
        if(TARGET aerogui_pkg_toolkit)
            add_dependencies(v3_legacy_samples_tests
                ${_aero_motion_pkg_target}
                aerogui_pkg_toolkit
                aerogui_pkg_sample_custom_controls
            )
        endif()
        target_compile_definitions(v3_legacy_samples_tests PRIVATE
            AERO_STDLIB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/stdlib"
            AERO_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Samples"
            AERO_TEST_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/test_out"
        )
        aero_apply_default_rtti_options(v3_legacy_samples_tests)
        add_test(NAME v3_legacy_samples_tests COMMAND v3_legacy_samples_tests)
        if(TARGET aerogui_stdlib)
            add_dependencies(v3_legacy_samples_tests aerogui_stdlib)
            add_test(
                NAME v3_legacy_samples_tests_stdlib_dll
                COMMAND v3_legacy_samples_tests --stdlib-dll $<TARGET_FILE:aerogui_stdlib>
            )
        endif()
    endif()

    if(AERO_BUILD_COMPILER_TOOLS AND TARGET aerogui_app AND TARGET aerogui_stdlib AND
       NOT EMSCRIPTEN AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/v3_stdlib_dll_tests.cpp")
        add_executable(v3_stdlib_dll_tests tests/v3_stdlib_dll_tests.cpp)
        target_link_libraries(v3_stdlib_dll_tests PRIVATE aerogui_app)
        if(TARGET aerogui_motion)
            target_link_libraries(v3_stdlib_dll_tests PRIVATE aerogui_motion)
        endif()
        if(WIN32)
            target_link_libraries(v3_stdlib_dll_tests PRIVATE psapi)
        endif()
        add_dependencies(v3_stdlib_dll_tests
            aerogui_stdlib
            ${_aero_motion_pkg_target}
            aerogui_pkg_toolkit
            aerogui_pkg_sample_custom_controls
            aero-viewer
            aero_sample_buttons
            aero_sample_gallery
            aero_sample_inventory
        )
        target_compile_definitions(v3_stdlib_dll_tests PRIVATE
            AERO_STDLIB_DLL_PATH="$<TARGET_FILE:aerogui_stdlib>"
            AERO_VIEWER_EXE="$<TARGET_FILE:aero-viewer>"
            AERO_SAMPLE_BUTTONS_EXE="$<TARGET_FILE:aero_sample_buttons>"
            AERO_SAMPLE_GALLERY_EXE="$<TARGET_FILE:aero_sample_gallery>"
            AERO_SAMPLE_INVENTORY_EXE="$<TARGET_FILE:aero_sample_inventory>"
            AERO_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Samples"
            AERO_TEST_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/test_out"
        )
        aero_apply_default_rtti_options(v3_stdlib_dll_tests)
        add_test(NAME v3_stdlib_dll_tests COMMAND v3_stdlib_dll_tests)
    endif()

    if(AERO_BUILD_COMPILER_TOOLS AND TARGET aerogui_app AND TARGET aerogui_stdlib AND
       NOT EMSCRIPTEN)
        aero_add_assembly(aero_test_theme_satellite
            PURE_SATELLITE
            ASSEMBLY_NAME "Aero.Themes.Satellite"
            RESOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ext_assembly/SatelliteResources"
        )
        aero_add_assembly(aero_test_ext_controls
            ASSEMBLY_NAME "SampleBadgeControls"
            STDLIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/stdlib"
            SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ext_assembly/BadgeControl.rs"
            RESOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/ext_assembly/Resources"
        )
        add_executable(v3_arpk_and_assembly_dll_tests tests/v3_arpk_and_assembly_dll_tests.cpp)
        target_link_libraries(v3_arpk_and_assembly_dll_tests PRIVATE aerogui_app aerogui_c_api)
        if(TARGET aerogui_motion)
            target_link_libraries(v3_arpk_and_assembly_dll_tests PRIVATE aerogui_motion)
        endif()
        add_dependencies(v3_arpk_and_assembly_dll_tests
            aero-compiler
            aerogui_stdlib
            ${_aero_motion_pkg_target}
            aerogui_pkg_toolkit
            aerogui_pkg_sample_custom_controls
            aerogui_samples
            aero-viewer
            aero_test_theme_satellite
            aero_test_ext_controls
        )
        target_compile_definitions(v3_arpk_and_assembly_dll_tests PRIVATE
            AERO_COMPILER_EXE="$<TARGET_FILE:aero-compiler>"
            AERO_VIEWER_EXE="$<TARGET_FILE:aero-viewer>"
            AERO_STDLIB_DLL_PATH="$<TARGET_FILE:aerogui_stdlib>"
            AERO_SAMPLES_DLL_PATH="$<TARGET_FILE:aerogui_samples>"
            AERO_PACKAGES_BIN_DIR="${CMAKE_CURRENT_BINARY_DIR}/packages"
            AERO_STDLIB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/stdlib"
            AERO_SAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Samples"
            AERO_TEST_SATELLITE_DLL="$<TARGET_FILE:aero_test_theme_satellite>"
            AERO_TEST_EXT_CONTROLS_DLL="$<TARGET_FILE:aero_test_ext_controls>"
            AERO_TEST_TEMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/test_out_arpk"
        )
        aero_apply_default_rtti_options(v3_arpk_and_assembly_dll_tests)
        add_test(NAME v3_arpk_and_assembly_dll_tests COMMAND v3_arpk_and_assembly_dll_tests)
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/m6_c_api_c99_test.c")
        add_executable(m6_c_api_c99_test tests/m6_c_api_c99_test.c)
        target_link_libraries(m6_c_api_c99_test PRIVATE aerogui_c_api)
        if(MSVC)
            target_compile_options(m6_c_api_c99_test PRIVATE /TC /std:c11 /W4 /WX /utf-8)
        else()
            set_target_properties(m6_c_api_c99_test PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
        endif()
        add_test(NAME m6_c_api_c99_test COMMAND m6_c_api_c99_test)
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/m6_game_integration_tests.cpp")
        add_executable(m6_game_integration_tests tests/m6_game_integration_tests.cpp)
        target_link_libraries(m6_game_integration_tests PRIVATE aerogui_host aerogui_c_api)
        if(TARGET aerogui_gamepack_bridge)
            target_link_libraries(m6_game_integration_tests PRIVATE aerogui_gamepack_bridge)
            target_compile_definitions(m6_game_integration_tests PRIVATE AERO_HAS_GAMEPACK_BRIDGE=1)
        endif()
        if(TARGET RealScript::Extensibility)
            target_link_libraries(m6_game_integration_tests PRIVATE RealScript::Extensibility)
            target_compile_definitions(m6_game_integration_tests PRIVATE AERO_HAS_REALSCRIPT_MODHOST=1)
        endif()
        if(TARGET GameEngineIntegration)
            add_dependencies(m6_game_integration_tests GameEngineIntegration)
            target_compile_definitions(m6_game_integration_tests PRIVATE
                AERO_GAME_ENGINE_INTEGRATION_EXE="$<TARGET_FILE:GameEngineIntegration>"
            )
        endif()
        aero_apply_no_rtti_options(m6_game_integration_tests)
        add_test(NAME m6_game_integration_tests COMMAND m6_game_integration_tests)
    endif()
endif()

# ============================================================================
# Package Config / SDK Export
# ============================================================================
set(_aero_export_targets
    aerogui_foundation
    aerogui_render
    aerogui_visual
    aerogui_c_api
    aerogui_host
    aerogui_app_runtime
    aerogui_app
)
if(TARGET aerogui_motion)
    list(APPEND _aero_export_targets aerogui_motion)
endif()
if(TARGET aerogui_media)
    list(APPEND _aero_export_targets aerogui_media)
endif()
if(TARGET aerogui_gamepack_bridge)
    list(APPEND _aero_export_targets aerogui_gamepack_bridge)
    set(AERO_HAS_GAMEPACK_BRIDGE_CMAKE TRUE)
else()
    set(AERO_HAS_GAMEPACK_BRIDGE_CMAKE FALSE)
endif()
if(TARGET aerogui_rhi_gl)
    list(APPEND _aero_export_targets aerogui_rhi_gl)
endif()
if(TARGET aerogui_rhi_webgl2)
    list(APPEND _aero_export_targets aerogui_rhi_webgl2)
endif()
if(TARGET aerogui_rhi_d3d11)
    list(APPEND _aero_export_targets aerogui_rhi_d3d11)
endif()
if(TARGET aerogui_rhi_d3d12)
    list(APPEND _aero_export_targets aerogui_rhi_d3d12)
endif()
if(TARGET aerogui_rhi_vulkan)
    list(APPEND _aero_export_targets aerogui_rhi_vulkan)
endif()
if(TARGET aerogui_rhi_metal)
    list(APPEND _aero_export_targets aerogui_rhi_metal)
endif()
if(TARGET aerogui_rhi_wgpu)
    list(APPEND _aero_export_targets aerogui_rhi_wgpu)
endif()
if(TARGET aerogui_app_dev_host)
    list(APPEND _aero_export_targets aerogui_app_dev_host)
endif()
if(TARGET aerogui_compiler)
    list(APPEND _aero_export_targets aerogui_compiler aero-compiler)
    set(AERO_HAS_COMPILER_TOOLS_CMAKE TRUE)
else()
    set(AERO_HAS_COMPILER_TOOLS_CMAKE FALSE)
endif()
if(TARGET aerogui_stdlib)
    list(APPEND _aero_export_targets aerogui_stdlib)
endif()

file(TO_CMAKE_PATH "${RealScript_DIR}" REALSCRIPT_CONFIG_HINT_DIR)
export(
    TARGETS ${_aero_export_targets}
    NAMESPACE AeroGUI::
    FILE "${CMAKE_CURRENT_BINARY_DIR}/AeroGUI2Targets.cmake"
)
configure_package_config_file(
    cmake/AeroGUI2Config.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/AeroGUI2Config.cmake"
    INSTALL_DESTINATION .
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/AeroGUI2ConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMinorVersion
)

if(AERO_INSTALL_SDK)
    set(REALSCRIPT_CONFIG_HINT_DIR "")
    install(
        TARGETS ${_aero_export_targets}
        EXPORT AeroGUI2Targets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
    install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
    install(
        DIRECTORY stdlib/
        DESTINATION ${CMAKE_INSTALL_DATADIR}/aerogui2/stdlib
        FILES_MATCHING PATTERN "*.rs"
    )
    configure_package_config_file(
        cmake/AeroGUI2Config.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/InstallConfig/AeroGUI2Config.cmake"
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/AeroGUI2
    )
    install(
        EXPORT AeroGUI2Targets
        FILE AeroGUI2Targets.cmake
        NAMESPACE AeroGUI::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/AeroGUI2
    )
    install(
        FILES
            "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/InstallConfig/AeroGUI2Config.cmake"
            "${CMAKE_CURRENT_BINARY_DIR}/AeroGUI2ConfigVersion.cmake"
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/AeroAssembly.cmake"
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/AeroSampleApp.cmake"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/AeroGUI2
    )
    if(TARGET aerogui_pkg_toolkit)
        set(_aero_install_pkgs
            "${CMAKE_CURRENT_BINARY_DIR}/packages/Aero.UI.Toolkit.aeropkg"
        )
        if(TARGET aerogui_motion AND TARGET aerogui_pkg_motion)
            list(APPEND _aero_install_pkgs
                "${CMAKE_CURRENT_BINARY_DIR}/packages/Aero.UI.Motion.aeropkg"
            )
        endif()
        if(TARGET aerogui_media AND TARGET aerogui_pkg_media)
            list(APPEND _aero_install_pkgs
                "${CMAKE_CURRENT_BINARY_DIR}/packages/Aero.UI.Media.aeropkg"
            )
        endif()
        install(
            FILES ${_aero_install_pkgs}
            DESTINATION ${CMAKE_INSTALL_DATADIR}/aerogui2/packages
        )
    endif()
    install(
        FILES "${CMAKE_CURRENT_SOURCE_DIR}/tools/aero_sample_launcher/main.cpp"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/aerogui2
        RENAME aero_sample_launcher_main.cpp
    )
endif()
