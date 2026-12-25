# CLI argument handling that must not fall through to normal app startup.
# Invoked by CTest with -DPOPTERM=<path to the built popterm binary>.

if(NOT DEFINED POPTERM)
    message(FATAL_ERROR "POPTERM path not provided")
endif()

# --import-theme opens the persistent log sink. Keep the test from creating
# or rotating the developer's real log file under HOME.
set(ENV{POPTERM_LOG_FILE} "none")

# Make sure the "missing file" probe really is missing.
file(REMOVE "/tmp/popterm-cli-no-such-theme.toml")

function(check_result result expected label error)
    if(NOT result STREQUAL expected)
        message(FATAL_ERROR
            "${label}: expected exit ${expected}, got ${result}\n"
            "stderr: ${error}")
    endif()
endfunction()

# Missing value after --import-theme is a usage error (2).
execute_process(
    COMMAND "${POPTERM}" --import-theme
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
check_result("${result}" 2 "import missing value" "${error}")
if(NOT error MATCHES "requires a value")
    message(FATAL_ERROR "expected a 'requires a value' message: ${error}")
endif()

# Empty path is a usage error too, not a normal startup.
execute_process(
    COMMAND "${POPTERM}" --import-theme ""
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
check_result("${result}" 2 "import empty value" "${error}")
if(NOT error MATCHES "non-empty")
    message(FATAL_ERROR "expected a non-empty path message: ${error}")
endif()

# --scheme also needs its value.
execute_process(
    COMMAND "${POPTERM}" --import-theme x --scheme
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
check_result("${result}" 2 "scheme missing value" "${error}")
if(NOT error MATCHES "requires a value")
    message(FATAL_ERROR "expected a 'requires a value' message: ${error}")
endif()

# A missing theme file is a runtime error, not a usage error.
execute_process(
    COMMAND "${POPTERM}" --import-theme
            "/tmp/popterm-cli-no-such-theme.toml"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
check_result("${result}" 1 "import missing file" "${error}")

# ---------------------------------------------------------------------------
# Persistence checks. Run against a temporary config and an isolated TMPDIR so
# the single-instance socket cannot reach a developer's running popterm.
# ---------------------------------------------------------------------------
string(RANDOM LENGTH 8 ALPHABET "0123456789abcdef" work_suffix)
if(DEFINED ENV{TMPDIR} AND NOT "$ENV{TMPDIR}" STREQUAL "")
    set(work "$ENV{TMPDIR}/popterm-cli-${work_suffix}")
else()
    set(work "/tmp/popterm-cli-${work_suffix}")
endif()
file(MAKE_DIRECTORY "${work}")
set(config "${work}/config.toml")
set(theme_file "${work}/schemes.json")
set(isolated_tmp "${work}/tmp")
file(MAKE_DIRECTORY "${isolated_tmp}")

# An import that fails to parse must not rewrite the config at all.
file(WRITE "${config}"
    "# keep me\n"
    "[theme]\n"
    "name = \"catppuccin-mocha\"\n"
    "\n"
    "[window]\n"
    "width = 900\n")
file(SHA256 "${config}" config_before)
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "TMPDIR=${isolated_tmp}" "XDG_RUNTIME_DIR=${isolated_tmp}"
            "${POPTERM}" --config "${config}"
            --import-theme "${work}/does-not-exist.json"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
check_result("${result}" 1 "import invalid theme" "${error}")
file(SHA256 "${config}" config_after)
if(NOT config_before STREQUAL config_after)
    message(FATAL_ERROR
        "a failed --import-theme modified ${config}\n"
        "before: ${config_before}\nafter:  ${config_after}")
endif()

# A successful import with --scheme writes the selected scheme's colours.
file(WRITE "${theme_file}"
    "{\n"
    "  \"schemes\": [\n"
    "    { \"name\": \"First\", \"background\": \"#111111\",\n"
    "      \"foreground\": \"#EEEEEE\" },\n"
    "    { \"name\": \"Second\", \"background\": \"#222222\",\n"
    "      \"foreground\": \"#DDDDDD\", \"red\": \"#00FF00\" }\n"
    "  ]\n"
    "}\n")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "TMPDIR=${isolated_tmp}" "XDG_RUNTIME_DIR=${isolated_tmp}"
            "${POPTERM}" --config "${config}"
            --import-theme "${theme_file}" --scheme Second
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
check_result("${result}" 0 "import selected scheme" "${error}")
if(NOT output MATCHES "imported 'Second'")
    message(FATAL_ERROR "expected the imported scheme name: ${output}")
endif()
file(READ "${config}" config_text)
foreach(expected
        "background = \"#222222\""
        "foreground = \"#dddddd\""
        "palette = [")
    string(FIND "${config_text}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "selected scheme missing '${expected}' in:\n${config_text}")
    endif()
endforeach()
string(FIND "${config_text}" "\"#00ff00\"" found)
if(found EQUAL -1)
    message(FATAL_ERROR
        "selected scheme palette missing red '#00ff00' in:\n${config_text}")
endif()
# The selected scheme replaces the previous preset/file selection.
if(NOT config_text MATCHES "name = \"\"")
    message(FATAL_ERROR
        "import should clear theme.name:\n${config_text}")
endif()

# --check-update: invalid update.url is rejected before any network access.
file(WRITE "${work}/update-bad.toml"
    "[update]\n"
    "url = \"http://example.invalid/update.json\"\n")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "TMPDIR=${isolated_tmp}" "XDG_RUNTIME_DIR=${isolated_tmp}"
            "${POPTERM}" --config "${work}/update-bad.toml" --check-update
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
check_result("${result}" 1 "check-update invalid url" "${error}")
if(NOT error MATCHES "update check failed")
    message(FATAL_ERROR
        "expected an update check failure for an http URL: ${error}")
endif()
if(NOT error MATCHES "update.url")
    message(FATAL_ERROR "expected the invalid key in the error: ${error}")
endif()

# --check-update: an unreachable https URL fails with exit 1.
file(WRITE "${work}/update-refused.toml"
    "[update]\n"
    "url = \"https://127.0.0.1:1/update.json\"\n")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "TMPDIR=${isolated_tmp}" "XDG_RUNTIME_DIR=${isolated_tmp}"
            "${POPTERM}" --config "${work}/update-refused.toml" --check-update
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
check_result("${result}" 1 "check-update refused connection" "${error}")
if(NOT error MATCHES "update check failed")
    message(FATAL_ERROR
        "expected an update check failure for a refused connection: ${error}")
endif()

# --check-update is read-only: a legacy config without config_version must not
# gain a .bak or a rewritten config_version line, and config diagnostics must
# stay out of stderr.
file(WRITE "${work}/update-legacy.toml"
    "[update]\n"
    "url = \"http://example.invalid/update.json\"\n")
file(SHA256 "${work}/update-legacy.toml" legacy_before)
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "TMPDIR=${isolated_tmp}" "XDG_RUNTIME_DIR=${isolated_tmp}"
            "POPTERM_CONFIG=${work}/update-legacy.toml"
            "${POPTERM}" --check-update
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
check_result("${result}" 1 "check-update read-only legacy config" "${error}")
file(SHA256 "${work}/update-legacy.toml" legacy_after)
if(NOT legacy_before STREQUAL legacy_after)
    message(FATAL_ERROR
        "--check-update rewrote the existing config:\n${error}")
endif()
if(EXISTS "${work}/update-legacy.toml.bak")
    message(FATAL_ERROR "--check-update created a config backup")
endif()
if(NOT error MATCHES "^popterm: update check failed: ")
    message(FATAL_ERROR
        "expected only the failure line on stderr:\n${error}")
endif()
if(error MATCHES "\\[INFO\\]" OR error MATCHES "\\[WARN\\]")
    message(FATAL_ERROR "config logs leaked to --check-update stderr:\n${error}")
endif()
if(NOT error MATCHES "update.url")
    message(FATAL_ERROR "expected the invalid key in the error: ${error}")
endif()

# POPTERM_CONFIG selects the config path without --config.
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "TMPDIR=${isolated_tmp}" "XDG_RUNTIME_DIR=${isolated_tmp}"
            "POPTERM_CONFIG=${work}/update-bad.toml"
            "${POPTERM}" --check-update
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
check_result("${result}" 1 "check-update POPTERM_CONFIG" "${error}")
if(NOT error MATCHES "update.url")
    message(FATAL_ERROR
        "expected POPTERM_CONFIG to select the config: ${error}")
endif()

file(REMOVE_RECURSE "${work}")

message(STATUS "CLI usage checks passed")
