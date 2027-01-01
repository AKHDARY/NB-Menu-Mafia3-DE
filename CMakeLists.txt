cmake_minimum_required(VERSION 3.18)
project(Mafia3CustomMenu LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(IMGUI_DIR "${CMAKE_SOURCE_DIR}/deps/imgui")
set(MINHOOK_DIR "${CMAKE_SOURCE_DIR}/deps/minhook")

set(IMGUI_SOURCES
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_win32.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_dx11.cpp"
)

set(MINHOOK_SOURCES
    "${MINHOOK_DIR}/src/buffer.c"
    "${MINHOOK_DIR}/src/hook.c"
    "${MINHOOK_DIR}/src/trampoline.c"
    "${MINHOOK_DIR}/src/hde/hde64.c"
)

add_library(version SHARED
    src/main.cpp
    src/version.def
    ${IMGUI_SOURCES}
    ${MINHOOK_SOURCES}
)

set_target_properties(version PROPERTIES
    PREFIX ""
    OUTPUT_NAME "version"
)

target_include_directories(version PRIVATE
    "${IMGUI_DIR}"
    "${IMGUI_DIR}/backends"
    "${MINHOOK_DIR}/include"
)

target_compile_definitions(version PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)

target_link_libraries(version PRIVATE
    d3d11
    dxgi
    d3dcompiler
    dwmapi
    user32
    gdi32
    kernel32
)

if(MINGW)
    target_link_options(version PRIVATE
        -static
        -static-libgcc
        -static-libstdc++
    )
endif()
