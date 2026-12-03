# Sonect native CEF shell. This directory is copied into cef-project/examples
# by the Windows workflow, so it intentionally uses cef-project's helpers.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" SONECT_VERSION)
string(STRIP "${SONECT_VERSION}" SONECT_VERSION)
if(NOT SONECT_VERSION MATCHES "^(0|[1-9][0-9]*)[.](0|[1-9][0-9]*)[.](0|[1-9][0-9]*)$")
  message(FATAL_ERROR "Sonect version must use MAJOR.MINOR.PATCH")
endif()
set(SONECT_VERSION_MAJOR "${CMAKE_MATCH_1}")
set(SONECT_VERSION_MINOR "${CMAKE_MATCH_2}")
set(SONECT_VERSION_PATCH "${CMAKE_MATCH_3}")
configure_file(app_version.h.in app_version.h @ONLY)

set(SONECT_SRCS
  sonect_menu.h
  sonect_menu.cc
  isolated_page_job.h
  isolated_page_job.cc
  translation.cc
  translation_model_download.h
  translation_model_download.cc
  app_factory.h
  app_browser.cc
  app_renderer.cc
  app_other.cc
  browser_client.h
  browser_client.cc
  browser_window.h
  browser_window.cc
  page_glass.h
  page_glass_script.h
  page_glass.cc
  vpn_helper.cc
  protected_store.cc
  video_renderer.cc
  video_network.cc
  video_bridge.cc
  component_tests.cc
  nestable_tasks.h
  chrome_tab_host.h
  chrome_tab_host.cc
  extension_service.h
  extension_pipe.cc
  extension_pipe.h
  extension_service.cc
  extension_bridge.cc
  extensions_panel.h
  extensions_panel.cc
  settings_session.cc
  settings_overlay.h
  motion.h
  settings_overlay.cc
  home_page.cc
  onboarding.cc
  home_system.h
  home_system.cc
  home_weather.cc
  home_weather.h
  profile_data.h
  history_store.h
  history_store.cc
  history_page.cc
  clear_data.h
  clear_data.cc
  profile_data.cc
  adblock_bridge.h
  adblock_bridge.cc
  password_import.cc
  import_source_file.h
  browser_import.h
  chromium_import/bookmark_html.cc
  chromium_import/session_reader.cc
  chromium_import/csv_field_parser.cc
  browser_import.cc
  browser_import_tests.cc
  data_tests.cc
  frosted_backdrop.h
  frosted_backdrop.cc
  shell_surface.h
  shell_surface.cc
  main.cc
  typography_native.h
  typography_native.cc
  typography_metrics.h
  resource.h
  win/resource.rc
)

# CEF appends /std:c++17 in its target flags; normalize it before its
# helpers run so that it cannot override CXX_STANDARD for C++/WinRT.
string(REPLACE "/std:c++17" "/std:c++20" CEF_COMPILER_FLAGS "${CEF_COMPILER_FLAGS}")
string(REPLACE "/std:c++17" "/std:c++20" CEF_CXX_COMPILER_FLAGS "${CEF_CXX_COMPILER_FLAGS}")
set(EXAMPLE_TARGET "sonect")
SET_EXAMPLE_SOURCE_GROUPS("${SONECT_SRCS}")

if(USE_SANDBOX)
  add_library(${EXAMPLE_TARGET} SHARED ${SONECT_SRCS})
  SET_EXAMPLE_LIBRARY_TARGET_PROPERTIES(${EXAMPLE_TARGET})
  COPY_SINGLE_FILE(${EXAMPLE_TARGET} ${CEF_BINARY_DIR}/bootstrap.exe ${EXAMPLE_TARGET_OUT_DIR}/${EXAMPLE_TARGET}.exe)
else()
  add_executable(${EXAMPLE_TARGET} WIN32 ${SONECT_SRCS})
  SET_EXAMPLE_EXECUTABLE_TARGET_PROPERTIES(${EXAMPLE_TARGET})
endif()

target_include_directories(${EXAMPLE_TARGET} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# Local multilingual speech. Pin source and build CPU-only static libraries.
include(FetchContent)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_SERVER OFF CACHE BOOL "" FORCE)
set(GGML_NATIVE OFF CACHE BOOL "" FORCE)
# A CI host's instruction set is not the user's CPU. Keep the bundled
# offline recognizer on the portable baseline, including its F16 conversion.
foreach(SONECT_CPU_EXTENSION SSE42 AVX AVX2 AVX_VNNI BMI2 FMA F16C AVX512 AVX512_VBMI AVX512_VNNI AVX512_BF16)
 set(GGML_${SONECT_CPU_EXTENSION} OFF CACHE BOOL "" FORCE)
endforeach()
set(GGML_OPENMP OFF CACHE BOOL "" FORCE)
set(GGML_CUDA OFF CACHE BOOL "" FORCE)
set(GGML_VULKAN OFF CACHE BOOL "" FORCE)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
FetchContent_Declare(sonect_whisper
 GIT_REPOSITORY https://github.com/ggml-org/whisper.cpp.git
 GIT_TAG 4979e04f5dcaccb36057e059bbaed8a2f5288315
 GIT_SHALLOW FALSE)
