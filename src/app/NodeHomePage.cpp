#include "app/NodeHomePage.h"
#include "app/NodeReach.h"

#include "common/Utilities.h"

#include <qrcodegen.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <map>
#include <utility>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>

namespace pp::node {

namespace {

std::string Lower(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

bool EndsWith(std::string_view text, std::string_view tail) {
  return text.size() >= tail.size() && text.substr(text.size() - tail.size()) == tail;
}

std::string Html(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    switch (c) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '"':
        out += "&quot;";
        break;
      case '\'':
        out += "&#39;";
        break;
      default:
        out += c;
    }
  }
  return out;
}

int HexDigit(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

/** An application/x-www-form-urlencoded body's fields (a repeated name: the last one). */
std::map<std::string, std::string> FormFields(std::string_view body) {
  std::map<std::string, std::string> fields;
  while (!body.empty()) {
    const size_t amp = body.find('&');
    const std::string_view pair = body.substr(0, amp);
    body = amp == std::string_view::npos ? std::string_view{} : body.substr(amp + 1);
    const size_t eq = pair.find('=');
    const auto decode = [](std::string_view in) {
      std::string out;
      for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '+') {
          out += ' ';
        } else if (in[i] == '%' && i + 2 < in.size() && HexDigit(in[i + 1]) >= 0 && HexDigit(in[i + 2]) >= 0) {
          out += static_cast<char>(HexDigit(in[i + 1]) * 16 + HexDigit(in[i + 2]));
          i += 2;
        } else {
          out += in[i];
        }
      }
      return out;
    };
    fields[decode(pair.substr(0, eq))] = eq == std::string_view::npos ? std::string() : decode(pair.substr(eq + 1));
  }
  return fields;
}

bool AllDigits(std::string_view text) {
  return std::all_of(text.begin(), text.end(), [](unsigned char c) { return c >= '0' && c <= '9'; });
}

bool PrivateIpv4(const unsigned char* a) {
  return a[0] == 10 || a[0] == 127 || (a[0] == 172 && (a[1] & 0xf0) == 16) || (a[0] == 192 && a[1] == 168) ||
         (a[0] == 169 && a[1] == 254);
}

StatusHttpResponse HtmlResponse(int status, const std::string& title, const std::string& body,
                                const std::string& head_extra = {}) {
  StatusHttpResponse response;
  response.status_code = status;
  response.content_type = "text/html; charset=utf-8";
  response.body =
      "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
      "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">" +
      head_extra + "<title>" + Html(title) +
      "</title><style>body{font-family:system-ui,sans-serif;max-width:34rem;margin:2rem auto;"
      "padding:0 1rem;line-height:1.45}label{display:block;margin-top:1rem}input{font-size:1.2rem;"
      "width:100%;box-sizing:border-box;padding:.4rem}button{margin-top:1.2rem;font-size:1.1rem;"
      "padding:.5rem 1.2rem}.error{color:#a00}code{word-break:break-all}</style></head><body><h1>" +
      Html(title) + "</h1>" + body + "</body></html>";
  return response;
}

StatusHttpResponse PlainRefusal(int status, const std::string& text) {
  StatusHttpResponse response;
  response.status_code = status;
  response.content_type = "text/plain; charset=utf-8";
  response.body = text + "\n";
  return response;
}

/** What the place of the PIN means for a copy of the data folder (HN004's detail), as one paragraph. */
std::string PinPlaceParagraph(const KeptPinPlace& place) {
  if (place.path.empty()) {
    return "<p>This node was given its PIN by its settings; it does not keep it itself.</p>";
  }
  if (place.inside_data_dir) {
    return "<p>The node keeps the PIN so that it starts again by itself after a power cut. It keeps it in its data "
           "folder (<code>" +
           Html(place.path) +
           "</code>), so a copy of that folder includes the PIN: here the PIN does <strong>not</strong> protect a "
           "copy of the data folder. Give the PIN its own place (<code>PP_NODE_PIN_FILE</code>) to change that.</p>";
  }
  return "<p>The node keeps the PIN so that it starts again by itself after a power cut. It keeps it apart from its "
         "data folder (<code>" +
         Html(place.path) +
         "</code>), readable only by the node's service, so a copy of the data folder (a backup, a removed card) "
         "holds no PIN. The PIN protects such a copy; it does not protect a running node from someone at it.</p>";
}

} // namespace

