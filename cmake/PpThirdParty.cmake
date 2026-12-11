# pp-cpp-third-party (pp-specs cpp-source-layout CS020): pp's own copies of the leaf libraries no module owns, at the pin
# (cmake/PpPins.cmake). pp-node takes two, each only when it needs it:
#
#   pp_node_third_party(sqlite)       # SQLite::SQLite3: the relay's and the mailbox's store
#   pp_node_third_party(googletest)   # GTest::gtest, GTest::gtest_main: only with the tests on (CS014)
#
# Each comes from that repository's own module for it (cmake/PpThirdParty<Name>.cmake there), so a build without tests
# has no googletest, and is skipped when the build already has one (CS015): a consumer's own, defined before it adds
# pp-node, wins. Only the repository's files are fetched (FILES_ONLY): its zlib is not added (pp-cpp-core's is the
# build's). A library's settings stay in the function's scope.
include_guard(GLOBAL)

function(pp_node_third_party library)
  if(library STREQUAL "sqlite")
    set(_module PpThirdPartySqlite)
    set(_target SQLite::SQLite3)
  elseif(library STREQUAL "googletest")
    set(_module PpThirdPartyGoogletest)
    set(_target GTest::gtest)
  else()
    message(FATAL_ERROR "pp_node_third_party: no library '${library}' (sqlite, googletest)")
  endif()
  if(TARGET ${_target})
    return()
  endif()
  pp_pin_make_available(pp-cpp-third-party FILES_ONLY)
  pp_pin_source_dir(pp-cpp-third-party _src)
  if(NOT EXISTS "${_src}/cmake/${_module}.cmake")
    message(FATAL_ERROR "pp-cpp-third-party at ${_src} has no cmake/${_module}.cmake (v1.0.0 or later)")
  endif()
  include("${_src}/cmake/${_module}.cmake")
  if(NOT TARGET ${_target})
    message(FATAL_ERROR "pp-cpp-third-party's ${_module} did not define ${_target}")
  endif()
endfunction()
