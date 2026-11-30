#include "domain/relay/RelayIdentity.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <sstream>

namespace pbr::relay {

Roe<std::shared_ptr<const RelayCertificate>> LoadRelayCertificate(const std::string& path,
                                                                  const std::string& local_peer_id,
                                                                  const int64_t now_ms) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return Error("relay certificate: cannot read " + path);
  }
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  text.erase(std::remove_if(text.begin(), text.end(), [](unsigned char c) { return std::isspace(c); }), text.end());
  const RelayCertificateCheck check = ReceiveRelayCertificateB64(text, RelayId{}, now_ms, kRelayCertificateVersion2);
  if (!check.accepted()) {
    return Error("relay certificate " + path + ": " + std::string(RelayCertificateVerdictName(check.verdict)) + ": " +
                 check.detail);
  }
  if (check.certificate->audience_peer_id != local_peer_id) {
    return Error("relay certificate " + path + " certifies " + check.certificate->audience_peer_id +
                 ", not this node (" + local_peer_id + "): it was made for another node's key");
  }
  if ((check.certificate->body.Bindings() & kRelayBindingAmp) == 0) {
    return Error("relay certificate " + path + " does not declare the Amp binding (a version 2 certificate does)");
  }
  return std::make_shared<const RelayCertificate>(*check.certificate);
}

RelayAnswer RelayIdentityAnswer(const RelayCertificate* certificate) {
  if (!certificate) {
    return RelayRefusal("relay_identity_unavailable", "this relay has no certificate yet");
  }
  RelayAnswer answer;
  answer.body.set("schema_version", int64_t{2});
  answer.body.set("relay_id", certificate->relay_id.ToString());
  answer.body.set("certificate_b64", certificate->ToBase64());
  return answer;
}

} // namespace pbr::relay
