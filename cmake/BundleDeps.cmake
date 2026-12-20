# Copy runtime dylibs into a macOS app bundle and fix load commands/rpaths so
# the bundle is relocatable (can be moved to /Applications or another Mac).
# Arguments: -DAPP=<bundle dir> -DEXE=<bundle executable>
#            -DGHOSTTY_LIB=<libghostty-vt dylib> -DSDL_LIB=<libSDL3 dylib>

if(NOT APP OR NOT EXE OR NOT GHOSTTY_LIB OR NOT SDL_LIB)
  message(FATAL_ERROR "BundleDeps.cmake: missing arguments")
endif()

set(INSTALL_NAME_TOOL "/usr/bin/install_name_tool")
set(OTOOL "/usr/bin/otool")
set(CODESIGN "/usr/bin/codesign")

file(REAL_PATH "${GHOSTTY_LIB}" GHOSTTY_REAL)
file(REAL_PATH "${SDL_LIB}" SDL_REAL)
set(FRAMEWORKS "${APP}/Contents/Frameworks")
file(MAKE_DIRECTORY "${FRAMEWORKS}")

execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                        "${GHOSTTY_REAL}" "${FRAMEWORKS}/libghostty-vt.1.dylib"
                RESULT_VARIABLE r)
if(NOT r EQUAL 0)
  message(FATAL_ERROR "failed to copy libghostty-vt")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                        "${SDL_REAL}" "${FRAMEWORKS}/libSDL3.0.dylib"
                RESULT_VARIABLE r)
if(NOT r EQUAL 0)
  message(FATAL_ERROR "failed to copy libSDL3")
endif()

execute_process(COMMAND "${INSTALL_NAME_TOOL}" -id "@rpath/libghostty-vt.1.dylib"
                        "${FRAMEWORKS}/libghostty-vt.1.dylib"
                RESULT_VARIABLE r)
if(NOT r EQUAL 0)
  message(FATAL_ERROR "failed to set libghostty-vt install name")
endif()
execute_process(COMMAND "${INSTALL_NAME_TOOL}" -id "@rpath/libSDL3.0.dylib"
                        "${FRAMEWORKS}/libSDL3.0.dylib"
                RESULT_VARIABLE r)
if(NOT r EQUAL 0)
  message(FATAL_ERROR "failed to set libSDL3 install name")
endif()

# Point the executable at the bundled dylibs.
execute_process(COMMAND "${INSTALL_NAME_TOOL}" -change
                        "/opt/homebrew/opt/sdl3/lib/libSDL3.0.dylib"
                        "@rpath/libSDL3.0.dylib" "${EXE}" RESULT_VARIABLE r)
if(NOT r EQUAL 0)
  message(FATAL_ERROR "failed to rewrite libSDL3 load command")
endif()
execute_process(COMMAND "${INSTALL_NAME_TOOL}" -change
                        "/opt/homebrew/lib/libSDL3.0.dylib"
                        "@rpath/libSDL3.0.dylib" "${EXE}" RESULT_VARIABLE r)
# The second path may not be present; ignore a failure there.
execute_process(COMMAND "${INSTALL_NAME_TOOL}" -change
                        "${GHOSTTY_REAL}" "@rpath/libghostty-vt.1.dylib"
                        "${EXE}" RESULT_VARIABLE r)
# Also ignore failures for already-@rpath loads.

execute_process(COMMAND "${OTOOL}" -l "${EXE}"
                OUTPUT_VARIABLE OTOOL_OUT)
if(NOT OTOOL_OUT MATCHES "@executable_path/../Frameworks")
  execute_process(COMMAND "${INSTALL_NAME_TOOL}" -add_rpath
                          "@executable_path/../Frameworks" "${EXE}"
                  RESULT_VARIABLE r)
  if(NOT r EQUAL 0)
    message(FATAL_ERROR "failed to add bundle rpath")
  endif()
endif()

# Deep signing must sign nested dylibs first, then the bundle.
foreach(lib "${FRAMEWORKS}/libghostty-vt.1.dylib"
            "${FRAMEWORKS}/libSDL3.0.dylib")
  execute_process(COMMAND "${CODESIGN}" --force --sign - "${lib}"
                  RESULT_VARIABLE r)
  if(NOT r EQUAL 0)
    message(FATAL_ERROR "failed to codesign ${lib}")
  endif()
endforeach()
execute_process(COMMAND "${CODESIGN}" --force --sign - "${APP}"
                RESULT_VARIABLE r)
if(NOT r EQUAL 0)
  message(FATAL_ERROR "failed to codesign ${APP}")
endif()
