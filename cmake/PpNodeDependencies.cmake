# pp-node's own vendored code (third_party/): SQLite, the mailbox's store (capabilities/mailbox). Built only for what links
# it (EXCLUDE_FROM_ALL): the default pp-node never does. An app that builds pp-node beside its own SQLite (pp-browser)
# has one sqlite3 target: the first one added.
include_guard(GLOBAL)
if(NOT TARGET sqlite3)
  get_filename_component(_pp_node_third_party "${CMAKE_CURRENT_LIST_DIR}/../third_party" ABSOLUTE)
  add_subdirectory("${_pp_node_third_party}/sqlite" "${CMAKE_BINARY_DIR}/third_party/sqlite" EXCLUDE_FROM_ALL)
endif()
