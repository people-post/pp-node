# Third-party notices: pp-node

pp-node carries no third-party code of its own. Nothing is vendored in this repository, and its build fetches no
third-party source.

What a pp-node binary links reaches it through the repositories it pins (`cmake/PpPins.cmake`). Each of those carries
its own `THIRD_PARTY_NOTICES.md`, and a pp-node package will ship them joined (pp-specs cpp-source-layout CS023).

## Used only to build or test (not shipped)

| Component | Version | From | Licence (SPDX) | Where |
|-----------|---------|------|----------------|-------|
| googletest | v1.14.0 | https://github.com/google/googletest | BSD-3-Clause | `cmake/consumers/library/CMakeLists.txt`: CI's consumer check stands in for a project with its own googletest |
| zlib | v1.3.1 | https://github.com/madler/zlib | Zlib | `cmake/consumers/library/CMakeLists.txt`: the same check's own zlib |

`scripts/check/check_third_party_notices.py` keeps this file in step: every third-party fetch and vendored folder has
a row with its version, and no row names one that is gone.
