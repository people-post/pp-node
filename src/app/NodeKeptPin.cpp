#include "app/NodeKeptPin.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string_view>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace pp::node {

namespace {

std::string Errno(const std::string& what, const std::string& path, int error) {
  return what + " " + path + ": " + std::strerror(error);
}

/** Closes `fd` and returns the errno from before the close. */
int CloseKeepingErrno(int fd) {
  const int error = errno;
  ::close(fd);
  return error;
}

/** Writes all of `bytes` to `fd`. */
bool WriteAll(int fd, std::string_view bytes) {
  while (!bytes.empty()) {
    const ssize_t n = ::write(fd, bytes.data(), bytes.size());
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    bytes.remove_prefix(static_cast<size_t>(n));
  }
  return true;
}

} // namespace

std::string KeptPinPath(const std::string& data_dir) {
  if (const char* env = std::getenv(kKeptPinFileEnv); env != nullptr && env[0] != '\0') {
    return env;
  }
  return (std::filesystem::path(data_dir) / kKeptPinFileName).string();
}

Roe<std::optional<SecretText>> ReadKeptPin(const std::string& path) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) {
    if (errno == ENOENT) {
      return std::optional<SecretText>{};
    }
    return Error(Errno("cannot read the kept PIN", path, errno));
  }
  struct stat st{};
  if (::fstat(fd, &st) != 0) {
    return Error(Errno("cannot read the kept PIN", path, CloseKeepingErrno(fd)));
  }
  if (!S_ISREG(st.st_mode)) {
    ::close(fd);
    return Error("the kept PIN " + path + " is not a file");
  }
  if ((st.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
    ::close(fd);
    char mode[8];
    std::snprintf(mode, sizeof mode, "%04o", static_cast<unsigned>(st.st_mode & 07777));
    return Error("the kept PIN " + path + " can be read by others (mode " + mode +
                 "): not used; make it 0600 or set the PIN another way");
  }
  std::string text;
  char buffer[256];
  for (;;) {
    const ssize_t n = ::read(fd, buffer, sizeof buffer);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return Error(Errno("cannot read the kept PIN", path, CloseKeepingErrno(fd)));
    }
    if (n == 0) {
      break;
    }
    text.append(buffer, static_cast<size_t>(n));
    if (text.size() > 1024) {
      ::close(fd);
      return Error("the kept PIN " + path + " is too long to be a PIN");
    }
  }
  ::close(fd);
  // One line: a trailing newline (an editor's, or `echo`'s) is not part of the PIN.
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
    text.pop_back();
  }
  if (text.empty()) {
    return Error("the kept PIN " + path + " is empty");
  }
  SecretText pin(std::move(text));
  return std::optional<SecretText>(std::move(pin));
}

Roe<void> KeepPin(const std::string& path, const SecretText& pin) {
  if (pin.Reveal().empty()) {
    return Error("an empty PIN is not kept");
  }
  const std::filesystem::path target(path);
  if (target.has_parent_path()) {
    std::error_code ec;
    const bool made = std::filesystem::create_directories(target.parent_path(), ec);
    if (ec) {
      return Error("cannot make the kept PIN's folder " + target.parent_path().string() + ": " + ec.message());
    }
    if (made) {
      ::chmod(target.parent_path().c_str(), 0700);
    }
  }
  const std::string temp = path + ".new";
  ::unlink(temp.c_str());
  const int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) {
    return Error(Errno("cannot keep the PIN at", temp, errno));
  }
  const bool written = WriteAll(fd, pin.Reveal()) && ::fsync(fd) == 0;
  const int write_error = CloseKeepingErrno(fd);
  if (!written) {
    ::unlink(temp.c_str());
    return Error(Errno("cannot keep the PIN at", temp, write_error));
  }
  if (::rename(temp.c_str(), path.c_str()) != 0) {
    const int rename_error = errno;
    ::unlink(temp.c_str());
    return Error(Errno("cannot keep the PIN at", path, rename_error));
  }
  return {};
}

bool KeptPinInsideDataDir(const std::string& path, const std::string& data_dir) {
  std::error_code pin_error;
  std::error_code data_error;
  const std::filesystem::path pin = std::filesystem::weakly_canonical(path, pin_error);
  const std::filesystem::path data = std::filesystem::weakly_canonical(data_dir, data_error);
  if (pin_error || data_error) {
    return false;
  }
  auto pin_it = pin.begin();
  for (const auto& part : data) {
    if (part.empty()) {
      continue;
    }
    if (pin_it == pin.end() || *pin_it != part) {
      return false;
    }
    ++pin_it;
  }
  return pin_it != pin.end();
}

} // namespace pp::node