NodeHomePage::NodeHomePage(std::string token, Clock clock, bool private_only)
    : token_(token.empty() ? pp::util::GenerateUuid() : std::move(token)),
      clock_(std::move(clock)),
      private_only_(private_only) {
  if (!clock_) {
    clock_ = [] { return std::chrono::steady_clock::now(); };
  }
}

bool NodeHomePage::IsPrivateClient(std::string_view address) {
  const std::string text(address);
  unsigned char a[16];
  if (inet_pton(AF_INET, text.c_str(), a) == 1) {
    return PrivateIpv4(a);
  }
  if (inet_pton(AF_INET6, text.c_str(), a) != 1) {
    return false;
  }
  static constexpr unsigned char kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
  if (std::memcmp(a, kMapped, sizeof kMapped) == 0) {
    return PrivateIpv4(a + 12);
  }
  static constexpr unsigned char kLoopback[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
  return std::memcmp(a, kLoopback, sizeof kLoopback) == 0 || (a[0] & 0xfe) == 0xfc ||
         (a[0] == 0xfe && (a[1] & 0xc0) == 0x80);
}

bool NodeHomePage::IsHomeHost(std::string_view host) {
  if (host.empty()) {
    return false;
  }
  if (host.front() == '[') {
    const size_t close = host.find(']');
    if (close == std::string_view::npos) {
      return false;
    }
    unsigned char a[16];
    return inet_pton(AF_INET6, std::string(host.substr(1, close - 1)).c_str(), a) == 1;
  }
  if (const size_t colon = host.rfind(':'); colon != std::string_view::npos) {
    host = host.substr(0, colon);
  }
  const std::string name = Lower(host);
  if (name.empty() || name.size() > 253) {
    return false;
  }
  for (const char c : name) {
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '.') {
      return false;
    }
  }
  unsigned char a[4];
  if (inet_pton(AF_INET, name.c_str(), a) == 1) {
    return true;
  }
  return name.find('.') == std::string::npos || EndsWith(name, ".local") || EndsWith(name, ".lan") ||
         EndsWith(name, ".home.arpa");
}

