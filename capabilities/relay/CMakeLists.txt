# The relay capability (projects/node-services SV007; node-relay NR001): the relay role, an add-on of pp-node-plus —
# with it on the node is a relay; the services it serves (the mailbox, …) are capabilities of their own. Only
# pp-node-plus links add-ons; the default pp-node never does (apps/node/CMakeLists.txt checks both). Its src/ mirrors the tree ("domain/relay/…"). It uses net, people
# and the base below them: beside node, not on it (it runs on the mesh, pp-cpp-mesh).
pp_browser_capability(relay)

add_subdirectory(src/domain/relay)
