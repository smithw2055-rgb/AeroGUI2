# Built-in CMake SDK helpers for building AeroGUI Extension Assemblies (.dll/.so/.dylib)
# and standalone / satellite ARPK v1 resource packs.

set(_AERO_ASSEMBLY_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}")

function(aero_add_assembly TARGET_NAME)
    set(options PURE_SATELLITE)
    set(oneValueArgs ASSEMBLY_NAME VERSION MANIFEST RESOURCE_DIR STDLIB_DIR OUTPUT_DIR)
    set(multiValueArgs SOURCES XAML_SOURCES REFERENCES PACKAGE_DIRS)
    cmake_parse_arguments(AERO_ASM "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

    if(NOT AERO_ASM_ASSEMBLY_NAME AND NOT AERO_ASM_MANIFEST)
        set(AERO_ASM_ASSEMBLY_NAME "${TARGET_NAME}")
    endif()

    set(_gen_cpp "${CMAKE_CURRENT_BINARY_DIR}/generated/${TARGET_NAME}_assembly_data.cpp")
    set(_cmd_args)
    if(AERO_ASM_PURE_SATELLITE)
        list(APPEND _cmd_args --emit-satellite-dll-cpp "${_gen_cpp}")
    else()
        list(APPEND _cmd_args --emit-assembly-dll-cpp "${_gen_cpp}" --O2)
    endif()
    if(AERO_ASM_ASSEMBLY_NAME)
        list(APPEND _cmd_args --assembly-name "${AERO_ASM_ASSEMBLY_NAME}")
    endif()
    if(AERO_ASM_VERSION)
        list(APPEND _cmd_args --version "${AERO_ASM_VERSION}")
    endif()

    set(_dep_files)
    if(AERO_ASM_MANIFEST)
        list(APPEND _cmd_args --manifest "${AERO_ASM_MANIFEST}")
        list(APPEND _dep_files "${AERO_ASM_MANIFEST}")
        get_filename_component(_manifest_dir "${AERO_ASM_MANIFEST}" DIRECTORY)
        file(GLOB_RECURSE _manifest_deps CONFIGURE_DEPENDS
            "${_manifest_dir}/*.rs"
            "${_manifest_dir}/*.cs"
            "${_manifest_dir}/*.xaml"
        )
        list(APPEND _dep_files ${_manifest_deps})
    endif()

    if(AERO_ASM_STDLIB_DIR)
        list(APPEND _cmd_args --stdlib "${AERO_ASM_STDLIB_DIR}")
    endif()
    foreach(_pdir IN LISTS AERO_ASM_PACKAGE_DIRS)
        list(APPEND _cmd_args --package-dir "${_pdir}")
    endforeach()

    foreach(_rs IN LISTS AERO_ASM_SOURCES)
        list(APPEND _cmd_args --rs "${_rs}")
        list(APPEND _dep_files "${_rs}")
    endforeach()
    foreach(_xm IN LISTS AERO_ASM_XAML_SOURCES)
        list(APPEND _cmd_args --xaml "${_xm}")
        list(APPEND _dep_files "${_xm}")
    endforeach()
    if(AERO_ASM_RESOURCE_DIR)
        list(APPEND _cmd_args --resources "${AERO_ASM_RESOURCE_DIR}")
        file(GLOB_RECURSE _res_files CONFIGURE_DEPENDS "${AERO_ASM_RESOURCE_DIR}/*")
        list(APPEND _dep_files ${_res_files})
    endif()

    set(_ref_targets)
    foreach(_ref IN LISTS AERO_ASM_REFERENCES)
        if(TARGET ${_ref})
            list(APPEND _cmd_args --ref-dll "$<TARGET_FILE:${_ref}>")
            list(APPEND _ref_targets ${_ref})
            list(APPEND _dep_files "$<TARGET_FILE:${_ref}>")
        else()
            list(APPEND _cmd_args --ref-dll "${_ref}")
            list(APPEND _dep_files "${_ref}")
        endif()
    endforeach()

    set(_aero_compiler_target aero-compiler)
    set(_aero_compiler_dep aero-compiler)
    if(NOT TARGET aero-compiler AND TARGET AeroGUI::aero-compiler)
        set(_aero_compiler_target AeroGUI::aero-compiler)
        set(_aero_compiler_dep "$<TARGET_FILE:AeroGUI::aero-compiler>")
    endif()
    set(_aero_stdlib_target "")
    set(_aero_stdlib_is_imported FALSE)
    if(TARGET aerogui_stdlib)
        set(_aero_stdlib_target aerogui_stdlib)
    elseif(TARGET AeroGUI::aerogui_stdlib)
        set(_aero_stdlib_target AeroGUI::aerogui_stdlib)
        get_target_property(_aero_stdlib_is_imported AeroGUI::aerogui_stdlib IMPORTED)
    endif()

    add_custom_command(
        OUTPUT "${_gen_cpp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
        COMMAND $<TARGET_FILE:${_aero_compiler_target}> ${_cmd_args}
        DEPENDS ${_aero_compiler_dep} ${_ref_targets} ${_dep_files}
        COMMENT "Generating AeroGUI Assembly DLL data unit (${AERO_ASM_ASSEMBLY_NAME})"
        VERBATIM
    )

    add_library(${TARGET_NAME} SHARED "${_gen_cpp}")
    target_include_directories(${TARGET_NAME}
        PUBLIC
            $<BUILD_INTERFACE:${_AERO_ASSEMBLY_CMAKE_DIR}/../include>
            $<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/generated>
    )
    target_compile_features(${TARGET_NAME} PUBLIC cxx_std_17)
    target_compile_definitions(${TARGET_NAME} PRIVATE AERO_ASSEMBLY_DLL_BUILD=1)
    if(_aero_stdlib_target AND NOT _aero_stdlib_is_imported AND NOT AERO_ASM_PURE_SATELLITE)
        add_dependencies(${TARGET_NAME} ${_aero_stdlib_target})
    endif()
    if(MSVC)
        target_compile_options(${TARGET_NAME} PRIVATE /utf-8 /GR- /Od /Ob0)
    else()
        target_compile_options(${TARGET_NAME} PRIVATE -fno-rtti -O0)
    endif()

    if(AERO_ASM_OUTPUT_DIR)
        set_target_properties(${TARGET_NAME} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${AERO_ASM_OUTPUT_DIR}"
            LIBRARY_OUTPUT_DIRECTORY "${AERO_ASM_OUTPUT_DIR}"
        )
    endif()
endfunction()

# Builds a platform-neutral 64B-aligned zero-copy .aeropkg control package directly via aero-compiler
# (zero C++ compilation required; driven by aero-package.json or explicit sources/resources).
function(aero_add_package TARGET_NAME)
    set(oneValueArgs PACKAGE_DIR MANIFEST ASSEMBLY_NAME VERSION RESOURCE_DIR STDLIB_DIR OUTPUT_FILE OUTPUT_DIR)
    set(multiValueArgs SOURCES XAML_SOURCES REFERENCES PACKAGE_DIRS)
    cmake_parse_arguments(AERO_PKG "" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

    if(AERO_PKG_PACKAGE_DIR AND NOT AERO_PKG_MANIFEST)
        if(EXISTS "${AERO_PKG_PACKAGE_DIR}/aero-package.json")
            set(AERO_PKG_MANIFEST "${AERO_PKG_PACKAGE_DIR}/aero-package.json")
        endif()
    endif()

    if(NOT AERO_PKG_ASSEMBLY_NAME)
        set(AERO_PKG_ASSEMBLY_NAME "${TARGET_NAME}")
    endif()

    if(NOT AERO_PKG_OUTPUT_DIR)
        set(AERO_PKG_OUTPUT_DIR "${CMAKE_BINARY_DIR}/packages")
    endif()
    if(NOT AERO_PKG_OUTPUT_FILE)
        set(AERO_PKG_OUTPUT_FILE "${AERO_PKG_OUTPUT_DIR}/${AERO_PKG_ASSEMBLY_NAME}.aeropkg")
    endif()

    set(_cmd_args --emit-package "${AERO_PKG_OUTPUT_FILE}" --O2)
    if(AERO_PKG_ASSEMBLY_NAME)
        list(APPEND _cmd_args --assembly-name "${AERO_PKG_ASSEMBLY_NAME}")
    endif()
    if(AERO_PKG_VERSION)
        list(APPEND _cmd_args --version "${AERO_PKG_VERSION}")
    endif()
    if(AERO_PKG_STDLIB_DIR)
        list(APPEND _cmd_args --stdlib "${AERO_PKG_STDLIB_DIR}")
    endif()

    set(_dep_files)
    if(AERO_PKG_MANIFEST)
        list(APPEND _cmd_args --manifest "${AERO_PKG_MANIFEST}")
        list(APPEND _dep_files "${AERO_PKG_MANIFEST}")
        get_filename_component(_pkg_root "${AERO_PKG_MANIFEST}" DIRECTORY)
        file(GLOB_RECURSE _pkg_inputs CONFIGURE_DEPENDS
            "${_pkg_root}/*.rs"
            "${_pkg_root}/*.cs"
            "${_pkg_root}/*.xaml"
            "${_pkg_root}/Resources/*"
        )
        list(APPEND _dep_files ${_pkg_inputs})
    endif()

    foreach(_pdir IN LISTS AERO_PKG_PACKAGE_DIRS)
        list(APPEND _cmd_args --package-dir "${_pdir}")
    endforeach()
    foreach(_rs IN LISTS AERO_PKG_SOURCES)
        list(APPEND _cmd_args --rs "${_rs}")
        list(APPEND _dep_files "${_rs}")
    endforeach()
    foreach(_xm IN LISTS AERO_PKG_XAML_SOURCES)
        list(APPEND _cmd_args --xaml "${_xm}")
        list(APPEND _dep_files "${_xm}")
    endforeach()
    if(AERO_PKG_RESOURCE_DIR)
        list(APPEND _cmd_args --resources "${AERO_PKG_RESOURCE_DIR}")
        file(GLOB_RECURSE _res_files CONFIGURE_DEPENDS "${AERO_PKG_RESOURCE_DIR}/*")
        list(APPEND _dep_files ${_res_files})
    endif()

    set(_ref_targets)
    foreach(_ref IN LISTS AERO_PKG_REFERENCES)
        if(TARGET ${_ref})
            get_target_property(_ref_pkg_file ${_ref} AERO_PACKAGE_FILE)
            if(_ref_pkg_file)
                list(APPEND _cmd_args --ref-dll "${_ref_pkg_file}")
                list(APPEND _dep_files "${_ref_pkg_file}")
            else()
                list(APPEND _cmd_args --ref-dll "$<TARGET_FILE:${_ref}>")
                list(APPEND _dep_files "$<TARGET_FILE:${_ref}>")
            endif()
            list(APPEND _ref_targets ${_ref})
        else()
            list(APPEND _cmd_args --ref-dll "${_ref}")
            list(APPEND _dep_files "${_ref}")
        endif()
    endforeach()

    set(_aero_compiler_target aero-compiler)
    set(_aero_compiler_dep aero-compiler)
    if(NOT TARGET aero-compiler AND TARGET AeroGUI::aero-compiler)
        set(_aero_compiler_target AeroGUI::aero-compiler)
        set(_aero_compiler_dep "$<TARGET_FILE:AeroGUI::aero-compiler>")
    endif()
    set(_aero_stdlib_target "")
    set(_aero_stdlib_is_imported FALSE)
    if(TARGET aerogui_stdlib)
        set(_aero_stdlib_target aerogui_stdlib)
    elseif(TARGET AeroGUI::aerogui_stdlib)
        set(_aero_stdlib_target AeroGUI::aerogui_stdlib)
        get_target_property(_aero_stdlib_is_imported AeroGUI::aerogui_stdlib IMPORTED)
    endif()

    if(_aero_stdlib_target)
        list(APPEND _cmd_args --stdlib-dll "$<TARGET_FILE:${_aero_stdlib_target}>")
        if(NOT _aero_stdlib_is_imported)
            list(APPEND _ref_targets ${_aero_stdlib_target})
        endif()
        list(APPEND _dep_files "$<TARGET_FILE:${_aero_stdlib_target}>")
    endif()

    get_filename_component(_out_pkg_dir "${AERO_PKG_OUTPUT_FILE}" DIRECTORY)
    add_custom_command(
        OUTPUT "${AERO_PKG_OUTPUT_FILE}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_out_pkg_dir}"
        COMMAND $<TARGET_FILE:${_aero_compiler_target}> ${_cmd_args}
        DEPENDS ${_aero_compiler_dep} ${_ref_targets} ${_dep_files}
        COMMENT "Building AeroGUI Control Package (${AERO_PKG_ASSEMBLY_NAME}.aeropkg)"
        VERBATIM
    )
    add_custom_target(${TARGET_NAME} ALL DEPENDS "${AERO_PKG_OUTPUT_FILE}")
    set_target_properties(${TARGET_NAME} PROPERTIES
        AERO_PACKAGE_FILE "${AERO_PKG_OUTPUT_FILE}"
        AERO_ASSEMBLY_NAME "${AERO_PKG_ASSEMBLY_NAME}"
    )
endfunction()

# Packages an entire Samples/ directory tree (all sample bytecode modules + zero-copy ABMLs +
# deduplicated static fonts/images/rive/audio) into a single unified Assembly DLL (.aerors).
function(aero_add_samples_assembly TARGET_NAME)
    set(oneValueArgs SAMPLES_DIR ASSEMBLY_NAME STDLIB_DIR OUTPUT_DIR)
    set(multiValueArgs PACKAGE_DIRS PACKAGE_TARGETS)
    cmake_parse_arguments(AERO_SAMP_ASM "" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

    if(NOT AERO_SAMP_ASM_SAMPLES_DIR)
        message(FATAL_ERROR "aero_add_samples_assembly(${TARGET_NAME}): SAMPLES_DIR is required")
    endif()
    if(NOT AERO_SAMP_ASM_ASSEMBLY_NAME)
        set(AERO_SAMP_ASM_ASSEMBLY_NAME "Aero.Samples")
    endif()

    file(GLOB_RECURSE _samples_dep_files CONFIGURE_DEPENDS
        "${AERO_SAMP_ASM_SAMPLES_DIR}/*.xaml"
        "${AERO_SAMP_ASM_SAMPLES_DIR}/*.axaml"
        "${AERO_SAMP_ASM_SAMPLES_DIR}/*.rs"
        "${AERO_SAMP_ASM_SAMPLES_DIR}/*.cs"
    )

    set(_gen_cpp "${CMAKE_CURRENT_BINARY_DIR}/generated/${TARGET_NAME}_samples_data.cpp")
    set(_cmd_args
        --emit-samples-dll-cpp "${_gen_cpp}"
        --samples-root "${AERO_SAMP_ASM_SAMPLES_DIR}"
        --assembly-name "${AERO_SAMP_ASM_ASSEMBLY_NAME}"
        --stdlib-dll "$<TARGET_FILE:aerogui_stdlib>"
        --O2
    )
    if(AERO_SAMP_ASM_STDLIB_DIR)
        list(APPEND _cmd_args --stdlib "${AERO_SAMP_ASM_STDLIB_DIR}")
    endif()
    foreach(_pdir IN LISTS AERO_SAMP_ASM_PACKAGE_DIRS)
        list(APPEND _cmd_args --package-dir "${_pdir}")
    endforeach()
    set(_pkg_deps)
    foreach(_ptgt IN LISTS AERO_SAMP_ASM_PACKAGE_TARGETS)
        list(APPEND _pkg_deps ${_ptgt})
        get_target_property(_ptgt_file ${_ptgt} AERO_PACKAGE_FILE)
        if(_ptgt_file)
            list(APPEND _samples_dep_files "${_ptgt_file}")
        endif()
    endforeach()

    if(WIN32)
        set(_gen_arpk_obj "${CMAKE_CURRENT_BINARY_DIR}/generated/${TARGET_NAME}_arpk.obj")
        list(APPEND _cmd_args --out-arpk-obj "${_gen_arpk_obj}")
        add_custom_command(
            OUTPUT "${_gen_cpp}" "${_gen_arpk_obj}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
            COMMAND $<TARGET_FILE:aero-compiler> ${_cmd_args}
            DEPENDS aero-compiler aerogui_stdlib "$<TARGET_FILE:aerogui_stdlib>" ${_pkg_deps} ${_samples_dep_files}
            COMMENT "Packing Samples/ into unified Assembly DLL (${AERO_SAMP_ASM_ASSEMBLY_NAME})"
            VERBATIM
        )
        set_source_files_properties("${_gen_arpk_obj}" PROPERTIES
            EXTERNAL_OBJECT TRUE
            GENERATED TRUE
        )
        add_library(${TARGET_NAME} SHARED "${_gen_cpp}" "${_gen_arpk_obj}")
    else()
        add_custom_command(
            OUTPUT "${_gen_cpp}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
            COMMAND $<TARGET_FILE:aero-compiler> ${_cmd_args}
            DEPENDS aero-compiler aerogui_stdlib "$<TARGET_FILE:aerogui_stdlib>" ${_pkg_deps} ${_samples_dep_files}
            COMMENT "Packing Samples/ into unified Assembly DLL (${AERO_SAMP_ASM_ASSEMBLY_NAME})"
            VERBATIM
        )
        add_library(${TARGET_NAME} SHARED "${_gen_cpp}")
    endif()

    target_include_directories(${TARGET_NAME}
        PUBLIC
            $<BUILD_INTERFACE:${_AERO_ASSEMBLY_CMAKE_DIR}/../include>
            $<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/generated>
    )
    target_compile_features(${TARGET_NAME} PUBLIC cxx_std_17)
    target_compile_definitions(${TARGET_NAME} PRIVATE AERO_ASSEMBLY_DLL_BUILD=1)
    add_dependencies(${TARGET_NAME} aerogui_stdlib)
    if(MSVC)
        target_compile_options(${TARGET_NAME} PRIVATE /utf-8 /GR- /Od /Ob0)
    else()
        target_compile_options(${TARGET_NAME} PRIVATE -fno-rtti -O0)
    endif()

    if(AERO_SAMP_ASM_OUTPUT_DIR)
        set_target_properties(${TARGET_NAME} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${AERO_SAMP_ASM_OUTPUT_DIR}"
            LIBRARY_OUTPUT_DIRECTORY "${AERO_SAMP_ASM_OUTPUT_DIR}"
        )
    endif()
endfunction()
