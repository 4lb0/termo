cmake_minimum_required(VERSION 3.21)
project(termo VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(CTest)

if(MSVC)
  set(TERMO_WARNINGS /W4)
else()
  set(TERMO_WARNINGS -Wall -Wextra -Wpedantic -Wshadow)
endif()

if(DEFINED ENV{HOME})
  list(APPEND CMAKE_PREFIX_PATH "$ENV{HOME}/.local")
endif()

find_package(SDL3 3.2 CONFIG REQUIRED)
find_package(ghostty-vt 1.1 CONFIG REQUIRED)
find_package(Freetype REQUIRED)
# The ghostty-vt package exports both an rpath linker option and its library
# directory, which makes CMake pass a duplicate -rpath and ld warns. Keep the
# directory (CMake derives the build rpath from it) and drop the duplicate.
if(TARGET ghostty-vt::ghostty-vt)
  get_target_property(_ghostty_link_options ghostty-vt::ghostty-vt
                      INTERFACE_LINK_OPTIONS)
  if(_ghostty_link_options)
    list(FILTER _ghostty_link_options EXCLUDE REGEX "rpath")
    set_target_properties(ghostty-vt::ghostty-vt PROPERTIES
                          INTERFACE_LINK_OPTIONS "${_ghostty_link_options}")
  endif()
endif()

add_library(termo_core STATIC
  src/config.c
  src/font.c
  src/term.c
)
target_include_directories(termo_core PUBLIC src)
target_include_directories(termo_core PRIVATE third_party)
target_link_libraries(termo_core PUBLIC ghostty-vt::ghostty-vt Freetype::Freetype)
if(UNIX AND NOT APPLE)
  target_link_libraries(termo_core PUBLIC m)
  find_library(TERMO_UTIL_LIBRARY util)
  if(TERMO_UTIL_LIBRARY)
    target_link_libraries(termo_core PUBLIC ${TERMO_UTIL_LIBRARY})
  endif()
endif()
target_compile_options(termo_core PRIVATE ${TERMO_WARNINGS})

if(WIN32)
  set(TERMO_PLATFORM_SOURCES src/platform_win32.c)
else()
  set(TERMO_PLATFORM_SOURCES src/platform_posix.c)
endif()

if(APPLE)
  add_executable(termo MACOSX_BUNDLE
    src/main.c
    src/app.c
    src/renderer.c
    ${TERMO_PLATFORM_SOURCES}
  )
  set(TERMO_ICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/AppIcon.icns")
  target_sources(termo PRIVATE "${TERMO_ICON}")
  set_source_files_properties("${TERMO_ICON}" PROPERTIES
    MACOSX_PACKAGE_LOCATION "Resources")
  set_target_properties(termo PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/cmake/Info.plist.in"
    MACOSX_BUNDLE_BUNDLE_NAME "termo"
    MACOSX_BUNDLE_GUI_IDENTIFIER "org.termo.termo"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_COPYRIGHT "MIT License"
    MACOSX_BUNDLE_ICON_FILE "AppIcon.icns"
  )
  add_custom_command(TARGET termo POST_BUILD
    COMMAND ${CMAKE_COMMAND}
      -DAPP=$<TARGET_BUNDLE_DIR:termo>
      -DEXE=$<TARGET_FILE:termo>
      -DGHOSTTY_LIB=$<TARGET_FILE:ghostty-vt::ghostty-vt>
      -DSDL_LIB=$<TARGET_FILE:SDL3::SDL3>
      -DFREETYPE_LIB=$<TARGET_FILE:Freetype::Freetype>
      -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BundleDeps.cmake"
    VERBATIM
  )
else()
  add_executable(termo
    src/main.c
    src/app.c
    src/renderer.c
    ${TERMO_PLATFORM_SOURCES}
  )
endif()
target_include_directories(termo PRIVATE third_party)
target_link_libraries(termo PRIVATE termo_core SDL3::SDL3)
target_compile_options(termo PRIVATE ${TERMO_WARNINGS})

if(APPLE)
  install(TARGETS termo BUNDLE DESTINATION ".")
  # CMake strips build rpaths from the installed executable, which invalidates
  # the ad-hoc signature made at build time. Re-sign the installed bundle.
  install(CODE [[
    execute_process(
      COMMAND /usr/bin/codesign --force --sign - "${CMAKE_INSTALL_PREFIX}/termo.app"
      RESULT_VARIABLE _termo_codesign_result)
    if(NOT _termo_codesign_result EQUAL 0)
      message(FATAL_ERROR "codesign failed for installed termo.app")
    endif()
  ]])
else()
  install(TARGETS termo RUNTIME DESTINATION bin)
endif()

option(TERMO_BUILD_BENCHMARKS "Build the optional in-process benchmark" OFF)
if(TERMO_BUILD_BENCHMARKS)
  add_executable(termo_bench bench/bench.c src/renderer.c)
  target_include_directories(termo_bench PRIVATE src third_party)
  target_link_libraries(termo_bench PRIVATE termo_core SDL3::SDL3)
  target_compile_options(termo_bench PRIVATE ${TERMO_WARNINGS})
  if(UNIX)
    add_executable(termo_tmux_bench bench/tmux_bench.c src/renderer.c
                   ${TERMO_PLATFORM_SOURCES})
    target_include_directories(termo_tmux_bench PRIVATE src third_party)
    target_link_libraries(termo_tmux_bench PRIVATE termo_core SDL3::SDL3)
    target_compile_options(termo_tmux_bench PRIVATE ${TERMO_WARNINGS})
  endif()
endif()

if(BUILD_TESTING)
  add_executable(test_config tests/test_config.c src/config.c)
  target_include_directories(test_config PRIVATE src)
  target_compile_options(test_config PRIVATE ${TERMO_WARNINGS})
  add_test(NAME config COMMAND test_config)

  add_executable(test_vt tests/test_vt.c)
  target_link_libraries(test_vt PRIVATE termo_core)
  target_compile_options(test_vt PRIVATE ${TERMO_WARNINGS})
  add_test(NAME vt COMMAND test_vt)

  add_executable(test_font tests/test_font.c src/font.c src/config.c)
  target_include_directories(test_font PRIVATE src third_party)
  target_link_libraries(test_font PRIVATE Freetype::Freetype)
  if(UNIX AND NOT APPLE)
    target_link_libraries(test_font PRIVATE m)
  endif()
  target_compile_options(test_font PRIVATE ${TERMO_WARNINGS})
  add_test(NAME font COMMAND test_font)

  add_executable(test_render tests/test_render.c src/renderer.c)
  target_include_directories(test_render PRIVATE src third_party)
  target_link_libraries(test_render PRIVATE termo_core SDL3::SDL3)
  target_compile_options(test_render PRIVATE ${TERMO_WARNINGS})
  add_test(NAME render COMMAND test_render)
  set_tests_properties(render PROPERTIES
    ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_RENDER_DRIVER=software"
    TIMEOUT 15)

  if(UNIX)
    find_package(Threads REQUIRED)
    add_executable(test_pty tests/test_pty.c ${TERMO_PLATFORM_SOURCES})
    target_link_libraries(test_pty PRIVATE termo_core Threads::Threads)
    target_compile_options(test_pty PRIVATE ${TERMO_WARNINGS})
    add_test(NAME pty COMMAND test_pty)
    set_tests_properties(pty PROPERTIES TIMEOUT 15)

    add_executable(test_compat tests/test_compat.c ${TERMO_PLATFORM_SOURCES})
    target_link_libraries(test_compat PRIVATE termo_core)
    target_compile_options(test_compat PRIVATE ${TERMO_WARNINGS})
    add_test(NAME compat COMMAND test_compat)
    set_tests_properties(compat PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 40)

    add_executable(test_tmux tests/test_tmux.c ${TERMO_PLATFORM_SOURCES})
    target_link_libraries(test_tmux PRIVATE termo_core)
    target_compile_options(test_tmux PRIVATE ${TERMO_WARNINGS})
    add_test(NAME tmux COMMAND test_tmux)
    set_tests_properties(tmux PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90)

    add_test(NAME app_smoke
      COMMAND ${CMAKE_COMMAND} -E env
              SDL_VIDEODRIVER=dummy
              SDL_RENDER_DRIVER=software
              $<TARGET_FILE:termo> -- /bin/sh -c "printf 'hello\\n'; exit 0"
    )
    set_tests_properties(app_smoke PROPERTIES TIMEOUT 15)

    add_test(NAME cli
      COMMAND ${CMAKE_COMMAND}
              -DTERMO=$<TARGET_FILE:termo>
              -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}
              -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cli.cmake
    )
    set_tests_properties(cli PROPERTIES TIMEOUT 30)
  endif()
endif()
