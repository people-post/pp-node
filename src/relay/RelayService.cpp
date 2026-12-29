#include "node/relay/RelayService.h"

#include "relay/RelayClaim.h"
#include "relay/RelayIdentity.h"
#include "relay/RelayOperator.h"

#include "common/Utilities.h"
#include "common/ValueJson.h"
#include "core/net/RelayTransport.h"

#include <filesystem>
#include <chrono>
#include <utility>
#include <vector>

namespace pp::node::relay {
using namespace ::pp::core;

namespace {

/** A router mapping nobody verified yet (pp-cpp-mesh v14.6.0), to hand out as a hint; none otherwise. */
std::vector<std::string> MeshAddressHints(const mesh::MeshHost& mesh) {
  const auto reach = TryParseObject(mesh.ReachabilityOpsStatusJson());
  const std::string hint = reach ? reach->getString("unverified_mapping").value_or("") : std::string();
  return hint.empty() ? std::vector<std::string>{} : std::vector<std::string>{hint};
}

} // namespace

RelayAnswer OwnerMembersAnswer(const RelayRegistrations& registrations, const RelayPayments* payments,
                               const int64_t now_ms, const Object& body) {
  const std::string after = body.getString("after").value_or("");
  auto page = registrations.Members(after, kOwnerMembersPage + 1);
  if (!page) {
    return RelayError(500, page.error().message);
  }
  const bool more = page->size() > kOwnerMembersPage;
  if (more) {
    page->resize(kOwnerMembersPage);
  }
  std::vector<Value> rows;
  rows.reserve(page->size());
  for (const RelayRegistrations::Member& member : *page) {
    Object row;
    row.set("account_id", member.registration.account_id);
    row.set("standing", member.standing);
    if (!member.revoked_why.empty()) {
      row.set("revoked_why", member.revoked_why);
    }
    row.set("registered_at", member.registration.registered_at_ms);
    row.set("expires_at", member.registration.expires_at_ms);
    if (payments && member.standing != "owner") {
      if (auto payment = payments->StatusOf(member.registration.account_id)) {
        row.set("payment", std::move(*payment));
      }
    }
    rows.push_back(ObjectValue(std::move(row)));
  }
  RelayAnswer answer;
  answer.body.set("schema_version", int64_t{1});
  answer.body.set("checked_at", now_ms);
  answer.body.set("members", ArrayValue(std::move(rows)));
  if (more && !page->empty()) {
    answer.body.set("next_after", page->back().registration.account_id);
  }
  return answer;
}

RelayService::~RelayService() {
  Stop();
}

Roe<void> RelayService::Start(mesh::MeshHost& mesh, Options options) {
  if (started_) {
    return Error("relay already started");
  }
  if (!options.settings.enabled) {
    return {};
  }
  const std::string local_peer_id = mesh.LocalPeerId();
  if (!mesh.IsRunning() || local_peer_id.empty()) {
    return Error("relay: the mesh is not started");
  }
  // The certificate set, else the one `pp-node operator install` put in the role's folder (NR012).
  std::string certificate_path = options.settings.certificate;
  if (const std::string installed = (std::filesystem::path(options.work_dir) / kRelayCertificateFileName).string();
      certificate_path.empty() && std::filesystem::exists(installed)) {
    certificate_path = installed;
  }
  if (!certificate_path.empty()) {
    const int64_t now = options.clock ? options.clock() : util::NowUnixMs();
    auto certificate = LoadRelayCertificate(certificate_path, local_peer_id, now);
    if (!certificate) {
      return certificate.error();
    }
    certificate_ = std::move(certificate.value());
  }
  // No certificate yet: the node can be claimed (CLAIM.md), and relay_identity shows a claim's certificate at once,
  // before the restart that serves it (an app whose claim answer was lost asks it).
  if (!certificate_ && !options.transport_typed.empty()) {
    claim_ = std::make_shared<RelayClaim>(options.clock);
    AddClaimCalls(calls_, claim_,
                  RelayClaimContext{.work_dir = options.work_dir,
                                    .peer_id = local_peer_id,
                                    .transport_typed = options.transport_typed,
                                    .addrs =
                                        [&mesh]() {
                                          return ClaimLinkAddresses(mesh.AdvertisedListenMultiaddrs(),
                                                                    mesh.AdvertisedAddresses(), MeshAddressHints(mesh));
                                        },
                                    .relays = [&mesh]() { return mesh.AdvertisedRelays(); },
                                    .clock = options.clock});
  }
  calls_.Add("relay_identity", [certificate = certificate_, claim = claim_](const std::string&, const Object&) {
    if (!certificate && claim) {
      const auto claimed = claim->Certificate();
      return RelayIdentityAnswer(claimed.get());
    }
    return RelayIdentityAnswer(certificate.get());
  });
  owner_ = certificate_ ? RelayCertificateOwner(*certificate_) : std::nullopt;
  auto store = RegistrationStore::Open(options.work_dir, options.clock);
  if (!store) {
    return store.error();
  }
  RelayRegistrations::Options registration_options;
  audience_ = local_peer_id;
  registration_options.audience = audience_;
  registration_options.relay_id = certificate_ ? certificate_->relay_id.ToString() : std::string();
  registration_options.owner = owner_;
  registration_options.clock = options.clock;
  registration_options.certificate = certificate_;
  // A new owner keeps no member it didn't admit (NR008): since when this owner owns the relay, by the relay's clock.
  if (owner_) {
    auto since = RelayOwnerSince(options.work_dir, *owner_, options.clock ? options.clock() : util::NowUnixMs());
    if (!since) {
      return since.error();
    }
    registration_options.owner_since_ms = *since;
  }
  // The relay signs its owner's receipts with the signing key its certificate certifies (PROVIDER_RECEIPT.md § Who
  // signs); another key, or none, signs nothing.
  if (certificate_) {
    auto sign = RelayReceiptSigner(options.work_dir, *certificate_);
    if (!sign) {
      return sign.error();
    }
    signs_receipts_ = static_cast<bool>(*sign);
    registration_options.sign = std::move(*sign);
  }
  registration_store_ = std::shared_ptr<RegistrationStore>(std::move(*store));
  registrations_ = std::make_shared<RelayRegistrations>(registration_store_, std::move(registration_options));
  {
    const std::lock_guard<std::mutex> lock(held_mu_);
    held_.reset(); // another store's: read afresh
  }
  // Upkeep: challenges, registrations and receipt revokes past their time go every few minutes, not only at the next
  // start.
  upkeep_.Start(std::chrono::minutes(10), [store = registration_store_]() { (void)store->Expire(); });
  metrics_ = ScopedMetricsCollector(MetricsRegistry::Global(), [store = registration_store_](MetricsRegistry& r) {
    if (const auto count = store->CountRegistrations()) {
      r.Gauge("pp_relay_registrations", "Accounts registered at this relay").Set(static_cast<double>(*count));
    }
  });
  registrations_->AddCalls(calls_);
  limits_ = std::make_shared<RelayLimitsNow>(static_cast<uint64_t>(options.settings.grace_days) * 24 * 60 * 60);
  // The owner's offer (projects/relay-payment): only a relay that names its owner takes one.
  if (certificate_ && owner_) {
    auto payments = PaymentStore::Open(options.work_dir);
    if (!payments) {
      return payments.error();
    }
    payment_store_ = std::shared_ptr<PaymentStore>(std::move(*payments));
    // The watcher that credits quotes (idle, it reads nothing) and reads an offer's `pay_to`. Its ledgers are the node
    // app's (RP003).
    payment_watcher_ = std::make_shared<PaymentWatcher>(
        payment_store_, PaymentWatcher::Options{.ledger = options.payment_ledger, .clock = options.clock});
    offers_ = std::make_unique<RelayOffers>(
        payment_store_,
        RelayOffers::Options{.relay_id = certificate_->relay_id,
                             .owner = owner_,
                             // As the node holds it (RP002): from the claim, else the owner's registration here.
                             .owner_key = [work_dir = options.work_dir, owner = *owner_,
                                           registrations = registrations_.get()]() -> std::optional<std::string> {
                               if (auto kept = KeptRelayOwnerKey(work_dir, owner)) {
                                 return kept;
                               }
                               if (auto registered = registrations->Find(owner)) {
                                 return registered->public_key;
                               }
                               return std::nullopt;
                             },
                             .known_networks = options.payment_networks,
                             .check_pay_to = [watcher = payment_watcher_](
                                                 const PaymentTarget& target) { return watcher->CheckPayTo(target); },
                             .limits = limits_,
                             .clock = options.clock});
    offers_->AddCalls(calls_);
    payments_ = std::make_shared<RelayPayments>(
        payment_store_, payment_watcher_,
        RelayPayments::Options{
            .audience = audience_,
            .owner = owner_,
            .offer = [offers = offers_.get()]() { return offers->InForce(core::RelayOfferWho::Friends); },
            .check_payer = [registrations = registrations_.get()](
                               const std::string& account_id,
                               const Object& body) { return registrations->CheckPayer(account_id, body); },
            .revoked = [registrations = registrations_.get()](
                           const std::string& account_id) { return registrations->Revoked(account_id); },
            .quote_ms = options.settings.payment_quote_hours * 60 * 60 * 1000,
            .clock = options.clock,
            .random = {}});
    payments_->AddCalls(calls_);
    registrations_->SetPaidTime(payments_->PaidTime());
    payment_watcher_->Start();
    payment_metrics_ = ScopedMetricsCollector(
        MetricsRegistry::Global(), [store = payment_store_, watcher = payment_watcher_, offers = offers_.get(),
                                    networks = options.payment_networks, clock = options.clock](MetricsRegistry& r) {
          const int64_t now = clock ? clock() : 0;
          if (const auto counts = store->CountQuotes(now)) {
            const char* help = "Pay quotes this relay keeps, by state";
            r.Gauge("pp_relay_pay_quotes", help, {{"state", "pending"}}).Set(static_cast<double>(counts->pending));
            r.Gauge("pp_relay_pay_quotes", help, {{"state", "credited"}}).Set(static_cast<double>(counts->credited));
            r.Gauge("pp_relay_pay_quotes", help, {{"state", "ended"}}).Set(static_cast<double>(counts->ended));
          }
          if (const auto open = store->OpenTargets(now)) {
            r.Gauge("pp_relay_pay_open_accounts", "Ledger accounts with a reference open, the ones the relay reads")
                .Set(static_cast<double>(open->size()));
          }
          const auto offer = offers->InForce(core::RelayOfferWho::Friends);
          r.Gauge("pp_relay_offer_price_minor", "Price a month of the offer in force to friends (0: free)")
              .Set(offer ? static_cast<double>(offer->price_minor) : 0.0);
          for (const std::string& network : networks ? networks() : std::vector<std::string>{}) {
            r.Gauge("pp_relay_pay_network_available", "1 when the relay can read this ledger network to count payments",
                    {{"network", network}})
                .Set(watcher->Available(network).available ? 1.0 : 0.0);
            if (const auto held = watcher->Held(network)) {
              r.Gauge("pp_relay_pay_tip_age_seconds",
                      "Seconds since the slot of the newest ledger tip this relay verified started",
                      {{"network", network}})
                  .Set(static_cast<double>(held->tip_age_s.value_or(0)));
              r.Counter("pp_relay_pay_ledger_behind_total",
                        "Reads that skipped a ledger node 30 slots or more behind the newest verified tip",
                        {{"network", network}})
                  .Mirror(held->behind_total);
              r.Counter("pp_relay_pay_final_statement_refused_total",
                        "Statements of the final block the beacon's key signed that named another block than the "
                        "headers give",
                        {{"network", network}})
                  .Mirror(held->final_refused_total);
            }
          }
        });
  }
  // The owner reads who is registered (pp-specs OWNER_STATUS.md § `owner-members`).
  AddOwnerCall(std::string(relay_op::kOwnerMembers),
               [registrations = registrations_, payments = payments_, clock = options.clock](const Object& body) {
                 return OwnerMembersAnswer(*registrations, payments.get(), clock ? clock() : util::NowUnixMs(), body);
               });
  mesh_ = &mesh;
  options_ = std::move(options);
  started_ = true;
  return {};
}

void RelayService::AddOwnerCall(std::string op, std::function<RelayAnswer(const Object& body)> answer) {
  calls_.Add(op,
             [op, answer = std::move(answer), registrations = registrations_](const std::string&, const Object& body) {
               const auto check = registrations->CheckOwnerCall(op, body);
               if (!check.ok()) {
                 return check.refusal;
               }
               return answer(body);
             });
}

Roe<void> RelayService::Serve() {
  if (!started_ || endpoint_.Serving()) {
    return {};
  }
  if (!mesh_->IsRunning() || mesh_->LocalPeerId().empty()) {
    return Error("relay: the mesh is not started");
  }
  if (auto served = endpoint_.Start(*mesh_, calls_); !served) {
    return served;
  }
  advertised_ = mesh_->AdvertiseProtocols({core::kRpcRelayProtocolId});
  return {};
}

void RelayService::Stop() {
  advertised_.Release(); // withdrawn before the endpoint stops answering
  endpoint_.Stop();
  started_ = false;
  metrics_.Reset();
  payment_metrics_.Reset();
  upkeep_.Stop();
  signs_receipts_ = false;
  if (payment_watcher_) {
    payment_watcher_->Stop(); // before the mesh: its ledger reads use it
  }
  payments_.reset();
  payment_watcher_.reset();
  offers_.reset();
  limits_.reset();
  payment_store_.reset();
  registrations_.reset();
  registration_store_.reset();
  owner_.reset();
  audience_.clear();
  certificate_.reset();
  claim_.reset(); // a claim secret lives until the node stops
  calls_ = RelayCallRouter{};
  mesh_ = nullptr;
}

std::optional<std::string> RelayService::Failure() const {
  return std::nullopt;
}

RelayStanding RelayService::StandingOf(const std::string& account_id) const {
  if (!started_ || !registrations_) {
    return RelayStanding::kNotActive;
  }
  if (owner_ && *owner_ == account_id) {
    return RelayStanding::kActive;
  }
  // A revoked account (the owner's revoke, or admitted under the owner before, NR008) collects only: not active, so
  // what it keeps goes into its grace.
  if (!registrations_->Find(account_id) || registrations_->Revoked(account_id)) {
    return RelayStanding::kNotActive;
  }
  const auto paid_time = payments_ ? payments_->PaidTime()(account_id) : std::nullopt;
  if (!paid_time || !payment_store_) {
    return RelayStanding::kActive; // a free relay
  }
  const int64_t now =
      options_.clock
          ? options_.clock()
          : std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
                .count();
  if (const auto paid = payment_store_->PaidUntil(account_id); paid && *paid > now) {
    return RelayStanding::kActive;
  }
  if (const auto admitted = payment_store_->AdmittedUntil(account_id, now); admitted && *admitted > now) {
    return RelayStanding::kAdmitted;
  }
  // Registered on a priced relay without paid time: registered before the price, until its registration ends.
  return RelayStanding::kActive;
}

std::optional<int64_t> RelayService::CountRegistrations() const {
  if (!started_ || !registration_store_) {
    return std::nullopt;
  }
  auto count = registration_store_->CountRegistrations();
  return count ? std::optional<int64_t>(*count) : std::nullopt;
}

std::optional<std::vector<std::string>> RelayService::HeldDevicePeerIds() const {
  if (!started_ || !registrations_) {
    return std::vector<std::string>{};
  }
  const std::lock_guard<std::mutex> lock(held_mu_);
  if (!held_ || registrations_->Stale(*held_)) {
    auto read = registrations_->HeldDevices();
    if (!read) {
      return std::nullopt;
    }
    held_ = std::move(*read);
  }
  return held_->peer_ids;
}

std::optional<int64_t> RelayService::EndsAt() const {
  if (!started_ || !offers_) {
    return std::nullopt;
  }
  const auto notice = offers_->EndNotice();
  return notice ? std::optional<int64_t>(notice->ends_at) : std::nullopt;
}

std::optional<RelayService::PaymentView> RelayService::Payment() const {
  if (!started_ || !offers_ || !payment_watcher_) {
    return std::nullopt;
  }
  PaymentView view;
  if (const auto offer = offers_->InForce(core::RelayOfferWho::Friends)) {
    view.price_minor = offer->price_minor;
    view.currency = offer->currency;
    if (const auto pay_to = core::RelayOfferPayTo(*offer)) {
      view.network = pay_to->network_id;
    }
  }
  for (const std::string& network :
       options_.payment_networks ? options_.payment_networks() : std::vector<std::string>{}) {
    const PaymentWatcher::Availability available = payment_watcher_->Available(network);
    view.networks.push_back({network, available.available, available.reason});
  }
  return view;
}

std::optional<std::string> RelayService::ClaimCode(const core::RelayLinkForm form) {
  if (!started_ || !claim_ || !mesh_) {
    return std::nullopt;
  }
  return RelayClaimCode(
      *claim_, audience_,
      ClaimCodeAddresses(mesh_->AdvertisedListenMultiaddrs(), mesh_->AdvertisedAddresses(), MeshAddressHints(*mesh_)),
      mesh_->AdvertisedRelays(), form);
}

int64_t RelayService::ClaimCodeEnds() const {
  return claim_ ? claim_->SecretEnds() : 0;
}

bool RelayService::TakeClaimed() {
  return claim_ && claim_->TakeClaimed();
}

} // namespace pp::node::relay
