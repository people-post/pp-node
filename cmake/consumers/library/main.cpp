#include "node/mailbox/MailboxSettings.h"
#include "node/relay/RelaySettings.h"

#include <cstdio>

int main() {
  const pp::node::relay::RelaySettings relay;
  const pp::node::mailbox::MailboxSettings mailbox;
  std::printf("pp-node consumer: relay %s, mailbox settings %zu bytes\n", relay.enabled ? "on" : "off",
              sizeof(mailbox));
  return 0;
}
