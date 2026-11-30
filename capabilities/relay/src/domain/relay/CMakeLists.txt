include(PpBrowserDomain)

# The relay role, an add-on of pp-node-plus (projects/node-services SV007): with it on, the node is a relay. Its
# settings so far; NR3 adds the relay protocol's endpoint, certificate, registration and invites. The services it serves
# are capabilities of their own (capabilities/mailbox, …), which read their settings with ServiceSettings. Headless.
pp_browser_add_domain_library(pp_domain_relay
  SOURCES
    RelayService.cpp
    RelaySettings.cpp
    ServiceSettings.cpp
  PUBLIC_LIBS
    pp_mesh)
# Whichever node build links the service starts it (apps/node/src/app/node/main.cpp), as PP_NODE_HAS_LEDGER does the ledger's.
target_compile_definitions(pp_domain_relay PUBLIC PP_NODE_HAS_RELAY)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
