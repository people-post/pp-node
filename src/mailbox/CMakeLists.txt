include(PpNodeLibrary)
set(PP_BROWSER_CAPABILITY mailbox)

# The mailbox, a service the relay serves (projects/node-services SV007; node-relay NR3): its settings, its store and
# the service that opens it while the relay role runs; NR3 adds its calls. Headless.
pp_node_add_library(pp_node_mailbox
  SOURCES
    MailboxCalls.cpp
    MailboxService.cpp
    MailboxSettings.cpp
    MailboxStore.cpp
  PUBLIC_LIBS
    pp_node_relay
  PRIVATE_LIBS
    SQLite::SQLite3)
# Whichever node build links the service starts it (src/app/main.cpp).
target_compile_definitions(pp_node_mailbox PUBLIC PP_NODE_HAS_MAILBOX)

if(PP_BROWSER_BUILD_TESTS)
  pp_add_test_subdirectory(tests)
endif()
