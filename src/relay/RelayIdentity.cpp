#include "node/relay/RelayIdentity.h"

#include "node/relay/RelayOperator.h"

#include <fstream>
#include <iterator>
#include <sstream>

namespace pp::node::relay {
using namespace ::pp::core;

Roe<std::shared_ptr<const core::RelayCertificate>> ReadRelayCertificateText(const std::string& text,
                                                                            const std::string& local_peer_id,
                                                                            const int64_t now_ms,
                                                                            const std::string& what) {
  const RelayCertificateCheck check =
      ReceiveRelayCertificateB64(CertificateBase64FromFileText(text), RelayId{}, now_ms, kRelayCertificateVersion2);
  if (!check.accepted()) {
    return Error("relay certificate " + what + ": " + std::string(RelayCertificateVerdictName(check.verdict)) + ": " +
                 check.detail);
  }
  if (check.certificate->audience_peer_id != local_peer_id) {
    return Error("relay certificate " + what + " certifies " + check.certificate->audience_peer_id +
                 ", not this node (" + local_peer_id + "): it was made for another node's key");
  }
  if ((check.certificate->body.Bindings() & kRelayBindingAmp) == 0) {
    return Error("relay certificate " + what + " does not declare the Amp binding (a version 2 certificate does)");
  }
  return std::make_shared<const core::RelayCertificate>(*check.certificate);
}

Roe<std::shared_ptr<const core::RelayCertificate>> LoadRelayCertificate(const std::string& path,
                                                                        const std::string& local_peer_id,
                                                                        const int64_t now_ms) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return Error("relay certificate: cannot read " + path);
  }
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return ReadRelayCertificateText(text, local_peer_id, now_ms, path);
}

RelayAnswer RelayIdentityAnswer(const core::RelayCertificate* certificate) {
  if (!certificate) {
    return RelayRefusal("relay_identity_unavailable", "this relay has no certificate yet");
  }
  RelayAnswer answer;
  answer.body.set("schema_version", int64_t{2});
  answer.body.set("relay_id", certificate->relay_id.ToString());
  answer.body.set("certificate_b64", certificate->ToBase64());
  return answer;
}

} // namespace pp::node::relay
