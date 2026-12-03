#pragma once

#include "common/Error.h"
#include "common/Value.h"

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/**
 * Reading a relay service's settings (projects/node-services SV007): the node config's `node.<service>` section, each
 * key with a `PP_NODE_<SERVICE>_<KEY>` override (environment over file). The relay role and each service it serves
 * (the mailbox, …) read theirs this way, so every one says a wrong value the same way.
 */
using SettingsEnv = std::function<const char*(const char*)>;

/** `node.<service>.<key>` as a bool, then its override (1/0, true/false, yes/no, on/off); a wrong value names it. */
Roe<void> ReadServiceBool(const std::string& service, const Object* section, const SettingsEnv& env,
                          const std::string& key, bool& out);

/** The same for text (any string in the file; the override as it is, trimmed). */
Roe<void> ReadServiceString(const std::string& service, const Object* section, const SettingsEnv& env,
                            const std::string& key, std::string& out);

/** The same for a whole number, which must then lie in [min, max]. */
Roe<void> ReadServiceInt(const std::string& service, const Object* section, const SettingsEnv& env,
                         const std::string& key, int64_t min, int64_t max, int64_t& out);

/** The section's keys not in `known`, appended to `unknown` (none when either is null). */
void UnknownServiceKeys(const Object* section, std::initializer_list<const char*> known,
                        std::vector<std::string>* unknown);

/** "16 MiB", "256 KiB", "1000 bytes" (for the start log). */
std::string DescribeBytes(int64_t bytes);

} // namespace pp::node::relay
