include(PpBrowserDomain)

# The mailbox, a service the relay serves (projects/node-services SV007; node-relay NR3): its settings, its store and
# the service that opens it while the relay role runs; NR3 adds its calls. Headless.
pp_browser_add_domain_library(pp_domain_mailbox
  SOURCES
    MailboxCalls.cpp
    MailboxService.cpp
    MailboxSettings.cpp
    MailboxStore.cpp
  PUBLIC_LIBS
    pp_domain_relay
  PRIVATE_LIBS
    SQLite::SQLite3)
# Whichever node build links the service starts it (apps/node/src/app/node/main.cpp).
target_compile_definitions(pp_domain_mailbox PUBLIC PP_NODE_HAS_MAILBOX)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
