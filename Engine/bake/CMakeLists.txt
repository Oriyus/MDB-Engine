# The lightmap tracer (LightmapTracer.cpp): plain math the editor's bake runs millions of times, so always optimised,
# also in Debug (as vendor/meshopt). /RTC1 can't go with /O2: taken out of this folder's Debug flags. Desktop only
# (bakes don't run on the web); Renderer/LightmapBake.cpp uses it.
add_library(lmtrace STATIC LightmapTracer.cpp)
target_include_directories(lmtrace PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(lmtrace PUBLIC glm::glm)
target_compile_features(lmtrace PUBLIC cxx_std_20)
if(MSVC)
    string(REPLACE "/RTC1" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    string(REPLACE "/Od" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    target_compile_options(lmtrace PRIVATE $<$<CONFIG:Debug>:/O2>)
endif()