std::optional<StatusHttpResponse> NodeHomePage::Handle(const StatusHttpRequest& request) {
  const bool page = request.path == "/" || request.path == "/setup";
  if (!page && !private_only_) {
    return std::nullopt;
  }
  bool bridged = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    bridged = bridge_suspected_;
  }
  if (!IsPrivateClient(request.remote_addr) || (bridged && IsContainerDefaultAddress(request.remote_addr))) {
    return PlainRefusal(403, bridged ? "This node answers only on its home network, and seems to be on a container's "
                                       "bridge network, where every client looks local: give its container the "
                                       "host's network."
                                     : "This node answers only on its home network.");
  }
  if (!page) {
    return std::nullopt;
  }
  if (!IsHomeHost(request.host)) {
    return PlainRefusal(403,
                        "This page answers only by the node's address (http://<its address>:18518/) or its "
                        "\".local\" name: open it that way instead of this name.");
  }
  if (request.method == "POST" && request.path == "/setup") {
    return Post(request);
  }
  if (request.method != "GET" && request.method != "HEAD") {
    return PlainRefusal(405, "Method not allowed.");
  }
  std::lock_guard<std::mutex> lock(mutex_);
  switch (state_) {
    case State::kAskNewPin:
    case State::kAskKnownPin:
      return PinForm(200, {});
    case State::kRunning: {
      const Reach reach = reach_ ? reach_() : Reach{};
      // On a bridge no router answers the container, and a forward to the host can't be verified from inside it; a
      // carrier or double NAT is not the bridge's doing.
      const std::string& reason = reach.facts.reason;
      const bool bridge_reason = reason.empty() || reason == "no_router_protocol" || reason == "forward_unverified";
      std::string body;
      const ReachWords words = ReachWordsFor(reach.facts);
      if (bridge_suspected_ && words.answer != "direct" && bridge_reason) {
        body +=
            "<p class=\"error\">This node seems to run in a container on a bridge network. There it can't see "
            "the home router or the home network, so it can't open a way in for itself. Give its container the "
            "host's network (Docker: <code>network_mode: host</code>).</p>";
      }
      // HN006: up first, then its reach, then in use and payment.
      const std::vector<OwnerStatusLine> status = owner_status_ ? owner_status_() : std::vector<OwnerStatusLine>{};
      const auto status_paragraph = [](const OwnerStatusLine& line) {
        return "<p><strong>" + Html(line.heading) + ":</strong> " + Html(line.text) + "</p>";
      };
      for (const OwnerStatusLine& line : status) {
        if (line.heading == "Up") {
          body += status_paragraph(line);
        }
      }
      body += "<p>Its PeerId: <code>" + Html(peer_id_) + "</code></p>";
      // HN008: one of three answers, why, and one thing to try.
      body += "<p><strong>" + Html(words.text) + "</strong>";
      if (!words.reason.empty()) {
        body += " " + Html(words.reason);
      }
      if (words.answer == "not_reachable") {
        body += " It still works for devices on this home network.";
      }
      body += "</p>";
      if (!words.to_try.empty()) {
        body += "<p>To try: " + Html(words.to_try) + "</p>";
      }
      if (!words.router.empty()) {
        body += "<p>" + Html(words.router) + "</p>";
      }
      // HN010: the node's kind under its reach, then in use and payment, then who it talks to.
      std::string talks_to;
      for (const OwnerStatusLine& line : status) {
        if (line.heading == "Kind") {
          body += "<p>" + Html(line.text) + "</p>";
        } else if (line.heading == "Talks to") {
          talks_to += "<li>" + Html(line.text) + "</li>";
        } else if (line.heading != "Up") {
          body += status_paragraph(line);
        }
      }
      if (!talks_to.empty()) {
        body += "<h2>Who this node talks to</h2><p>The last 24 hours.</p><ul>" + talks_to + "</ul>";
      }
      const std::optional<std::string> owner = owner_ ? owner_() : std::nullopt;
      if (owner && !owner->empty()) {
        body +=
            "<p>Claimed by <code>" + Html(ShortAccount(*owner)) +
            "</code>. Compare it with the account your app shows. Not yours? Reset the node (a file named "
            "<code>pp-node-reset</code> on the box, or <code>pp-node operator reset</code>) and claim it again.</p>";
      } else if (const std::optional<ClaimCodes> code = claim_code_ ? claim_code_() : std::nullopt) {
        const std::string qr = code->qr.empty() ? std::string() : QrSvg(code->qr);
        body += std::string("<h2>Make it yours</h2><p>") +
                (qr.empty() ? "Give this claim code to the app on your phone (add your own node, then paste it)."
                            : "Scan this with the app on your phone (add your own node), or copy the code below.") +
                " It works once, for 30 minutes; after that this page shows a new one. Whoever has the code first "
                "can claim the node, so keep it to yourself.</p>" +
                qr +
                "<textarea readonly rows=\"5\" style=\"width:100%;font-family:monospace\" "
                "onfocus=\"this.select()\">" +
                Html(code->text) + "</textarea>";
      }
      return HtmlResponse(200, "This node is running", body + PinPlaceParagraph(place_));
    }
    case State::kStarting:
      break;
  }
  return HtmlResponse(200, "This node is starting", "<p>This page shows it running in a moment.</p>",
                      "<meta http-equiv=\"refresh\" content=\"3\">");
}

