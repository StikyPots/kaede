# MicroTeX (https://github.com/NanoMichael/MicroTeX), without its own drawing backends: Kaede draws, in
# src/core/gui/notes/Formula.cpp
pkg_check_modules(TinyXml2 REQUIRED IMPORTED_TARGET tinyxml2)

file(GLOB_RECURSE microtex_sources CONFIGURE_DEPENDS src/*.cpp)
add_library(microtex STATIC ${microtex_sources})
target_include_directories(microtex SYSTEM PUBLIC src)
target_link_libraries(microtex PRIVATE PkgConfig::TinyXml2)
target_compile_definitions(microtex PRIVATE NDEBUG)
# Not our code: its warnings are not for us to read
target_compile_options(microtex PRIVATE -w)
# Compiled in groups: most of the time goes into reading the same headers again. A file with macros of its own stays
# alone, and so do the kinds of font data: their macros would silently change the meaning of the next files.
set_target_properties(microtex PROPERTIES UNITY_BUILD ON UNITY_BUILD_MODE GROUP)
set(groups 0)
foreach (source ${microtex_sources})
    file(STRINGS ${source} macros REGEX "^ *# *define" LIMIT_COUNT 1)
    if (macros)
        continue()
    elseif (source MATCHES "/res/font/")
        set(kind font)
    elseif (source MATCHES "/res/sym/")
        set(kind symbols)
    elseif (source MATCHES "/res/")
        continue()
    else ()
        set(kind code)
    endif ()
    math(EXPR groups "${groups} + 1")
    math(EXPR part "${groups} / 12")
    set_source_files_properties(${source} PROPERTIES UNITY_GROUP ${kind}${part})
endforeach ()
