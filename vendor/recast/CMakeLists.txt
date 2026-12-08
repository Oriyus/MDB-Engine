# Recast & Detour (fetched by the root CMakeLists.txt, zlib licence in its source folder): Recast builds navigation
# meshes from triangles, Detour stores and queries them. Used by Engine/src/Navigation/NavMesh.cpp.
# DT_POLYREF64: 64-bit polygon references (no limit from tile bits + polygon bits on large worlds); public, since every
# file that includes DetourNavMesh.h must agree. DT_VIRTUAL_QUERYFILTER: a query filter subclass prices each nav link.
# Always optimised: bakes run in the editor, which usually runs in Debug (as meshopt and bc7enc).
file(GLOB RECAST_SOURCES ${recastnavigation_SOURCE_DIR}/Recast/Source/*.cpp ${recastnavigation_SOURCE_DIR}/Detour/Source/*.cpp)
add_library(recast STATIC ${RECAST_SOURCES})
target_include_directories(recast PUBLIC ${recastnavigation_SOURCE_DIR}/Recast/Include ${recastnavigation_SOURCE_DIR}/Detour/Include)
target_compile_definitions(recast PUBLIC DT_POLYREF64=1 DT_VIRTUAL_QUERYFILTER=1)
if(MSVC)
    string(REPLACE "/RTC1" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    string(REPLACE "/Od" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    target_compile_options(recast PRIVATE $<$<CONFIG:Debug>:/O2> /W0)
endif()
