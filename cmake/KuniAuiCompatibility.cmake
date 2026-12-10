include_guard(GLOBAL)

function(kuni_apply_aui_compatibility target)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS 23)
        return()
    endif()
    if(NOT AUI_VERSION STREQUAL "v8.0.0-rc.33")
        message(FATAL_ERROR "Recheck the signal compatibility fix before changing the pinned AUI version")
    endif()

    get_target_property(_aui_includes aui::core INTERFACE_INCLUDE_DIRECTORIES)
    find_file(_aui_object_header AObject.h
        PATHS ${_aui_includes} PATH_SUFFIXES AUI/Common NO_DEFAULT_PATH NO_CACHE REQUIRED)
    file(READ "${_aui_object_header}" _original)
    string(SHA256 _header_sha "${_original}")
    if(NOT _header_sha STREQUAL "b18d2c12dc0553aa340d855c1c1a54230eecd65343dc6ecbfbee3eb8712a3fae")
        message(FATAL_ERROR "AUI rc.33 AObject.h differs from the reviewed header; recheck the compatibility fix")
    endif()

    # ASignal::invokeSignal is private and friends AObject. The namespace-level
    # ASignalInvokable concept has no such access. Evaluate the same constraint
    # inside AObject, where the access is valid; keep runtime dispatch unchanged.
    set(_old "    template <ASignalInvokable T>\n    void operator^(T&& t) noexcept {")
    set(_new "    template <typename T>\n        requires requires(T&& signal) { signal.invokeSignal(nullptr); }\n    void operator^(T&& t) noexcept {")
    string(REPLACE "${_old}" "${_new}" _patched "${_original}")
    if(_patched STREQUAL _original)
        message(FATAL_ERROR "AUI signal compatibility fix did not match the reviewed constraint")
    endif()

    # This header is relocated; resolve its one sibling include from the normal
    # AUI include root rather than the generated overlay directory.
    string(REPLACE "#include \"SharedPtr.h\"" "#include <AUI/Common/SharedPtr.h>" _patched "${_patched}")

    # ATimer's sibling AObject include bypasses an include-root overlay. Keep
    # this consumer in the overlay too, resolving both siblings canonically.
    find_file(_aui_timer_header ATimer.h
        PATHS ${_aui_includes} PATH_SUFFIXES AUI/Common NO_DEFAULT_PATH NO_CACHE REQUIRED)
    file(READ "${_aui_timer_header}" _timer_original)
    string(SHA256 _timer_sha "${_timer_original}")
    if(NOT _timer_sha STREQUAL "5b07654a73f5251a4e6cd9ff16b55a103d7778e123a7e9f0d9d1828d5b094d8e")
        message(FATAL_ERROR "AUI rc.33 ATimer.h differs from the reviewed header; recheck the compatibility fix")
    endif()
    string(REPLACE "#include \"AObject.h\"" "#include <AUI/Common/AObject.h>" _timer_patched "${_timer_original}")
    string(REPLACE "#include \"ASignal.h\"" "#include <AUI/Common/ASignal.h>" _timer_patched "${_timer_patched}")

    set(_overlay "${CMAKE_BINARY_DIR}/aui-rc33-compat/include")
    file(MAKE_DIRECTORY "${_overlay}/AUI/Common")
    file(CONFIGURE OUTPUT "${_overlay}/AUI/Common/AObject.h" CONTENT "${_patched}" @ONLY)
    file(CONFIGURE OUTPUT "${_overlay}/AUI/Common/ATimer.h" CONTENT "${_timer_patched}" @ONLY)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_aui_object_header}" "${_aui_timer_header}")
    target_include_directories(${target} BEFORE PRIVATE "${_overlay}")
    message(STATUS "${target}: AUI rc.33 signal access compatibility for Clang ${CMAKE_CXX_COMPILER_VERSION}")
endfunction()
