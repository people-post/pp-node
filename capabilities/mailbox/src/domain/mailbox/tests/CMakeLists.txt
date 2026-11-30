include(PpBrowserTesting)

add_executable(pp_browser_domain_mailbox_test
  mailbox_calls_test.cpp
  mailbox_service_test.cpp
  mailbox_settings_test.cpp
  mailbox_store_test.cpp)
target_link_libraries(pp_browser_domain_mailbox_test PRIVATE
  pp_domain_mailbox
  SQLite::SQLite3
  GTest::gtest
  GTest::gtest_main)
pp_browser_apply_warnings(pp_browser_domain_mailbox_test)
pp_browser_add_gtest(pp_browser_domain_mailbox_test)