FetchContent_MakeAvailable(sonect_whisper)
target_link_libraries(${EXAMPLE_TARGET} whisper winmm)

find_program(CARGO_EXECUTABLE cargo REQUIRED)
set(ADBLOCK_LIB "${CMAKE_CURRENT_BINARY_DIR}/adblock/release/sonect_adblock.lib")
file(GLOB_RECURSE ADBLOCK_INPUTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/adblock/src/*.rs" "${CMAKE_CURRENT_SOURCE_DIR}/adblock/filters/*.txt")
add_custom_command(OUTPUT "${ADBLOCK_LIB}"
  COMMAND ${CARGO_EXECUTABLE} build --locked --release --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/adblock/Cargo.toml" --target-dir "${CMAKE_CURRENT_BINARY_DIR}/adblock"
  DEPENDS ${ADBLOCK_INPUTS} adblock/Cargo.toml adblock/Cargo.lock
  VERBATIM)
add_custom_target(sonect_adblock_build DEPENDS "${ADBLOCK_LIB}")
add_library(sonect_adblock STATIC IMPORTED)
set_target_properties(sonect_adblock PROPERTIES IMPORTED_LOCATION "${ADBLOCK_LIB}")
add_dependencies(sonect_adblock sonect_adblock_build)
add_dependencies(${EXAMPLE_TARGET} shared sonect_adblock_build)
enable_language(C)
add_library(sonect_sqlite STATIC third_party/sqlite3.c)
if(MSVC)
  target_compile_options(sonect_sqlite PRIVATE ${CEF_RUNTIME_LIBRARY_FLAG})
endif()
target_compile_definitions(sonect_sqlite PRIVATE SQLITE_OMIT_LOAD_EXTENSION SQLITE_DQS=0 SQLITE_SECURE_DELETE=1)
target_link_libraries(${EXAMPLE_TARGET} shared sonect_sqlite sonect_adblock comctl32 d2d1 msimg32 dxguid userenv ntdll secur32 crypt32 bcrypt dwmapi ws2_32 advapi32 shell32 ole32 oleaut32 oleacc shcore uuid windowsapp CoreMessaging)
target_compile_definitions(${EXAMPLE_TARGET} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
  target_compile_options(${EXAMPLE_TARGET} PRIVATE /utf-8 /EHsc /Zc:__cplusplus)
  target_link_options(${EXAMPLE_TARGET} PRIVATE "/MANIFEST:EMBED" "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/win/sonect.manifest")
endif()
set_target_properties(${EXAMPLE_TARGET} PROPERTIES OUTPUT_NAME "Sonect" CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES)

# Use this distribution's own file lists, including architecture-specific DLLs.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/cef-runtime-list.txt"
     "${CEF_BINARY_FILES};${CEF_RESOURCE_FILES}")

add_custom_command(TARGET ${EXAMPLE_TARGET} POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy
          "${CMAKE_CURRENT_BINARY_DIR}/cef-runtime-list.txt"
          "$<TARGET_FILE_DIR:${EXAMPLE_TARGET}>/cef-runtime-list.txt"
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${CMAKE_CURRENT_SOURCE_DIR}/assets/ui"
          "$<TARGET_FILE_DIR:${EXAMPLE_TARGET}>/ui"
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${CMAKE_CURRENT_SOURCE_DIR}/assets/vpn"
          "$<TARGET_FILE_DIR:${EXAMPLE_TARGET}>/vpn"
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${CMAKE_CURRENT_SOURCE_DIR}/adblock/notices"
          "$<TARGET_FILE_DIR:${EXAMPLE_TARGET}>/licenses/adblock"
  COMMAND ${CMAKE_COMMAND} -E copy
          "${CMAKE_CURRENT_SOURCE_DIR}/chromium_import/LICENSE"
          "$<TARGET_FILE_DIR:${EXAMPLE_TARGET}>/licenses/chromium-import.LICENSE"
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${CMAKE_CURRENT_SOURCE_DIR}/assets/ui/third_party/notices"
          "$<TARGET_FILE_DIR:${EXAMPLE_TARGET}>/licenses/translation"
  COMMAND ${CMAKE_COMMAND} -E copy
          "${CMAKE_CURRENT_SOURCE_DIR}/assets/ui/third_party/bergamot.LICENSE"
          "$<TARGET_FILE_DIR:${EXAMPLE_TARGET}>/licenses/translation/bergamot.LICENSE"
  COMMAND ${CMAKE_COMMAND} -E copy
          "${CMAKE_CURRENT_SOURCE_DIR}/assets/ui/third_party/tinyld.LICENSE"
          "$<TARGET_FILE_DIR:${EXAMPLE_TARGET}>/licenses/translation/tinyld.LICENSE"
  VERBATIM)

# Preview 25 snapshot publishing keeps ordinary CEF validation unchanged.
