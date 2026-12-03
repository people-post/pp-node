#pragma once

/**
 * pp-cpp-common's pp::common names (Object, Value, JSON) are not visible from pp::node by enclosing
 * lookup. Declaring them here makes them visible in pp::node and the service namespaces under it.
 * Names in pp itself (Roe, Error, Module), and mesh::, crypto::, core:: and ledger::, resolve on their own.
 */
#include "core/types/CommonNames.h"

namespace pp::node {

using ::pp::WireLenUtf8;

using ::pp::common::Array;
using ::pp::common::ArrayPtr;
using ::pp::common::asArray;
using ::pp::common::asNonNegInt;
using ::pp::common::asObject;
using ::pp::common::asString;
using ::pp::common::isArrayValue;
using ::pp::common::isBoolValue;
using ::pp::common::isNullValue;
using ::pp::common::isObjectValue;
using ::pp::common::isStringValue;
using ::pp::common::makeArray;
using ::pp::common::Null;
using ::pp::common::Object;
using ::pp::common::ObjectPtr;
using ::pp::common::Value;
using ::pp::common::valueEqual;

using ::pp::common::ArrayValue;
using ::pp::common::DeepMergeObject;
using ::pp::common::DumpJson;
using ::pp::common::ObjectArray;
using ::pp::common::ObjectBool;
using ::pp::common::ObjectChild;
using ::pp::common::ObjectInt64;
using ::pp::common::ObjectNonNegInt;
using ::pp::common::ObjectString;
using ::pp::common::ObjectValue;
using ::pp::common::ParseObject;
using ::pp::common::ParseValue;
using ::pp::common::TryParseObject;

namespace detail {
using ::pp::detail::AppendFrom;
} // namespace detail

namespace mesh = ::pp::mesh;
namespace logging = ::pp::logging;
namespace util = ::pp::util;
namespace civil_time = ::pp::civil_time;
namespace json_io = ::pp::common::io;

} // namespace pp::node