StatusHttpResponse NodeHomePage::PinForm(int status, const std::string& error) const {
  const bool new_pin = state_ == State::kAskNewPin;
  std::string body;
  if (new_pin) {
    body += "<p>Choose a PIN for this node: at least " + std::to_string(kMinPinDigits) +
            " digits. The node locks its data with it.</p>";
  } else {
    body +=
        "<p>This node has its data but not its PIN: the file it kept the PIN in is missing. Enter the node's PIN "
        "once; the node keeps it again.</p>";
  }
  if (!error.empty()) {
    body += "<p class=\"error\" role=\"alert\">" + Html(error) + "</p>";
  }
  body += "<form method=\"post\" action=\"/setup\"><input type=\"hidden\" name=\"token\" value=\"" + Html(token_) +
          "\"><label>PIN<input name=\"pin\" type=\"password\" inputmode=\"numeric\" autocomplete=\"" +
          std::string(new_pin ? "new-password" : "current-password") + "\" minlength=\"" +
          std::to_string(kMinPinDigits) + "\" required autofocus></label>";
  if (new_pin) {
    body +=
        "<label>The same PIN again<input name=\"pin2\" type=\"password\" inputmode=\"numeric\" "
        "autocomplete=\"new-password\" minlength=\"" +
        std::to_string(kMinPinDigits) + "\" required></label>";
  }
  body += std::string("<button type=\"submit\">") + (new_pin ? "Set the PIN" : "Open the node") + "</button></form>";
  body += PinPlaceParagraph(place_);
  body +=
      "<p>This page is plain HTTP on the home network, so the PIN crosses that network unencrypted: set it from a "
      "device at home.</p>";
  return HtmlResponse(status, new_pin ? "Set up this node" : "Unlock this node", body);
}

bool NodeHomePage::TooManyTries() {
  const auto now = clock_();
  while (!wrong_tries_.empty() && now - wrong_tries_.front() >= std::chrono::minutes(1)) {
    wrong_tries_.pop_front();
  }
  return wrong_tries_.size() >= kTriesPerMinute;
}

