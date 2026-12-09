include(PpNodeLibrary)
set(PP_CAPABILITY node)

# What a node hosts for the mesh (capability node): its L4 services' flags, its DHT / directory config, its directory
# row and the org seed's admission. pp-cpp-core's node capability until its v3.0.0, pp-node's since (pp-dude
# capability-repos CR031 step 7), on the mesh's host methods only. Every node binary links it. Headless.
pp_node_add_library(pp_node_hosting
  SOURCES
    NodeMeshServices.cpp
  PUBLIC_LIBS
    pp_mesh
    pp_core_people
    pp_core_runtime)

if(PP_BUILD_TESTS)
  pp_add_test_subdirectory(tests)
endif()
