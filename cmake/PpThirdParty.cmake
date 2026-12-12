# pp-cpp-third-party (pp-specs cpp-source-layout CS020): pp's own copies of the leaf libraries no module owns, at the pin
# (cmake/PpPins.cmake). pp-node takes each only when it needs it:
#
#   pp_node_third_party(sqlite)       # SQLite::SQLite3: the relay's and the mailbox's store
#   pp_node_third_party(googletest)   # GTest::gtest, GTest::gtest_main: only with the tests on (CS014)
#   pp_node_third_party(zlib)         # ZLIB::ZLIB: pp-cpp-core's, until core includes zlib's module itself (root)
#
# Each is that repository's own module for it (cmake/PpThirdParty<Name>.cmake there, v1.1.0 or later), included alone
# from a files-only pin, the way its docs/BUILD.md gives: a build without tests has no googletest. A module adds its
# library once, only if the build has none yet (CS015: a consumer's own, defined before it adds pp-node, wins), and its
# settings stay inside it.
include_guard(GLOBAL)

function(pp_node_third_party library)
  if(library STREQUAL "sqlite")
    set(_module PpThirdPartySqlite)
    set(_targets SQLite::SQLite3)
  elseif(library STREQUAL "googletest")
    set(_module PpThirdPartyGoogletest)
    set(_targets GTest::gtest)
  elseif(library STREQUAL "zlib")
    set(_module PpThirdPartyZlib)
    set(_targets ZLIB::ZLIB zlib zlibstatic) # pp-cpp-core takes any of these (and names it ZLIB::ZLIB)
  else()
    message(FATAL_ERROR "pp_node_third_party: no library '${library}' (sqlite, googletest, zlib)")
  endif()
  foreach(_target IN LISTS _targets)
    if(TARGET ${_target})
      return()
    endif()
  endforeach()
  pp_pin_make_available(pp-cpp-third-party FILES_ONLY)
  pp_pin_source_dir(pp-cpp-third-party _src)
  if(NOT EXISTS "${_src}/cmake/${_module}.cmake")
    message(FATAL_ERROR "pp-cpp-third-party at ${_src} has no cmake/${_module}.cmake (v1.1.0 or later)")
  endif()
  include("${_src}/cmake/${_module}.cmake")
  list(GET _targets 0 _target)
  if(NOT TARGET ${_target})
    message(FATAL_ERROR "pp-cpp-third-party's ${_module} did not define ${_target}")
  endif()
endfunction()
