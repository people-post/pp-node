# Third-party source dependencies

pp-node's vendored code (pp-browser projects/capability-repos CR012, CR027): committed here, never fetched at
configure time, every copy in the manifest [`UPSTREAM.json`](UPSTREAM.json) with its `path`, `version`, `license` and
upstream. Built from [`cmake/PpNodeDependencies.cmake`](../cmake/PpNodeDependencies.cmake).

| Directory | Upstream | License | Used by |
|-----------|----------|---------|---------|
| `sqlite/` | [SQLite amalgamation](https://www.sqlite.org/download.html) | Public domain | The relay's store (`capabilities/relay`): pp-node-plus only |

curl, zlib and googletest come with pp-cpp-core (its `third_party/`); libsodium, ML-KEM / ML-DSA and BoringSSL with
pp-cpp-crypto, each at the tag `cmake/PpPins.cmake` pins. SQLite came from pp-browser, whose history holds its earlier
versions; pp-browser keeps its own copy for its app's storage, and a build of both has one `sqlite3` target.
