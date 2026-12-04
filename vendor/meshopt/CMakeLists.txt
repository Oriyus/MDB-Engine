# meshoptimizer (fetched by the root CMakeLists.txt, MIT licence in its source folder): the library's sources compiled
# here as a static library. Used by Renderer/MeshSimplify.cpp (generated levels of detail).
# Always optimised: simplifying runs in the editor, which usually runs in Debug. /RTC1 can't go with /O2, so it is
# taken out of this folder's Debug flags (they only reach targets made here).
file(GLOB MESHOPT_SOURCES ${meshoptimizer_SOURCE_DIR}/src/*.cpp)
add_library(meshopt STATIC ${MESHOPT_SOURCES})
target_include_directories(meshopt PUBLIC ${meshoptimizer_SOURCE_DIR}/src)
if(MSVC)
    string(REPLACE "/RTC1" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    string(REPLACE "/Od" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    target_compile_options(meshopt PRIVATE $<$<CONFIG:Debug>:/O2>)
endif()
