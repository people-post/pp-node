#include "app/NodeReset.h"

#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace pp::node {

namespace {

namespace fs = std::filesystem;

std::string ResetValue() {
  const char* value = std::getenv(kResetEnv);
  return value != nullptr ? std::string(value) : std::string();
}

std::string ReadRecord(const fs::path& record) {
  std::ifstream in(record);
  std::string value;
  std::getline(in, value);
  return value;
}

std::string UtcStamp() {
  const std::time_t now = std::time(nullptr);
  std::tm utc{};
#ifdef _WIN32
  gmtime_s(&utc, &now);
#else
  gmtime_r(&now, &utc);
#endif
  char text[32];
  std::strftime(text, sizeof text, "%Y%m%dT%H%M%SZ", &utc);
  return text;
}

/** Moves `from` to `to`: a rename, or a copy then a removal across file systems (the PIN's own volume). */
Roe<void> MoveEntry(const fs::path& from, const fs::path& to) {
  std::error_code ec;
  fs::rename(from, to, ec);
  if (!ec) {
    return {};
  }
  if (ec != std::errc::cross_device_link) {
    return Error("cannot move " + from.string() + " to " + to.string() + ": " + ec.message());
  }
  fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
  if (!ec) {
    fs::remove_all(from, ec);
  }
  if (ec) {
    return Error("cannot move " + from.string() + " to " + to.string() + ": " + ec.message());
  }
  return {};
}

} // namespace

std::string ResetFilePath(const std::string& data_dir) {
  if (const char* env = std::getenv(kResetFileEnv); env != nullptr && env[0] != '\0') {
    return env;
  }
  return (fs::path(data_dir) / kResetFileName).string();
}

std::optional<std::string> ResetAsked(const std::string& data_dir, const std::string& reset_file) {
  std::error_code ec;
  if (fs::exists(fs::symlink_status(reset_file, ec))) {
    return "the reset file " + reset_file;
  }
  const fs::path record = fs::path(data_dir) / kResetRecordFileName;
  const std::string value = ResetValue();
  if (value.empty()) {
    fs::remove(record, ec);
    return std::nullopt;
  }
  if (fs::exists(record, ec) && ReadRecord(record) == value) {
    return std::nullopt;
  }
  return std::string(kResetEnv) + "=" + value;
}

Roe<std::string> ResetNodeData(const std::string& data_dir, const std::string& kept_pin_path,
                               const std::string& reset_file, std::string_view keep) {
  std::error_code ec;
  if (fs::exists(fs::symlink_status(reset_file, ec)) && !fs::remove(reset_file, ec)) {
    return Error("cannot remove the reset file " + reset_file + (ec ? ": " + ec.message() : std::string()) +
                 "; nothing was reset");
  }

  const fs::path root(data_dir);
  fs::path aside = root / (std::string(kResetAsidePrefix) + UtcStamp());
  for (int n = 2; fs::exists(aside, ec); ++n) {
    aside = root / (std::string(kResetAsidePrefix) + UtcStamp() + "-" + std::to_string(n));
  }
  if (!fs::create_directories(aside, ec)) {
    return Error("cannot make " + aside.string() + (ec ? ": " + ec.message() : std::string()));
  }
  fs::permissions(aside, fs::perms::owner_all, fs::perm_options::replace, ec);

  for (const auto& entry : fs::directory_iterator(root, ec)) {
    const std::string name = entry.path().filename().string();
    if (name == keep || name == kResetRecordFileName || name.rfind(kResetAsidePrefix, 0) == 0) {
      continue;
    }
    if (auto moved = MoveEntry(entry.path(), aside / name); !moved) {
      return moved.error();
    }
  }
  if (ec) {
    return Error("cannot list " + data_dir + ": " + ec.message());
  }

  // The kept PIN in a place of its own goes with the data it opens.
  if (const fs::path pin(kept_pin_path); fs::exists(fs::symlink_status(pin, ec))) {
    if (auto moved = MoveEntry(pin, aside / pin.filename()); !moved) {
      return moved.error();
    }
  }

  if (const std::string value = ResetValue(); !value.empty()) {
    std::ofstream out(root / kResetRecordFileName, std::ios::trunc);
    out << value << "\n";
    if (!out) {
      return Error("reset done (" + aside.string() + ") but cannot record " + kResetEnv +
                   ": it resets again at the next start unless unset");
    }
  }
  return aside.string();
}

} // namespace pp::node
