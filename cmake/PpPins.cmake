# pp-node's pin list: every people-post repository it builds against, at one release tag each, in one place
# (pp-specs cpp-source-layout CS016). The cmake/Pp<Lib>.cmake files add each library with its options and hold no tag;
# the mechanism is cmake/PpFetchPin.cmake (pp-cpp-common's copy). In one configure the first pin of a repository wins:
# as the top-level project these are the build's; inside another project, that project's own pins come first, and a
# newer tag here than the one it chose prints a warning naming both.
#
# Bump a pin here, and only here. -D<PREFIX>_GIT_TAG=… overrides one tag for a build, -D<PREFIX>_SOURCE_DIR=… one
# library's source, -DPP_SIBLINGS_DIR=.. all of them (never in a packaged build).
include_guard(GLOBAL)
include(PpFetchPin)

#      repo               tag                used by
pp_pin(pp-cpp-common      TAG v1.16.0)       # the runtime, JSON, logging, public addresses
pp_pin(pp-cpp-crypto      TAG v2.5.0)        # sodium, ML-KEM / ML-DSA, BoringSSL (namespace pp::crypto)
pp_pin(pp-cpp-mesh-types  TAG v3.0.0)        # the mesh's vocabulary (pp-cpp-core's cmake/PpCppMeshTypes.cmake)
pp_pin(pp-cpp-amp         TAG v9.17.0)       # the Amp links (cmake/PpCppAmp.cmake)
pp_pin(pp-cpp-mesh        TAG v16.3.0)       # the mesh host and its services (cmake/PpCppMesh.cmake)
pp_pin(pp-cpp-core        TAG v8.1.0)        # base, product, people, payment, net (cmake/PpCore.cmake)
pp_pin(pp-ledger          TAG lib-v7.9.0)    # the ledger role: its library (pp::ledger), pp-ledger RL013
pp_pin(pp-specs           TAG v1.16.0)       # tests: the shared contracts' frozen vectors
pp_pin(pp-cpp-third-party TAG v1.2.1)        # sqlite (the stores), qrcodegen (the home page), googletest (tests)
