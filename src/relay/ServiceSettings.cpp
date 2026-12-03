#include "node/relay/ServiceSettings.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <optional>

namespace pp::node::relay {
using namespace ::pp::core;
namespace {

std::string Trim(std::string s) {
  const auto not_space = [](unsigned char c) { return !std::isspace(c); };
  s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
  s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
  return s;
}

std::optional<bool> ParseBool(std::string text) {
  text = Trim(std::move(text));
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (text == "1" || text == "true" || text == "yes" || text == "on") {
    return true;
  }
  if (text == "0" || text == "false" || text == "no" || text == "off") {
    return false;
  }
  return std::nullopt;
}

std::optional<int64_t> ParseInt(std::string text) {
  text = Trim(std::move(text));
  int64_t value = 0;
  const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc() || end != text.data() + text.size() || text.empty()) {
    return std::nullopt;
  }
  return value;
}

std::string Upper(const std::string& text) {
  std::string out;
  for (const char c : text) {
    out += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return out;
}

std::string EnvName(const std::string& service, const std::string& key) {
  return "PP_NODE_" + Upper(service) + "_" + Upper(key);
}

std::string ConfigName(const std::string& service, const std::string& key) {
  return "node." + service + "." + key;
}

} // namespace

Roe<void> ReadServiceBool(const std::string& service, const Object* section, const SettingsEnv& env,
                          const std::string& key, bool& out) {
  if (section && section->entries().contains(key)) {
    const auto value = section->getIf<bool>(key);
    if (!value) {
      return Error(ConfigName(service, key) + " must be true or false");
    }
    out = *value;
  }
  const std::string name = EnvName(service, key);
  if (const char* text = env ? env(name.c_str()) : nullptr; text && *text) {
    const auto value = ParseBool(text);
    if (!value) {
      return Error(name + " must be 1/0, true/false, yes/no or on/off");
    }
    out = *value;
  }
  return {};
}

Roe<void> ReadServiceString(const std::string& service, const Object* section, const SettingsEnv& env,
                            const std::string& key, std::string& out) {
  if (section && section->entries().contains(key)) {
    const auto value = section->getString(key);
    if (!value) {
      return Error(ConfigName(service, key) + " must be text");
    }
    out = *value;
  }
  const std::string name = EnvName(service, key);
  if (const char* text = env ? env(name.c_str()) : nullptr; text && *text) {
    out = Trim(text);
  }
  return {};
}

Roe<void> ReadServiceInt(const std::string& service, const Object* section, const SettingsEnv& env,
                         const std::string& key, const int64_t min, const int64_t max, int64_t& out) {
  const std::string bounds = " (" + std::to_string(min) + " to " + std::to_string(max) + ")";
  if (section && section->entries().contains(key)) {
    const auto value = section->getIf<int64_t>(key);
    if (!value) {
      return Error(ConfigName(service, key) + " must be a whole number" + bounds);
    }
    out = *value;
  }
  const std::string name = EnvName(service, key);
  if (const char* text = env ? env(name.c_str()) : nullptr; text && *text) {
    const auto value = ParseInt(text);
    if (!value) {
      return Error(name + " must be a whole number" + bounds);
    }
    out = *value;
  }
  if (out < min || out > max) {
    return Error(ConfigName(service, key) + " is " + std::to_string(out) + ", outside" + bounds);
  }
  return {};
}

void UnknownServiceKeys(const Object* section, std::initializer_list<const char*> known,
                        std::vector<std::string>* unknown) {
  if (!section || !unknown) {
    return;
  }
  for (const auto& [key, value] : section->entries()) {
    (void)value;
    if (std::none_of(known.begin(), known.end(), [&key](const char* k) { return key == k; })) {
      unknown->push_back(key);
    }
  }
}

std::string DescribeBytes(const int64_t bytes) {
  if (bytes % (1024 * 1024) == 0) {
    return std::to_string(bytes / (1024 * 1024)) + " MiB";
  }
  if (bytes % 1024 == 0) {
    return std::to_string(bytes / 1024) + " KiB";
  }
  return std::to_string(bytes) + " bytes";
}

} // namespace pp::node::relay
