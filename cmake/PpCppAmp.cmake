# Add people-post/pp-cpp-amp (ADP L1, MSH L2, channel L3, link) for the mesh and the ledger role, at its pin
# (cmake/PpPins.cmake; PP_CPP_AMP_GIT_TAG), a local checkout (PP_CPP_AMP_SOURCE_DIR) or a sibling (PP_SIBLINGS_DIR).
# pp-cpp-core added it until v3.0.0; since then the app that needs it does (pp-dude capability-repos CR031 step 7).
# Loaded by cmake/PpNodeCapabilitiesBuild.cmake, after pp-cpp-common and pp-cpp-crypto (core's PpCapabilitiesRoot):
# Amp takes those targets from here. Its tests run in pp-cpp-amp's CI.
include_guard(GLOBAL)

set(PP_AMP_BUILD_TESTS OFF CACHE BOOL "Build pp-cpp-amp tests" FORCE)

if(NOT TARGET pp_amp_l1)
  pp_pin_make_available(pp-cpp-amp)
endif()

foreach(_layer pp_amp_l1 pp_amp_l2 pp_amp_l3 pp_amp_link)
  if(NOT TARGET ${_layer})
    message(FATAL_ERROR "pp-cpp-amp did not define target ${_layer}")
  endif()
endforeach()
