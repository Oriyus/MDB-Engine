cmake_minimum_required(VERSION 3.25)
project(MyEngine LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

include(FetchContent)

FetchContent_Declare(glfw  GIT_REPOSITORY https://github.com/glfw/glfw.git  GIT_TAG 3.4)
FetchContent_Declare(glm   GIT_REPOSITORY https://github.com/g-truc/glm.git  GIT_TAG 1.0.1)
FetchContent_Declare(spdlog GIT_REPOSITORY https://github.com/gabime/spdlog.git GIT_TAG v1.14.1)
FetchContent_Declare(entt  GIT_REPOSITORY https://github.com/skypjack/entt.git GIT_TAG v3.13.2)
FetchContent_Declare(imgui GIT_REPOSITORY https://github.com/ocornut/imgui.git GIT_TAG v1.91.0-docking)
FetchContent_Declare(assimp GIT_REPOSITORY https://github.com/assimp/assimp.git GIT_TAG v5.4.3)
FetchContent_Declare(json GIT_REPOSITORY https://github.com/nlohmann/json.git GIT_TAG v3.11.3)
FetchContent_Declare(lua  GIT_REPOSITORY https://github.com/lua/lua.git GIT_TAG v5.4.6)   # no CMake: built in Engine/CmakeLists.txt
FetchContent_Declare(sol2 GIT_REPOSITORY https://github.com/ThePhD/sol2.git GIT_TAG v3.3.0)
# miniaudio: only the header is used (implementation compiled in Engine/src/Audio/AudioEngine.cpp).
# SOURCE_SUBDIR points at a folder without a CMakeLists.txt, so its own CMake build is skipped.
FetchContent_Declare(miniaudio GIT_REPOSITORY https://github.com/mackron/miniaudio.git GIT_TAG 0.11.22
    SOURCE_SUBDIR header-only)
# meshoptimizer (Arseny Kapoulkine, MIT): mesh simplification for generated levels of detail. Its own CMake build is
# skipped (SOURCE_SUBDIR); vendor/meshopt compiles the sources, optimised even in Debug like bc7enc.
FetchContent_Declare(meshoptimizer GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git GIT_TAG v1.3
    SOURCE_SUBDIR no-cmake)

# xatlas (Jonathan Young, MIT): unwraps meshes into lightmap UVs (Renderer/LightmapBake.cpp). No release tags: a pinned
# commit. Its own build files are skipped; vendor/xatlas compiles the one source file, optimised even in Debug.
FetchContent_Declare(xatlas GIT_REPOSITORY https://github.com/jpcy/xatlas.git GIT_TAG f700c7790aaa030e794b52ba7791a05c085faf0c
    SOURCE_SUBDIR no-cmake)

# Recast & Detour (Mikko Mononen and contributors, zlib licence): the navigation mesh (Navigation/NavMesh.cpp). Its own
# build files are skipped; vendor/recast compiles Recast and Detour, optimised even in Debug (bakes run in the editor).
FetchContent_Declare(recastnavigation GIT_REPOSITORY https://github.com/recastnavigation/recastnavigation.git GIT_TAG v1.6.0
    SOURCE_SUBDIR no-cmake)

FetchContent_Declare(JoltPhysics
    GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
    GIT_TAG v5.2.0
    SOURCE_SUBDIR Build)          # Jolt's CMakeLists lives in Build/

# Jolt defaults to the *static* MSVC runtime, which would clash with the rest of the project
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
set(CPP_RTTI_ENABLED ON CACHE BOOL "" FORCE)
# Jolt without exceptions adds _HAS_EXCEPTIONS=0 as a PUBLIC definition, so every target linking it gets MSVC's
# fallback std::exception, which keeps only a pointer to its message: runtime_error(std::string) then points into
# a freed temporary (garbled Lua errors, json parse errors). Exceptions on keeps the real std::exception everywhere.
set(CPP_EXCEPTIONS_ENABLED ON CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)   # warnings-as-errors would break on a very new MSVC, like assimp did
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(PROFILER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(TARGET_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(TARGET_HELLO_WORLD OFF CACHE BOOL "" FORCE)
set(TARGET_PERFORMANCE_TEST OFF CACHE BOOL "" FORCE)
set(TARGET_SAMPLES OFF CACHE BOOL "" FORCE)
set(TARGET_VIEWER OFF CACHE BOOL "" FORCE)

set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)

if(EMSCRIPTEN)
    # The web build (WebGL2 in a browser): only the Game, see Game/web/README.md. Configure it in its own folder:
    #   emcmake cmake -S . -B build-web -G Ninja -DCMAKE_BUILD_TYPE=Release
    # GLFW is Emscripten's contrib.glfw3 port (gamepads, resizable canvas, full screen), and glad is the WebGL2
    # stand-in in Engine/web (the engine's desktop GL 4.5 calls, emulated: Engine/src/Renderer/WebGL.cpp).
    # Exceptions are WebAssembly's own (the engine, sol2 and nlohmann use them).
    add_compile_options(-fwasm-exceptions)
    add_link_options(-fwasm-exceptions)
    # spdlog's bundled fmt 10 checks format strings with consteval, which this clang rejects inside fmt itself:
    # formatting still works, only the compile-time check is off
    add_compile_definitions(FMT_CONSTEVAL=)
    set(ASSIMP_BUILD_ZLIB ON CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
    set(ASSIMP_NO_EXPORT ON CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(glm spdlog entt imgui assimp json JoltPhysics lua sol2 miniaudio meshoptimizer recastnavigation)
    # sol2 3.3.0: optional<T&>::emplace calls a member that doesn't exist; clang checks it although it is never
    # used (MSVC doesn't). Give it a body that compiles.
    set(_sol_optional ${sol2_SOURCE_DIR}/include/sol/optional_implementation.hpp)
    file(READ ${_sol_optional} _sol_text)
    string(REPLACE "\t\t\t*this = nullopt;\n\t\t\tthis->construct(std::forward<Args>(args)...);\n"
                   "\t\t\t*this = nullopt;\n\t\t\treturn this->value();   // MDB: patched for clang (never used)\n" _sol_patched "${_sol_text}")
    if(NOT _sol_patched STREQUAL _sol_text)
        file(WRITE ${_sol_optional} "${_sol_patched}")
    endif()

    add_library(glfw INTERFACE)
    target_compile_options(glfw INTERFACE --use-port=contrib.glfw3)
    target_link_options(glfw INTERFACE --use-port=contrib.glfw3)
    add_library(glad INTERFACE)
    target_include_directories(glad INTERFACE ${CMAKE_SOURCE_DIR}/Engine/web)

    add_subdirectory(vendor/meshopt)
    add_subdirectory(vendor/recast)
    add_subdirectory(vendor/bc7enc)   # linked by Engine; the web build never compresses (WebGL2 doesn't promise BC7)
    add_subdirectory(Engine)
    add_subdirectory(Game)
    return()
endif()


# Vulkan (roadmap Phase 3 item 2; desktop only): the backend in Engine/src/RHI/Vulkan. No Vulkan SDK needed: the
# headers, volk (loads vulkan-1.dll / libvulkan.so at run time, so the apps start without a Vulkan driver too), the
# Vulkan Memory Allocator (header only) and glslang (GLSL -> SPIR-V at run time: shaders are read from disk and F5
# reloads them) are fetched. Their own builds are skipped except glslang's; vendor/vulkan compiles volk + VMA.
FetchContent_Declare(vulkanheaders GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git GIT_TAG vulkan-sdk-1.4.304.0
    SOURCE_SUBDIR no-cmake)
FetchContent_Declare(volk GIT_REPOSITORY https://github.com/zeux/volk.git GIT_TAG vulkan-sdk-1.4.304.0
    SOURCE_SUBDIR no-cmake)
FetchContent_Declare(vma GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git GIT_TAG v3.2.1
    SOURCE_SUBDIR no-cmake)
FetchContent_Declare(glslang GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git GIT_TAG vulkan-sdk-1.4.304.0)
set(ENABLE_OPT OFF CACHE BOOL "" FORCE)                 # no SPIRV-Tools optimizer (the driver optimises)
set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(glfw glm spdlog entt imgui assimp json JoltPhysics lua sol2 miniaudio meshoptimizer xatlas recastnavigation vulkanheaders volk vma glslang)

add_subdirectory(vendor/glad)
add_subdirectory(vendor/meshopt)
add_subdirectory(vendor/xatlas)
add_subdirectory(vendor/recast)
add_subdirectory(vendor/bc7enc)
add_subdirectory(vendor/vulkan)
add_subdirectory(Engine)
add_subdirectory(Editor)
add_subdirectory(Game)

# A stand-in for steam_api64.dll (tests of Runtime/Online's Steam backend: MDB_STEAM_DLL=fake). Never shipped:
# it goes to bin/<config>/FakeSteam, where nothing but that test hook looks.
# (Linux: FakeSteam/libsteam_api.so, the name Runtime/Online loads there.)
if(NOT EMSCRIPTEN)
    add_library(fake_steam_api SHARED Tools/FakeSteam/fake_steam_api.cpp)
    if(WIN32)
        set_target_properties(fake_steam_api PROPERTIES OUTPUT_NAME steam_api64 DEBUG_POSTFIX ""
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin/$<CONFIG>/FakeSteam)
    else()
        set_target_properties(fake_steam_api PROPERTIES OUTPUT_NAME steam_api PREFIX "lib" DEBUG_POSTFIX ""
            LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin/FakeSteam)
    endif()
    add_dependencies(MDBEditor fake_steam_api)
    add_dependencies(Game fake_steam_api)

    # mdb_lobby: a dedicated lobby (matchmaking) server (Engine/src/Network/Lobby.h), a console program
    add_executable(mdb_lobby Tools/LobbyServer/main.cpp)
    target_link_libraries(mdb_lobby PRIVATE Engine)
endif()

# Linux / macOS crash reports name functions through backtrace_symbols, which only sees exported symbols (-rdynamic)
if(UNIX AND NOT EMSCRIPTEN)
    set_target_properties(MDBEditor Game PROPERTIES ENABLE_EXPORTS ON)
endif()

# Debug builds of the code that runs every frame inline what is declared inline (/Ob1 instead of /Ob0): glm,
# EnTT, the standard library, small accessors. Still unoptimised (/Od) and debuggable, but maths-heavy loops no
# longer pay a call for every vector operation. No ABI change (runtime and iterator checks stay). The later
# /Ob1 overrides the /Ob0 of the Debug flags (MSVC warning D9025). Libraries used only while loading (assimp,
# glfw, spdlog, Lua) keep their defaults.
if(MSVC)
    foreach(t Engine MDBEditor Game Jolt imgui)
        if(TARGET ${t})
            target_compile_options(${t} PRIVATE $<$<CONFIG:Debug>:/Ob1>)
        endif()
    endforeach()
endif()

# Release builds of the engine and both apps keep debug information in .pdb files beside them (the exe is the same
# size, still fully optimised: /OPT:REF /OPT:ICF undo what /DEBUG would turn off), so crash reports name functions
# and a minidump opens in Visual Studio at the crash (Core/CrashHandler). The PDBs are not shipped with a game.
if(MSVC)
    foreach(t Engine MDBEditor Game)
        if(TARGET ${t})
            target_compile_options(${t} PRIVATE $<$<CONFIG:Release>:/Zi /bigobj>)   # /bigobj: the editor's main.cpp passes the section limit with debug info
        endif()
    endforeach()
    foreach(t MDBEditor Game)
        if(TARGET ${t})
            target_link_options(${t} PRIVATE $<$<CONFIG:Release>:/DEBUG /OPT:REF /OPT:ICF>)
        endif()
    endforeach()
endif()

# Visual Studio: F5 runs the editor
set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT MDBEditor)
# The editor as a folder you can zip and give to someone who will not build it:
# build/dist/MDB Engine/ with MDBEditor.exe, Player/Game.exe (the prebuilt player File > Build Game copies),
# EngineAssets, the Examples project and the documentation. The editor finds them next to its exe
# (Projects::Packaged). Build it in Release:
#   cmake --build build --config Release --target package_editor
set(EDITOR_DIST_DIR "${CMAKE_BINARY_DIR}/dist/MDB Engine")
add_custom_target(package_editor
    COMMAND ${CMAKE_COMMAND} -E rm -rf ${EDITOR_DIST_DIR}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${EDITOR_DIST_DIR}/Player ${EDITOR_DIST_DIR}/Examples
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:MDBEditor> ${EDITOR_DIST_DIR}/
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:Game> ${EDITOR_DIST_DIR}/Player/
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/EngineAssets ${EDITOR_DIST_DIR}/EngineAssets
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/Examples/Assets ${EDITOR_DIST_DIR}/Examples/Assets
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/Examples/project.json ${EDITOR_DIST_DIR}/Examples/
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/Docs ${EDITOR_DIST_DIR}/Docs
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/Editor/package/README.txt ${EDITOR_DIST_DIR}/
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR}/build-web/bin -DLAUNCHER=${CMAKE_SOURCE_DIR}/Game/web
            -DDST=${EDITOR_DIST_DIR}/Player/Web -P ${CMAKE_SOURCE_DIR}/Tools/copy_web_player.cmake
    COMMAND ${CMAKE_COMMAND} -E echo "Editor packaged in ${EDITOR_DIST_DIR}"
    DEPENDS MDBEditor Game
    VERBATIM)
