#include "app/NodeStatus.h"
#include "app/NodeReach.h"

#include "common/ValueJson.h"

#include <string_view>
#include <utility>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;
namespace {

std::vector<Value> StringValues(const std::vector<std::string>& strings) {
  std::vector<Value> values;
  values.reserve(strings.size());
  for (const std::string& each : strings) {
    values.push_back(Value(each));
  }
  return values;
}

StatusHttpResponse ErrorJson(const int code, const std::string& error) {
  Object body;
  body.set("error", error);
  return StatusHttpJson(code, body);
}

} // namespace

Object NodeStatusObject(const NodeStatusSnapshot& snap) {
  Object reach;
  if (!snap.reachability_json.empty()) {
    if (auto parsed = TryParseObject(snap.reachability_json)) {
      reach = std::move(*parsed);
    }
  }
  reach.set("host_running", snap.host_running);
  { // HN008: the owner's words for the verdict beside the mesh's keys
    const ReachWords words = ReachWordsFor(ReachFactsFrom(reach));
    Object said;
    said.set("answer", words.answer);
    said.set("text", words.text);
    if (!words.reason.empty()) {
      said.set("reason", words.reason);
    }
    if (!words.to_try.empty()) {
      said.set("try", words.to_try);
    }
    if (!words.router.empty()) {
      said.set("router", words.router);
    }
    reach.set("reach", said);
  }
  if (!snap.edition.empty()) {
    reach.set("edition", snap.edition);
    reach.set("services", ArrayValue(StringValues(snap.services)));
    reach.set("dormant", ArrayValue(StringValues(snap.dormant)));
  }
  if (!snap.listen_multiaddr.empty()) {
    reach.set("listen", snap.listen_multiaddr);
  }
  if (!snap.listen_multiaddrs.empty()) {
    reach.set("listen_addrs", ArrayValue(StringValues(snap.listen_multiaddrs)));
  }
  if (!snap.peer_id.empty()) {
    reach.set("peer_id", snap.peer_id);
  }
  reach.set("circuit_relay", snap.circuit_relay);
  reach.set("media_relay", snap.media_relay);
  reach.set("dht", snap.dht);
  if (!snap.dht_json.empty()) {
    if (auto dht = TryParseObject(snap.dht_json)) {
      reach.set("dht_stats", *dht);
    }
  }
  if (snap.owner_status) {
    AddOwnerStatus(reach, *snap.owner_status);
  }
  return reach;
}

Object NodeHealthObject(const bool host_running) {
  Object body;
  body.set("ok", host_running);
  body.set("host_running", host_running);
  return body;
}

std::vector<StatusHttpRoute> NodeStatusRoutes(const NodeStatusActions& actions) {
  std::vector<StatusHttpRoute> routes;
  if (actions.dht_find) {
    routes.push_back(
        {"GET", "/dht/find", [find = actions.dht_find](const StatusHttpRequest& request) {
           constexpr std::string_view kPeerIdParam = "peer_id=";
           const std::string peer_id =
               request.query.rfind(kPeerIdParam, 0) == 0 ? request.query.substr(kPeerIdParam.size()) : std::string();
           constexpr std::string_view kBase58 = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";
           if (peer_id.empty() || peer_id.size() > 128 || peer_id.find_first_not_of(kBase58) != std::string::npos) {
             return ErrorJson(400, "peer_id must be a base58 PeerId");
           }
           Object body;
           body.set("started", find(peer_id));
           body.set("peer_id", peer_id);
           return StatusHttpJson(202, body);
         }});
  }
  if (actions.set_state) {
    // Core answers the guards first: a local client only (no Origin, a loopback Host), a JSON body.
    routes.push_back({"POST", "/control/state", [set_state = actions.set_state](const StatusHttpRequest& request) {
                        const auto parsed = TryParseObject(request.body);
                        const auto state = parsed ? parsed->getString("state") : std::nullopt;
                        if (!state || (*state != "active" && *state != "draining" && *state != "retiring")) {
                          return ErrorJson(400, "state must be active, draining or retiring");
                        }
                        if (!set_state(*state)) {
                          return ErrorJson(409, "state_change_refused");
                        }
                        Object body;
                        body.set("state", *state);
                        return StatusHttpJson(200, body);
                      }});
  }
  return routes;
}

} // namespace pp::node
