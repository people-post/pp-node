# pp-node's pin list: every people-post library it builds against, at one release tag each, in one place
# (pp-browser projects/capability-repos CR012: the app owns the version set). The cmake/Pp<Lib>.cmake files add each
# library with its options and hold no tag; the mechanism is cmake/PpFetchPin.cmake (pp-browser's).
#
# Bump a pin here, and only here. -D<PREFIX>_GIT_TAG=… overrides one tag for a build, -D<PREFIX>_SOURCE_DIR=… one
# library's source, -DPP_SIBLINGS_DIR=.. all of them (never in a packaged build). The versions follow pp-browser's,
# which builds pp-node from this repo's pin with its own list.
include_guard(GLOBAL)
include(PpFetchPin)

#      repo              tag                  used by
pp_pin(pp-cpp-common     TAG v1.8.0)          # the runtime, JSON, logging, public addresses
pp_pin(pp-cpp-crypto     TAG v2.0.0)          # sodium, ML-KEM / ML-DSA, BoringSSL (namespace pp::crypto)
pp_pin(pp-cpp-mesh-types TAG v2.0.0)          # the mesh's vocabulary (pp-cpp-core's cmake/PpCppMeshTypes.cmake)
pp_pin(pp-cpp-amp        TAG v8.1.0)          # the Amp links (cmake/PpCppAmp.cmake)
pp_pin(pp-cpp-mesh       TAG v12.1.0)         # the mesh host and its services (cmake/PpCppMesh.cmake)
pp_pin(pp-cpp-core       TAG v4.0.0)          # base, product, people, payment, net (cmake/PpCore.cmake)
pp_pin(pp-ledger         TAG lib-v2.1.0)      # the ledger role: its library (pp::ledger), pp-ledger RL013
pp_pin(pp-specs          TAG v1.3.0)          # tests: the shared contracts' frozen vectors
