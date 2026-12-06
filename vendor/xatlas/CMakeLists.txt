# xatlas (fetched by the root CMakeLists.txt, MIT licence in its source folder): the one source file compiled here as a
# static library. Used by Renderer/Lightmap.cpp (lightmap UVs for baked lighting).
# Always optimised: unwrapping runs in the editor, which usually runs in Debug. /RTC1 can't go with /O2, so it is taken
# out of this folder's Debug flags. No threads of its own on the web (no pthreads there).
add_library(xatlas STATIC ${xatlas_SOURCE_DIR}/source/xatlas/xatlas.cpp)
target_include_directories(xatlas PUBLIC ${xatlas_SOURCE_DIR}/source/xatlas)
if(EMSCRIPTEN)
    target_compile_definitions(xatlas PRIVATE XA_MULTITHREADED=0)
endif()
if(MSVC)
    string(REPLACE "/RTC1" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    string(REPLACE "/Od" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    target_compile_options(xatlas PRIVATE $<$<CONFIG:Debug>:/O2>)
endif()
