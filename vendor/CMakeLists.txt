set(SPDLOG_USE_STD_FORMAT ON)

set(ABSL_PROPAGATE_CXX_STD ON)
set(ABSL_ENABLE_INSTALL ON)
if (NOT BUILD_SHARED_LIBS)
  set(ABSL_MSVC_STATIC_RUNTIME ON)
endif()

set(GLM_BUILD_LIBRARY ON)

set(SDLMIXER_FLAC OFF)
set(SDLMIXER_GME OFF)
set(SDLMIXER_MP3 OFF)
set(SDLMIXER_MIDI OFF)
set(SDLMIXER_WAVE ON)
set(SDLMIXER_WAVPACK OFF)
set(SDLMIXER_OPUS OFF)
set(SDLMIXER_VORBIS_TREMOR OFF)
set(SDLMIXER_VORBIS_VORBISFILE OFF)
set(SDLMIXER_MOD OFF)

set(protobuf_LOCAL_DEPENDENCIES_ONLY ON)
set(protobuf_BUILD_TESTS OFF)
set(protobuf_BUILD_PROTOC_BINARIES  ON)
set(protobuf_BUILD_LIBPROTOC ON)
set(protobuf_BUILD_LIBUPB ON)
set(protobuf_BUILD_EXAMPLES OFF)
set(protobuf_BUILD_CONFORMANCE OFF)
set(protobuf_WITH_ZLIB OFF)

set(SDL_TESTS off)
set(SDL_EXAMPLES off)
if(APPLE)
  # On macOS gyar draws only with SDL_GPU on Metal (the app ships only Metal shaders), so SDL's
  # Vulkan, OpenGL and 2D renderer code is never used, nor are these subsystems gyar never calls.
  foreach(_sdl_unused VULKAN OPENGL OPENGLES RENDER CAMERA HAPTIC POWER SENSOR DIALOG TRAY)
    set(SDL_${_sdl_unused} OFF CACHE BOOL "" FORCE)
  endforeach()
endif()

add_subdirectory(absl)
add_subdirectory(imgui)
if(APPLE)
  # macOS ships SQLite (newer than the copy in vendor/sqlite3): link it instead of building 700 KB
  # of SQLite into the app. The databases open in serialized mode (SQLITE_OPEN_FULLMUTEX), as
  # with the vendored build's default.
  find_library(GYAR_SYSTEM_SQLITE3 sqlite3 REQUIRED)
  add_library(sqlite3 INTERFACE)
  target_link_libraries(sqlite3 INTERFACE "${GYAR_SYSTEM_SQLITE3}")
else()
  add_subdirectory(sqlite3)
endif()
add_subdirectory(glm)
add_subdirectory(implot)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(implot PRIVATE "$<$<CONFIG:MinSizeRel>:-Oz>")
endif()
add_subdirectory(spdlog)
add_subdirectory(protobuf)
# Protobuf's runtime only runs when loading and saving (settings, bundles, stats), and ImPlot only
# draws the stats screens' plots: neither runs while a scenario plays, so both are built for size
# (see src/aim/CMakeLists.txt).
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(libprotobuf PRIVATE "$<$<CONFIG:MinSizeRel>:-Oz>")
endif()
add_subdirectory(googletest)
add_subdirectory(protobuf-matchers)
add_subdirectory(miniz)
add_subdirectory(json)
include(${CMAKE_CURRENT_SOURCE_DIR}/protobuf/cmake/protobuf-generate.cmake)

# version 3.4.14
add_subdirectory(SDL3)
# SDL's dynamic API (src/dynapi) lets an SDL3_DYNAMIC_API environment variable swap in another SDL
# library at run time. Its jump table refers to every SDL function, which keeps all of SDL in the
# app, used or not (the software renderer, blitters, YUV conversion, ...). gyar links SDL
# statically and ships its own copy, so it turns that off (see SDL_dynapi.h) and the linker strips
# what gyar never calls.
#
# SDL_LEAN_AND_MEAN leaves out SDL's optimized software blitters, RLE and YUV conversion, and
# SDL_DISABLE_STB its stb_image based PNG/JPEG loading: gyar draws with SDL_GPU and decodes images
# itself (vendor/SDL_image), straight into the RGBA layout its textures use. A surface conversion
# SDL still does (a custom cursor, say) uses its generic blitter, which gives the same pixels.
if(TARGET SDL3-static)
  target_compile_definitions(SDL3-static PRIVATE GYAR_SDL_NO_DYNAMIC_API SDL_LEAN_AND_MEAN SDL_DISABLE_STB)
endif()
add_subdirectory(SDL_mixer)

add_subdirectory(SDL_image)

