# Add people-post/pp-cpp-mesh (namespace pp::mesh, includes mesh/…): the mesh host and its services. Targets: pp_mesh
# (all but the harness), pp_mesh_<folder>, pp_mesh_testing (the in-memory Amp harnesses, for tests).
#
# At its pin (cmake/PpPins.cmake; PP_CPP_MESH_GIT_TAG), a local checkout (PP_CPP_MESH_SOURCE_DIR) or a sibling
# (PP_SIBLINGS_DIR). pp-cpp-core added it until v3.0.0; since then the app that needs it does. Loaded by
# cmake/PpNodeCapabilitiesBuild.cmake after cmake/PpCppAmp.cmake, and after pp-cpp-common, pp-cpp-crypto and
# pp-cpp-mesh-types (core's PpCapabilitiesRoot): the mesh takes all four targets from here, so pp_mesh_types is core's
# (cmake/PpCppMeshTypes.cmake), never a second one.
include_guard(GLOBAL)

if(TARGET pp_mesh)
  return()
endif()
foreach(_target pp_common pp_crypto pp_mesh_types pp_amp_link)
  if(NOT TARGET ${_target})
    message(FATAL_ERROR "PpCppMesh: ${_target} must exist first (include after core's PpCapabilitiesRoot has added "
                        "pp-cpp-common, pp-cpp-crypto and pp-cpp-mesh-types, and after PpCppAmp)")
  endif()
endforeach()

# Its tests and lab are pp-cpp-mesh's CI's: off when another project adds it (pp-specs cpp-source-layout CS014). Router
# mapping's UPnP-IGD stays at the mesh's default (PP_MESH_WITH_UPNP: on for desktop and server builds); the node maps
# its port when it is not reached at its own address (home-node hn5). Its -Werror follows the build's
# PP_WARNINGS_AS_ERRORS by its own default (since v13.7.0).

pp_pin_make_available(pp-cpp-mesh)

foreach(_target pp_mesh pp_mesh_testing)
  if(NOT TARGET ${_target})
    message(FATAL_ERROR "pp-cpp-mesh did not define target ${_target}")
  endif()
endforeach()
