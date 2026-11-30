# What a build of pp-node's capabilities adds for them, once pp-cpp-core's cmake/PpCapabilitiesRoot.cmake knows which
# it builds (PP_CAPABILITIES_BUILT): pp-ledger for the ledger role, SQLite for the mailbox's store.
if("ledger" IN_LIST PP_CAPABILITIES_BUILT)
  include(PpLedger)
endif()
include(PpNodeDependencies)
