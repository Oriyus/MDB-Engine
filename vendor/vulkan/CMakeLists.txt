# The Vulkan backend's helpers (fetched by the root CMakeLists.txt): volk (the loader: no link to vulkan-1.lib, Vulkan
# is looked up when the backend starts) and the Vulkan Memory Allocator's implementation, one static library.
# Only VK_NO_PROTOTYPES reaches the engine: the platform define (which makes vulkan.h include windows.h) stays here.
add_library(mdbvulkan STATIC ${volk_SOURCE_DIR}/volk.c vma.cpp)
target_include_directories(mdbvulkan PUBLIC ${vulkanheaders_SOURCE_DIR}/include ${volk_SOURCE_DIR} ${vma_SOURCE_DIR}/include)
target_compile_definitions(mdbvulkan PUBLIC VK_NO_PROTOTYPES)
if(WIN32)
    target_compile_definitions(mdbvulkan PRIVATE VK_USE_PLATFORM_WIN32_KHR NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
if(MSVC)   # optimised in Debug too (allocation bookkeeping runs often)
    string(REPLACE "/RTC1" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
    string(REPLACE "/RTC1" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
    target_compile_options(mdbvulkan PRIVATE $<$<CONFIG:Debug>:/O2> /w)
endif()
