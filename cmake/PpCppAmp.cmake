# Add people-post/pp-cpp-amp (ADP L1, MSH L2, channel L3, link) for the mesh and the ledger role, at its pin
# (cmake/PpPins.cmake; PP_CPP_AMP_GIT_TAG), a local checkout (PP_CPP_AMP_SOURCE_DIR) or a sibling (PP_SIBLINGS_DIR).
# pp-cpp-core added it until v3.0.0; since then the app that needs it does.
# Loaded by cmake/PpNodeCapabilitiesBuild.cmake, after pp-cpp-common and pp-cpp-crypto (core's PpCapabilitiesRoot):
# Amp takes those targets from here. Its tests and lab are its own CI's: off when another project adds it (pp-specs
# cpp-source-layout CS014).
include_guard(GLOBAL)

if(NOT TARGET pp_amp_l1)
  pp_pin_make_available(pp-cpp-amp)
endif()

foreach(_layer pp_amp_l1 pp_amp_l2 pp_amp_l3 pp_amp_link)
  if(NOT TARGET ${_layer})
    message(FATAL_ERROR "pp-cpp-amp did not define target ${_layer}")
  endif()
endforeach()
