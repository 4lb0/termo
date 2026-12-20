if(NOT DEFINED TERMO OR NOT DEFINED WORK_DIR)
  message(FATAL_ERROR "test_cli.cmake requires TERMO and WORK_DIR")
endif()

set(ENV{SDL_VIDEODRIVER} dummy)
set(ENV{SDL_RENDER_DRIVER} software)

function(expect_ok name)
  execute_process(COMMAND ${TERMO} ${ARGN}
    RESULT_VARIABLE result
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err)
  if(NOT "${result}" STREQUAL "0")
    message(FATAL_ERROR "${name}: expected success, got ${result}: ${err}")
  endif()
  set(LAST_OUT "${out}" PARENT_SCOPE)
  set(LAST_ERR "${err}" PARENT_SCOPE)
endfunction()

function(expect_status name expected)
  execute_process(COMMAND ${TERMO} ${ARGN}
    RESULT_VARIABLE result
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err)
  if(NOT "${result}" STREQUAL "${expected}")
    message(FATAL_ERROR "${name}: expected exit ${expected}, got ${result}; stderr=${err}")
  endif()
  set(LAST_OUT "${out}" PARENT_SCOPE)
  set(LAST_ERR "${err}" PARENT_SCOPE)
endfunction()

expect_ok(help --help)
if(NOT LAST_OUT MATCHES "Usage:" OR NOT LAST_OUT MATCHES "--theme")
  message(FATAL_ERROR "help output missing usage/options: ${LAST_OUT}")
endif()

expect_ok(version --version)
if(NOT LAST_OUT MATCHES "termo 0\\.1\\.0")
  message(FATAL_ERROR "unexpected version output: ${LAST_OUT}")
endif()

expect_status(unknown-option 2 --does-not-exist)
if(NOT LAST_ERR MATCHES "unknown option")
  message(FATAL_ERROR "missing unknown option message: ${LAST_ERR}")
endif()

foreach(opt --config --font-size --font-family --font-path --theme --shell
            --startup)
  expect_status(missing-${opt} 2 ${opt})
  if(LAST_ERR STREQUAL "")
    message(FATAL_ERROR "missing option ${opt} produced no error message")
  endif()
endforeach()

expect_status(bad-font-size-alpha 2 --font-size abc)
expect_status(bad-font-size-zero 2 --font-size 0)
expect_status(bad-font-size-high 2 --font-size 1000)
expect_status(bad-theme 2 --theme blue)
expect_status(bad-startup 2 --startup nope)

set(valid_conf "${WORK_DIR}/termo-cli-valid.conf")
file(WRITE "${valid_conf}"
  "font_family = Menlo\n"
  "theme = light\n"
  "font_size = 30\n"
  "startup = tmux\n")
expect_ok(valid-config-and-overrides
  --config "${valid_conf}"
  --font-family "JetBrainsMono Nerd Font Mono"
  --font-size 15
  --theme dark
  --startup tmux
  -- /bin/sh -c "exit 0")

set(bad_conf "${WORK_DIR}/termo-cli-bad.conf")
file(WRITE "${bad_conf}" "theme = dark\nbogus_key = 1\n")
expect_status(bad-config 2 --config "${bad_conf}" -- /bin/sh -c "exit 0")
if(NOT LAST_ERR MATCHES "line 2" OR NOT LAST_ERR MATCHES "unknown key")
  message(FATAL_ERROR "bad config error lacks context: ${LAST_ERR}")
endif()

expect_ok(missing-config
  --config "${WORK_DIR}/termo-cli-missing.conf"
  -- /bin/sh -c "exit 0")

expect_status(bad-font-family 1 --font-family Menlo --
  /bin/sh -c "exit 0")
if(NOT LAST_ERR MATCHES "JetBrains")
  message(FATAL_ERROR "bad font family error lacks JetBrains context: ${LAST_ERR}")
endif()

expect_status(bad-font-path 1 --font-path /nonexistent/termo-font.ttf --
  /bin/sh -c "exit 0")
if(NOT LAST_ERR MATCHES "JetBrains")
  message(FATAL_ERROR "bad font path error lacks JetBrains context: ${LAST_ERR}")
endif()

set(empty_conf "${WORK_DIR}/termo-cli-empty.conf")
file(WRITE "${empty_conf}" "# comment\n\n")
expect_ok(comment-only-config
  --config "${empty_conf}"
  -- /bin/sh -c "exit 0")

expect_ok(quick-output -- /bin/sh -c "printf 'hello\\n'; exit 0")
expect_ok(render-hold-eof --
  /bin/sh -c "printf '\\033[?2026hhello'; exit 0")

file(REMOVE "${valid_conf}" "${bad_conf}" "${empty_conf}")
message(STATUS "test_cli: ok")
