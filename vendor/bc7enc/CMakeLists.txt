# bc7enc (Richard Geldreich, Jr.; MIT or public domain, see LICENSE): a BC7 block encoder, vendored as two files.
# Texture2D compresses images to BC7 with it when they are first loaded (the results are cached on disk).
# Always optimised: a Debug build of the encoder was many times slower, and the editor usually runs in Debug.
# /RTC1 can't go with /O2, so it is taken out of this folder's Debug flags (they only reach targets made here).
add_library(bc7enc STATIC bc7enc.c)
target_include_directories(bc7enc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
if(MSVC)
    string(REPLACE "/RTC1" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
    string(REPLACE "/Od" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
    target_compile_options(bc7enc PRIVATE $<$<CONFIG:Debug>:/O2>)
endif()
