# Optional compiler cache: ccache everywhere, falling back to sccache on
# Windows when ccache isn't installed (e.g. local dev machines without choco).
#
# One file for every repository built on pp-cpp-core (cpp-source-layout CS012): each root loads it before project(),
# before pp-cpp-core is fetched, so pp-node and pp-dude keep a copy, and their CI checks it is this file at the pin.
#
# Enable with -DPP_COMPILER_CACHE=ON before or during configure.
# Launchers must be set before project(); MSVC debug-format tweaks run after.

# The build options' old names (cpp-source-layout CS011): PP_BROWSER_<name> is now PP_<name>. For one release an old
# name given on the command line, or left in a build folder's cache, still works: it is copied to the new name (it wins:
# it is the one just set), dropped from the cache, and a warning names the new one. Here because this is the first
# module every root loads; the old names go in the release after pp-cpp-core 2.1.
set(PP_RENAMED_OPTIONS
  BUILD_TESTS HEADLESS VERSION RELEASE_VERSION COMPILER_CACHE WARNINGS_AS_ERRORS MOBILE DEV_PIN PACKAGED_BUILD UI_DEMO
  MACOS_DEPLOYMENT_TARGET WITH_LEDGER)
foreach(_pp_name IN LISTS PP_RENAMED_OPTIONS)
  if(DEFINED CACHE{PP_BROWSER_${_pp_name}})
    get_property(_pp_type CACHE PP_BROWSER_${_pp_name} PROPERTY TYPE)
    if(NOT _pp_type STREQUAL "BOOL")
      set(_pp_type STRING)
    endif()
    set(PP_${_pp_name} "$CACHE{PP_BROWSER_${_pp_name}}" CACHE ${_pp_type} "" FORCE)
    unset(PP_BROWSER_${_pp_name} CACHE)
    message(WARNING "PP_BROWSER_${_pp_name} is now PP_${_pp_name} (cpp-source-layout CS011): the old name is read "
                    "for one more release")
  endif()
endforeach()
option(PP_COMPILER_CACHE "Use ccache (falling back to sccache on Windows) when available" OFF)

function(pp_configure_compiler_cache)
  if(NOT PP_COMPILER_CACHE)
    return()
  endif()

  if(WIN32)
    find_program(PP_COMPILER_CACHE_BIN NAMES ccache sccache)
  else()
    find_program(PP_COMPILER_CACHE_BIN ccache)
  endif()

  if(NOT PP_COMPILER_CACHE_BIN)
    message(WARNING "PP_COMPILER_CACHE=ON but no compiler cache was found in PATH")
    return()
  endif()

  get_filename_component(PP_COMPILER_CACHE_NAME "${PP_COMPILER_CACHE_BIN}" NAME_WE)

  set(CMAKE_C_COMPILER_LAUNCHER "${PP_COMPILER_CACHE_BIN}" CACHE STRING "C compiler launcher" FORCE)
  set(CMAKE_CXX_COMPILER_LAUNCHER "${PP_COMPILER_CACHE_BIN}" CACHE STRING "CXX compiler launcher" FORCE)
  message(STATUS "Compiler cache: ${PP_COMPILER_CACHE_NAME} (${PP_COMPILER_CACHE_BIN})")
endfunction()

function(pp_finalize_compiler_cache)
  if(NOT PP_COMPILER_CACHE)
    return()
  endif()
  if(NOT WIN32 OR NOT MSVC)
    return()
  endif()
  if(NOT CMAKE_CXX_COMPILER_LAUNCHER)
    return()
  endif()

  # Neither ccache nor sccache can cache MSVC compiles that write separate PDBs (/Zi).
  if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.25")
    cmake_policy(SET CMP0141 NEW)
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>"
        CACHE STRING "MSVC debug info format for compiler cache compatibility" FORCE)
  else()
    foreach(_flag_var
        CMAKE_C_FLAGS_DEBUG CMAKE_CXX_FLAGS_DEBUG
        CMAKE_C_FLAGS_RELWITHDEBINFO CMAKE_CXX_FLAGS_RELWITHDEBINFO)
      string(REPLACE "/Zi" "/Z7" ${_flag_var} "${${_flag_var}}")
    endforeach()
  endif()
endfunction()
