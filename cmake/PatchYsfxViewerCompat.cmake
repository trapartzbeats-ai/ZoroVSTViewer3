# Apply the small, pinned YSFX compatibility extension used by the Viewer:
# null-safe standalone transport, 256 slider masks, and optional sidechain bus.
set(_patch "${CMAKE_CURRENT_LIST_DIR}/../patches/ysfx-viewer-compat.patch")
execute_process(
    COMMAND git -C "${YSFX_SOURCE_DIR}" apply --reverse --check "${_patch}"
    RESULT_VARIABLE _already_applied
    OUTPUT_QUIET ERROR_QUIET)
if (_already_applied EQUAL 0)
    return()
endif()
execute_process(
    COMMAND git -C "${YSFX_SOURCE_DIR}" apply "${_patch}"
    RESULT_VARIABLE _apply_result
    OUTPUT_VARIABLE _apply_stdout ERROR_VARIABLE _apply_stderr)
if (NOT _apply_result EQUAL 0)
    message(FATAL_ERROR "Could not apply Viewer YSFX compatibility patch: ${_apply_stdout}${_apply_stderr}")
endif()