StatusHttpResponse NodeHomePage::Post(const StatusHttpRequest& request) {
  // Only the page's own form: a page elsewhere can post here, but it cannot read the token (the Host check stops a
  // rebound name), and a browser that names the origin must name this one.
  if (!request.origin.empty() && request.origin != "http://" + request.host) {
    return PlainRefusal(403, "This form is accepted only from the node's own page.");
  }
  if (Lower(request.content_type).rfind("application/x-www-form-urlencoded", 0) != 0) {
    return PlainRefusal(415, "Send the page's form.");
  }
  auto fields = FormFields(request.body);
  if (fields["token"] != token_) {
    return PlainRefusal(403, "This form is accepted only from the node's own page: reload it.");
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (state_ != State::kAskNewPin && state_ != State::kAskKnownPin) {
    return HtmlResponse(409, "No PIN is asked for", "<p><a href=\"/\">Back to the node's page</a></p>");
  }
  const bool new_pin = state_ == State::kAskNewPin;
  const std::string& pin = fields["pin"];
  if (pin.size() < kMinPinDigits || pin.size() > kMaxPinDigits || !AllDigits(pin)) {
    return PinForm(400, "The PIN is " + std::to_string(kMinPinDigits) + " to " + std::to_string(kMaxPinDigits) +
                            " digits, nothing else.");
  }
  if (new_pin && fields["pin2"] != pin) {
    return PinForm(400, "The two PINs differ. Enter the same PIN twice.");
  }
  if (TooManyTries()) {
    return PinForm(429, "Too many wrong tries. Wait a minute, then try again.");
  }
  SecretText secret(pin);
  if (auto tried = try_pin_(secret); !tried) {
    wrong_tries_.push_back(clock_());
    return PinForm(new_pin ? 500 : 403, new_pin ? "The node could not set this PIN: " + tried.error().message
                                                : "That PIN does not open this node's data.");
  }
  accepted_ = std::move(secret);
  state_ = State::kStarting;
  changed_.notify_all();
  return HtmlResponse(200, "The PIN is set", "<p>The node is starting. This page shows it running in a moment.</p>",
                      "<meta http-equiv=\"refresh\" content=\"3;url=/\">");
}

Roe<SecretText> NodeHomePage::AskPin(bool new_pin, KeptPinPlace place, TryPinFn try_pin,
                                     const std::function<bool()>& stopped) {
  std::unique_lock<std::mutex> lock(mutex_);
  state_ = new_pin ? State::kAskNewPin : State::kAskKnownPin;
  place_ = std::move(place);
  try_pin_ = std::move(try_pin);
  accepted_.reset();
  while (!accepted_) {
    if (stopped && stopped()) {
      state_ = State::kStarting;
      try_pin_ = {};
      return Error("stopped before a PIN was set");
    }
    changed_.wait_for(lock, std::chrono::milliseconds(200));
  }
  try_pin_ = {};
  SecretText pin = std::move(*accepted_);
  accepted_.reset();
  return pin;
}

void NodeHomePage::SetRunning(std::string peer_id, KeptPinPlace place, std::function<Reach()> reach) {
  std::lock_guard<std::mutex> lock(mutex_);
  state_ = State::kRunning;
  peer_id_ = std::move(peer_id);
  place_ = std::move(place);
  reach_ = std::move(reach);
}

void NodeHomePage::SetClaim(ClaimFn code, TextFn owner) {
  std::lock_guard<std::mutex> lock(mutex_);
  claim_code_ = std::move(code);
  owner_ = std::move(owner);
}

void NodeHomePage::SetOwnerStatus(OwnerStatusFn lines) {
  std::lock_guard<std::mutex> lock(mutex_);
  owner_status_ = std::move(lines);
}

std::string NodeHomePage::QrSvg(const std::string& text) {
  std::optional<qrcodegen::QrCode> qr;
  try {
    qr = qrcodegen::QrCode::encodeText(text.c_str(), qrcodegen::QrCode::Ecc::LOW);
  } catch (const std::exception&) {
    return {}; // too long for a QR code
  }
  constexpr int kBorder = 4;
  const int size = qr->getSize();
  const std::string side = std::to_string(size + 2 * kBorder);
  std::string path;
  for (int y = 0; y < size; ++y) {
    for (int x = 0; x < size; ++x) {
      if (qr->getModule(x, y)) {
        path += "M" + std::to_string(x + kBorder) + "," + std::to_string(y + kBorder) + "h1v1h-1z";
      }
    }
  }
  return "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 " + side + " " + side +
         "\" width=\"288\" height=\"288\" shape-rendering=\"crispEdges\" role=\"img\" aria-label=\"The claim code "
         "as a QR code\"><rect width=\"100%\" height=\"100%\" fill=\"#fff\"/><path d=\"" +
         path + "\" fill=\"#000\"/></svg>";
}

std::string NodeHomePage::ShortAccount(const std::string& account_id) {
  constexpr std::string_view kPrefix = "account:";
  const std::string id = account_id.rfind(kPrefix, 0) == 0 ? account_id.substr(kPrefix.size()) : account_id;
  if (id.size() <= 14) {
    return std::string(kPrefix) + id;
  }
  return std::string(kPrefix) + id.substr(0, 6) + "\u2026" + id.substr(id.size() - 6);
}

void NodeHomePage::SetBridgeSuspected(bool suspected) {
  std::lock_guard<std::mutex> lock(mutex_);
  bridge_suspected_ = suspected;
}

bool NodeHomePage::IsContainerDefaultAddress(std::string_view address) {
  unsigned char a[4];
  if (inet_pton(AF_INET, std::string(address).c_str(), a) != 1) {
    return false;
  }
  return (a[0] == 172 && a[1] >= 17 && a[1] <= 31) || (a[0] == 10 && a[1] == 88) ||
         (a[0] == 10 && a[1] == 0 && a[2] == 2);
}

bool NodeHomePage::BridgeSuspected(bool in_container, const std::vector<std::string>& own_addresses) {
  return in_container && !own_addresses.empty() &&
         std::all_of(own_addresses.begin(), own_addresses.end(),
                     [](const std::string& address) { return IsContainerDefaultAddress(address); });
}

std::vector<std::string> NodeHomePage::OwnIpv4Addresses() {
  std::vector<std::string> out;
  ifaddrs* list = nullptr;
  if (::getifaddrs(&list) != 0) {
    return out;
  }
  for (const ifaddrs* it = list; it != nullptr; it = it->ifa_next) {
    if (it->ifa_addr == nullptr || it->ifa_addr->sa_family != AF_INET) {
      continue;
    }
    char text[INET_ADDRSTRLEN];
    const auto* in = reinterpret_cast<const sockaddr_in*>(it->ifa_addr);
    if (inet_ntop(AF_INET, &in->sin_addr, text, sizeof text) != nullptr && std::strncmp(text, "127.", 4) != 0) {
      out.emplace_back(text);
    }
  }
  ::freeifaddrs(list);
  return out;
}

bool NodeHomePage::InContainer() {
  std::error_code ec;
  return std::filesystem::exists("/.dockerenv", ec) || std::filesystem::exists("/run/.containerenv", ec);
}

} // namespace pp::node
