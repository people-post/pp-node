# The mailbox capability (projects/node-services SV007): a service the relay serves — store-and-forward for the
# accounts registered there (node-relay NR3). An add-on of pp-node-plus, like the relay role it plugs into; the default
# pp-node never links it (apps/node/CMakeLists.txt checks both). Its src/ mirrors the tree ("domain/mailbox/…"). It
# uses the relay role, net, people and the base below them.
pp_browser_capability(mailbox)

add_subdirectory(src/domain/mailbox)
