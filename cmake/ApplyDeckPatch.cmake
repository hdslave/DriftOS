# FetchContent may rerun the patch step with the patch already in place.
execute_process(COMMAND "${GIT}" apply --reverse --check "${PATCH_FILE}"
    RESULT_VARIABLE already_applied ERROR_QUIET)
if(NOT already_applied EQUAL 0)
    execute_process(COMMAND "${GIT}" apply "${PATCH_FILE}" COMMAND_ERROR_IS_FATAL ANY)
endif()
