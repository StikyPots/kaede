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
