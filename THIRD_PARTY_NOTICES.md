# Third-party notices: pp-node

pp-node ships no third-party code of its own: nothing is vendored in this repository, and its build fetches no
third-party source. What a pp-node binary links reaches it through the repositories it pins (`cmake/PpPins.cmake`),
each with its own `THIRD_PARTY_NOTICES.md`; a pp-node package ships them joined (pp-specs cpp-source-layout CS023).

The components are listed in `UPSTREAM.json`; `scripts/check/check_third_party_notices.py` (pp-cpp-common's, copied
unchanged) keeps this file in step with it and with the build.

## Build and test only

### GoogleTest

- **Version:** 1.14.0 (tag `v1.14.0`)
- **Source:** https://github.com/google/googletest
- **Licence:** `BSD-3-Clause`
- **In this repository:** `cmake/consumers/library/CMakeLists.txt`
- **Changed by pp:** no

CI's consumer check fetches it, as a project with its own googletest that adds pp-node. It is never shipped.

### zlib

- **Version:** 1.3.1 (tag `v1.3.1`)
- **Source:** https://github.com/madler/zlib
- **Licence:** `Zlib`
- **In this repository:** `cmake/consumers/library/CMakeLists.txt`
- **Changed by pp:** no

The same consumer check's own zlib. It is never shipped.
