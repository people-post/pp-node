#include "node/store/BlobFiles.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <system_error>

#if defined(_WIN32)
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace pp::node::store {
using namespace ::pp::core;
namespace fs = std::filesystem;
namespace {

constexpr const char* kData = ".data";
constexpr const char* kLeaves = ".leaves";

void Restrict(const fs::path& path, const fs::perms perms) {
  std::error_code ec;
  fs::permissions(path, perms, fs::perm_options::replace, ec);
}

/** A file opened for this call, closed on every return. */
struct File {
  std::FILE* f = nullptr;
  ~File() {
    if (f) {
      std::fclose(f);
    }
  }
};

bool Seek(std::FILE* f, const uint64_t offset) {
#if defined(_WIN32)
  return _fseeki64(f, static_cast<__int64>(offset), SEEK_SET) == 0;
#else
  return fseeko(f, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
}

/** Flushes the stream and its data to the disk. */
bool Sync(std::FILE* f) {
  if (std::fflush(f) != 0) {
    return false;
  }
#if defined(_WIN32)
  return _commit(_fileno(f)) == 0;
#elif defined(__APPLE__)
  return fsync(fileno(f)) == 0;
#else
  return fdatasync(fileno(f)) == 0;
#endif
}

/** Syncs a folder, so a file made in it is there after a power cut (POSIX; Windows has no such call). */
void SyncDir(const fs::path& dir) {
#if !defined(_WIN32)
  const int fd = ::open(dir.c_str(), O_RDONLY);
  if (fd >= 0) {
    (void)::fsync(fd);
    ::close(fd);
  }
#else
  (void)dir;
#endif
}

/** Opens `path` to write at any place, making it (0600) when it isn't there. */
Roe<std::FILE*> OpenForWrite(const fs::path& path, bool* made) {
  std::FILE* f = std::fopen(path.string().c_str(), "r+b");
  *made = false;
  if (!f) {
    f = std::fopen(path.string().c_str(), "w+b");
    *made = f != nullptr;
    if (f) {
      Restrict(path, fs::perms::owner_read | fs::perms::owner_write);
    }
  }
  if (!f) {
    return Error("store: cannot open " + path.string() + " to write");
  }
  return f;
}

Roe<void> WriteAt(const fs::path& path, const uint64_t offset, const void* data, const size_t size, bool* made) {
  auto opened = OpenForWrite(path, made);
  if (!opened) {
    return opened.error();
  }
  File file{*opened};
  if (!Seek(file.f, offset) || std::fwrite(data, 1, size, file.f) != size || !Sync(file.f)) {
    return Error("store: cannot write " + path.string());
  }
  return {};
}

} // namespace

Roe<std::unique_ptr<BlobFiles>> BlobFiles::Open(const std::string& dir) {
  std::error_code ec;
  const bool made = !fs::exists(dir, ec);
  fs::create_directories(dir, ec);
  if (ec) {
    return Error("store: cannot create " + dir + ": " + ec.message());
  }
  if (made) {
    Restrict(dir, fs::perms::owner_all);
  }
  return std::unique_ptr<BlobFiles>(new BlobFiles(dir));
}

std::string BlobFiles::PathOf(const BlobId& id, const char* suffix) const {
  const std::string text = id.ToString().substr(kBlobIdPrefix.size());
  return (fs::path(dir_) / text.substr(0, 2) / (text + suffix)).string();
}

Roe<BlobChunkCheck> BlobFiles::PutChecked(const BlobId& id, const uint64_t byte_length, const uint64_t index,
                                          const std::span<const uint8_t> chunk, const std::span<const BlobHash> path) {
  const BlobChunkCheck check = CheckBlobChunk(id, byte_length, index, chunk, path);
  if (check != BlobChunkCheck::kOk) {
    return check;
  }
  if (auto written = WriteChunk(id, byte_length, index, chunk, BlobLeafHash(chunk)); !written) {
    return written.error();
  }
  return BlobChunkCheck::kOk;
}

void BlobFiles::Forget(const BlobId& id) {
  const std::lock_guard<std::mutex> lock(mu_);
  trees_.erase(id);
  tree_order_.erase(std::remove(tree_order_.begin(), tree_order_.end(), id), tree_order_.end());
}

Roe<std::shared_ptr<const std::vector<BlobHash>>> BlobFiles::LeavesOf(const BlobId& id, const uint64_t byte_length) {
  {
    const std::lock_guard<std::mutex> lock(mu_);
    if (const auto it = trees_.find(id); it != trees_.end()) {
      return it->second;
    }
  }
  auto read = ReadLeaves(id, byte_length);
  if (!read) {
    return read.error();
  }
  auto leaves = std::make_shared<const std::vector<BlobHash>>(std::move(*read));
  const std::lock_guard<std::mutex> lock(mu_);
  if (trees_.emplace(id, leaves).second) {
    tree_order_.push_back(id);
    if (tree_order_.size() > kCachedTrees) {
      trees_.erase(tree_order_.front());
      tree_order_.erase(tree_order_.begin());
    }
  }
  return leaves;
}

Roe<bool> BlobFiles::TreeMatches(const BlobId& id, const uint64_t byte_length) {
  {
    const std::lock_guard<std::mutex> lock(mu_);
    if (verified_.count(id) != 0) {
      return true;
    }
  }
  auto leaves = LeavesOf(id, byte_length);
  if (!leaves) {
    return leaves.error();
  }
  if (BlobId::OfRoot(byte_length, BlobRootOf(**leaves)) != id) {
    Forget(id);
    return false;
  }
  const std::lock_guard<std::mutex> lock(mu_);
  verified_.insert(id);
  return true;
}

Roe<bool> BlobFiles::RecheckTree(const BlobId& id, const uint64_t byte_length) {
  Forget(id);
  {
    const std::lock_guard<std::mutex> lock(mu_);
    verified_.erase(id);
  }
  return TreeMatches(id, byte_length);
}

Roe<void> BlobFiles::WriteLeaves(const BlobId& id, const uint64_t byte_length, const std::span<const BlobHash> leaves) {
  Forget(id);
  {
    const std::lock_guard<std::mutex> lock(mu_);
    verified_.erase(id);
  }
  if (leaves.size() != BlobChunkCount(byte_length)) {
    return Error("store: " + std::to_string(leaves.size()) + " leaves are not the tree of " + id.ToString());
  }
  std::vector<uint8_t> bytes;
  bytes.reserve(leaves.size() * sizeof(BlobHash));
  for (const BlobHash& leaf : leaves) {
    bytes.insert(bytes.end(), leaf.begin(), leaf.end());
  }
  bool made = false;
  return WriteAt(PathOf(id, kLeaves), 0, bytes.data(), bytes.size(), &made);
}

Roe<BlobFiles::ReadResult> BlobFiles::ReadProven(const BlobId& id, const uint64_t byte_length, const uint64_t index) {
  ReadResult result;
  auto matches = TreeMatches(id, byte_length);
  if (!matches) {
    return matches.error();
  }
  if (!*matches) {
    result.verdict = ReadVerdict::kTreeLost;
    return result;
  }
  auto leaves = LeavesOf(id, byte_length);
  if (!leaves) {
    return leaves.error();
  }
  auto bytes = ReadChunk(id, byte_length, index);
  if (!bytes) {
    return bytes.error();
  }
  if (index >= (*leaves)->size() || BlobLeafHash(*bytes) != (**leaves)[index]) {
    result.verdict = ReadVerdict::kChunkLost;
    return result;
  }
  result.chunk.bytes = std::move(*bytes);
  result.chunk.path = BlobAuditPath(**leaves, index);
  return result;
}

Roe<void> BlobFiles::WriteChunk(const BlobId& id, const uint64_t byte_length, const uint64_t index,
                                const std::span<const uint8_t> chunk, const BlobHash& leaf) {
  Forget(id);
  if (index >= BlobChunkCount(byte_length) || chunk.size() != BlobChunkSize(byte_length, index)) {
    return Error("store: chunk " + std::to_string(index) + " is not one of " + id.ToString());
  }
  const fs::path data = PathOf(id, kData);
  std::error_code ec;
  const fs::path folder = data.parent_path();
  if (!fs::exists(folder, ec)) {
    fs::create_directories(folder, ec);
    if (ec) {
      return Error("store: cannot create " + folder.string() + ": " + ec.message());
    }
    Restrict(folder, fs::perms::owner_all);
    SyncDir(dir_);
  }
  bool made_data = false;
  bool made_leaves = false;
  if (auto r = WriteAt(data, index * kBlobChunkBytes, chunk.data(), chunk.size(), &made_data); !r) {
    return r;
  }
  if (auto r = WriteAt(PathOf(id, kLeaves), index * leaf.size(), leaf.data(), leaf.size(), &made_leaves); !r) {
    return r;
  }
  if (made_data || made_leaves) {
    SyncDir(folder);
  }
  return {};
}

Roe<std::vector<uint8_t>> BlobFiles::ReadChunk(const BlobId& id, const uint64_t byte_length,
                                               const uint64_t index) const {
  const uint64_t size = BlobChunkSize(byte_length, index);
  if (size == 0 && index >= BlobChunkCount(byte_length)) {
    return Error("store: chunk " + std::to_string(index) + " is not one of " + id.ToString());
  }
  const std::string path = PathOf(id, kData);
  File file{std::fopen(path.c_str(), "rb")};
  if (!file.f) {
    return Error("store: cannot open " + path);
  }
  std::vector<uint8_t> bytes(size);
  if (!Seek(file.f, index * kBlobChunkBytes) || std::fread(bytes.data(), 1, size, file.f) != size) {
    return Error("store: cannot read chunk " + std::to_string(index) + " of " + id.ToString());
  }
  return bytes;
}

Roe<std::vector<BlobHash>> BlobFiles::ReadLeaves(const BlobId& id, const uint64_t byte_length) const {
  const uint64_t count = BlobChunkCount(byte_length);
  std::vector<BlobHash> leaves(count, BlobHash{});
  const std::string path = PathOf(id, kLeaves);
  File file{std::fopen(path.c_str(), "rb")};
  if (!file.f) {
    return leaves;
  }
  for (auto& leaf : leaves) {
    if (std::fread(leaf.data(), 1, leaf.size(), file.f) != leaf.size()) {
      break; // a file shorter than the tree: the chunks past it were never written
    }
  }
  return leaves;
}

Roe<void> BlobFiles::Remove(const BlobId& id) {
  Forget(id);
  {
    const std::lock_guard<std::mutex> lock(mu_);
    verified_.erase(id);
  }
  std::error_code ec;
  fs::remove(PathOf(id, kData), ec);
  if (ec) {
    return Error("store: cannot delete " + PathOf(id, kData) + ": " + ec.message());
  }
  fs::remove(PathOf(id, kLeaves), ec);
  if (ec) {
    return Error("store: cannot delete " + PathOf(id, kLeaves) + ": " + ec.message());
  }
  return {};
}

Roe<std::vector<BlobId>> BlobFiles::List() const {
  std::vector<BlobId> ids;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file()) {
      continue;
    }
    const fs::path& path = it->path();
    if (path.extension() != kData && path.extension() != kLeaves) {
      continue;
    }
    const auto id = BlobId::Parse(std::string(kBlobIdPrefix) + path.stem().string());
    if (id && (ids.empty() || ids.back() != *id)) {
      ids.push_back(*id);
    }
  }
  if (ec) {
    return Error("store: cannot list " + dir_ + ": " + ec.message());
  }
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  return ids;
}

std::optional<uint64_t> BlobFiles::FreeBytes() const {
  std::error_code ec;
  const fs::space_info space = fs::space(dir_, ec);
  if (ec) {
    return std::nullopt;
  }
  return static_cast<uint64_t>(space.available);
}

} // namespace pp::node::store
