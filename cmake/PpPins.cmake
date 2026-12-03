# pp-node's pin list: every people-post library it builds against, at one release tag each, in one place
# (pp-browser projects/capability-repos CR012: the app owns the version set). The cmake/Pp<Lib>.cmake files add each
# library with its options and hold no tag; the mechanism is cmake/PpFetchPin.cmake (pp-browser's).
#
# Bump a pin here, and only here. -D<PREFIX>_GIT_TAG=… overrides one tag for a build, -D<PREFIX>_SOURCE_DIR=… one
# library's source, -DPP_SIBLINGS_DIR=.. all of them (never in a packaged build). The versions follow pp-browser's,
# which builds pp-node from this repo's pin with its own list.
include_guard(GLOBAL)
include(PpFetchPin)

#      repo           tag                  used by
pp_pin(pp-cpp-common  TAG v1.7.1)          # the runtime, JSON, logging
pp_pin(pp-cpp-crypto  TAG v2.0.0)          # sodium, ML-KEM / ML-DSA, BoringSSL (namespace pp::crypto)
pp_pin(pp-cpp-amp     TAG v7.0.0)          # the Amp links
pp_pin(pp-cpp-mesh    TAG v11.0.0)         # the mesh host and its services
pp_pin(pp-cpp-core    TAG v1.0.1)          # base, product, people, net, node (cmake/PpCore.cmake)
pp_pin(pp-ledger      TAG v2.0.0-rc.1)     # the ledger role (namespace pp::ledger); v2.0.0 once released (RL005)
pp_pin(pp-specs       TAG v1.2.0)          # tests: the shared contracts' frozen vectors
