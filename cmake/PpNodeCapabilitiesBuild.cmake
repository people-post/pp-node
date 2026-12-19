# What a build of pp-node's capabilities adds for them, once pp-cpp-core's cmake/PpCapabilitiesRoot.cmake knows which
# it builds (PP_CAPABILITIES_BUILT), in this order: pp-cpp-amp and pp-cpp-mesh for every one of them (core adds neither
# since v3.0.0), pp-ledger for the ledger role (it takes Amp from here), SQLite for the relay's, the mailbox's and the
# store's databases (pp-cpp-third-party's, cmake/PpThirdParty.cmake). Core's root has added pp-cpp-common, pp-cpp-crypto
# and pp-cpp-mesh-types by then.
set(_pp_node_on_the_mesh FALSE)
foreach(_pp_cap node relay mailbox store ledger)
  if(_pp_cap IN_LIST PP_CAPABILITIES_BUILT)
    set(_pp_node_on_the_mesh TRUE)
  endif()
endforeach()
if(_pp_node_on_the_mesh)
  include(PpCppAmp)
  include(PpCppMesh)
endif()
if("ledger" IN_LIST PP_CAPABILITIES_BUILT)
  include(PpLedger)
endif()
if("relay" IN_LIST PP_CAPABILITIES_BUILT OR "mailbox" IN_LIST PP_CAPABILITIES_BUILT
   OR "store" IN_LIST PP_CAPABILITIES_BUILT)
  include(PpThirdParty)
  pp_node_third_party(sqlite)
endif()
