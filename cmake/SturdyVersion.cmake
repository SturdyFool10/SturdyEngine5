include_guard(GLOBAL)

# The engine version, read from Foundation/src/Foundation/Version.hpp (the one place it is written). Sets STURDY_VERSION_MAJOR/MINOR/PATCH,
# STURDY_VERSION_STAGE, STURDY_VERSION ("0.0.1", what project() and find_package compare) and STURDY_VERSION_STRING ("0.0.1-alpha", what
# directory names and binaries carry). Usable before project().
file(READ "${CMAKE_CURRENT_LIST_DIR}/../Foundation/src/Foundation/Version.hpp" _sturdy_version_header)
foreach(_part MAJOR MINOR PATCH)
    if(NOT _sturdy_version_header MATCHES "#define STURDY_VERSION_${_part} ([0-9]+)")
        message(FATAL_ERROR "Foundation/Version.hpp does not define STURDY_VERSION_${_part}")
    endif()
    set(STURDY_VERSION_${_part} "${CMAKE_MATCH_1}")
endforeach()
if(NOT _sturdy_version_header MATCHES "#define STURDY_VERSION_STAGE \"([A-Za-z0-9.]*)\"")
    message(FATAL_ERROR "Foundation/Version.hpp does not define STURDY_VERSION_STAGE")
endif()
set(STURDY_VERSION_STAGE "${CMAKE_MATCH_1}")
set(STURDY_VERSION "${STURDY_VERSION_MAJOR}.${STURDY_VERSION_MINOR}.${STURDY_VERSION_PATCH}")
if(STURDY_VERSION_STAGE)
    set(STURDY_VERSION_STRING "${STURDY_VERSION}-${STURDY_VERSION_STAGE}")
else()
    set(STURDY_VERSION_STRING "${STURDY_VERSION}")
endif()
unset(_sturdy_version_header)
