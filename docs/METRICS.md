# Node metrics

**Tier:** contract

What pp-node serves at `GET /metrics` on its status HTTP server (`--status-addr`, default `127.0.0.1:18518`; the `--status-token` bearer applies): the Prometheus text exposition format 0.0.4. Scrape it with Prometheus or an OpenTelemetry collector's Prometheus receiver. Scrape only, no push: the registry and its rendering are hand-rolled (pp-cpp-common `common/metrics/MetricsRegistry.*`), with no Prometheus or OpenTelemetry SDK in the node.

## Rules

- Names: `pp_<area>_<name>[_<unit>]`; counters end in `_total`; units are base units (`_seconds`, `_bytes`).
- Labels are low-cardinality and fixed per series. **Never** peer ids, account ids, addresses, call or session ids, or content: the same rule as the `Metrics` log channel (pp-cpp-common `common/Metrics.h`).
- Series without labels, and series whose label set is small and fixed (e.g. `direction`, `result`, `protocol`), exist from process start at 0 where their component runs. Series labelled per event (`pp_link_*` by `path` / `direction` / `reason` / `stage`, `pp_relay_calls_total` by `op`) appear with their first event: use `or vector(0)` / `absent()` in queries. Names are stable: renaming one is a contract change.

## Series

The node, its process and its mesh:

| Name | Type | Labels | Meaning |
|------|------|--------|---------|
| `pp_build_info` | gauge | `version`, `commit`, `tag` | Always 1. The build's version, commit and tag, as the `pp-node.build` log line says them; `tag` empty when it has none |
| `pp_node_capability` | gauge | `service` = `circuit_relay` \| `media_relay` \| `dht` | 1 while serving |
| `pp_node_role` | gauge | `role` = `desktop` \| `phone` \| `serving_node` | 1 for the role the mesh runs as: its link table and Amp's budgets (the mesh's role presets). pp-node runs as `serving_node`. Present while Amp runs |
| `pp_node_limit` | gauge | `limit` = `max_links` \| `max_pending_inbound` \| `per_source` \| `max_sources` \| `per_association` \| `opens` | The limits the mesh runs with: its role's preset with the operator's `mesh.limits` applied ([CONFIGURATION.md § deploy overlays](CONFIGURATION.md#pp-node-deploy-overlays)). The link table and its pending handshakes, and Amp's budgets: datagrams naming no association per source a second, sources counted a window, plain datagrams per association before keys, channel opens per peer a second. 0 = that budget off. Present while Amp runs |
| `pp_node_limit_seconds` | gauge | `limit` = `min_rekey_interval` \| `turn_budget` \| `unanswered_send_window` | The mesh's time limits, in seconds: a peer's rekeys answered at most this often; how long one turn of the io lane runs its posted work before it yields; how long a link's sends may go unanswered before Amp probes it. 0 = off. Present while Amp runs |
| `pp_process_start_time_seconds` | gauge | | Unix seconds |
| `pp_process_uptime_seconds` | gauge | | |
| `pp_process_cpu_seconds` | gauge | | User + system CPU, monotonic (use `rate()`); Linux |
| `pp_process_resident_memory_bytes` | gauge | | Linux |
| `pp_process_threads` | gauge | | Linux |
| `pp_process_open_fds` | gauge | | Linux |
| `pp_service_load` | gauge | `service` = `park` \| `relay` \| `media_relay` | This node's level per service, which clients act on: 1 open, 2 busy (new work goes elsewhere when it can), 3 full (new work is refused), 4 draining |
| `pp_service_pressure` | gauge | `service` | The worst pressure behind the level, 0 (idle) .. 1 (at capacity): reservations, bridges, hosted calls, the link table, the pump's busy share, kernel receive drops |
| `pp_reachability_status` | gauge | `status` = `unknown` \| `checking` \| `reachable` \| `outbound_only` \| `blocked` | 1 for the current verdict |
| `pp_reachability_signal` | gauge | `signal` = `dial_back_ok` \| `seed_dial_ok` \| `upnp_mapped` \| `public_ipv4` \| `global_ipv6` | 1 = true |
| `pp_local_network_sends_refused` | counter | | Sends to the local network refused while the local network is not allowed, since start (a node allows it; 0 there) |

Amp, links and channels:

| Name | Type | Labels | Meaning |
|------|------|--------|---------|
| `pp_amp_datagrams_total` | counter | `direction` = `sent` \| `received` | Amp UDP datagrams |
| `pp_amp_bytes_total` | counter | `direction` | Amp UDP datagram bytes |
| `pp_amp_datagrams_rejected_total` | counter | | Received datagrams no association took (bad HMAC / decode) |
| `pp_amp_budget_refusals_total` | counter | `reason` = `over_source` \| `over_association` \| `opens_refused` \| `rekeys_held` \| `rekey_acks_ignored` | What Amp's per-peer budgets turned away or held: datagrams naming no association over a source's budget, plain datagrams over an association's before its keys, channel opens over a peer's budget, rekeys answered no sooner than the budget allows, and their acks ignored. Present while Amp runs |
| `pp_amp_reliable_packets_total` | counter | `event` = `sent` \| `retransmitted` \| `lost` | `lost` = given up after the retry cap |
| `pp_amp_rtt_seconds` | histogram | | Round trips: acks of never-retransmitted reliable packets (buckets 0.005 … 2.5) |
| `pp_amp_traffic_frames_total` | counter | `class` = `control` \| `audio` \| `interactive` \| `live_video` \| `messages` \| `foreground_transfer` \| `background` \| `forwarded`; `event` = `sent` \| `waited` \| `refused` \| `deadline_dropped` | Amp frames by traffic class ([pp-specs traffic-classes](https://github.com/people-post/pp-specs/tree/main/programs/traffic-classes), TC012): handed to a link, of those waited in the send queue, refused by a full queue, dropped past their deadline |
| `pp_amp_traffic_bytes_total` | counter | `class` | Amp frame bytes handed to a link, by traffic class |
| `pp_amp_traffic_queue_delay_ms` | gauge | `class`; `quantile` = `0.5` \| `0.95` | How long a class's frames waited to be sent, since start: the bound of the histogram bucket the quantile falls in (0, 1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 5000; 5001 past it) |
| `pp_amp_channels_open` | gauge | `protocol` = `directory` \| `dht` \| `reach` \| `punch` \| `circuit` \| `circuit_carrier` \| `rpc_chat` \| `rpc_history` \| `rpc_peer_announce` \| `rpc_broadcast` \| `blob` \| `realtime` \| `datagram_relay` \| `other` | Open channels across all links, as the io lane last counted them (a scrape interval old). A fixed label set: protocol ids outside the mesh's map count as `other` |
| `pp_link_active` | gauge | | Amp links in the link table |
| `pp_link_inbound_refused_busy` | gauge | | New inbound links refused before their handshake while the pump was saturated (its busy share at the full line, 0.95, until below 0.90), since start (use `rate()`) |
| `pp_io_busy_fraction` | gauge | | Share of the last second the Amp pump thread spent working rather than waiting, 0..1; 1 = it never catches up |
| `pp_udp_receive_drops` | gauge | | Datagrams the kernel dropped on the node's Amp socket for want of receive buffer, since start (use `rate()`); Linux |
| `pp_udp_receive_buffer_bytes` | gauge | | The socket's receive buffer as granted (the host's `net.core.rmem_max` caps the 8 MiB asked; [BUILD.md](BUILD.md#build), UDP buffers) |
| `pp_link_connects_total` | counter | `path` = `direct` \| `punched` \| `carrier`; `direction` = `outbound` \| `inbound` | Links that connected |
| `pp_link_drops_total` | counter | `reason` (the drop reasons of [pp-cpp-mesh ERRORS.md](https://github.com/people-post/pp-cpp-mesh/blob/main/docs/ERRORS.md), e.g. `connection-dead`, `handshake-timeout`); `stage` = `connected` \| `attempt` | `attempt` = never connected (a failed dial) |
| `pp_link_dial_failures_total` | counter | `reason` (the same drop reasons) | Dials that missed every candidate address |
| `pp_link_path_changes_total` | counter | | Remote endpoint migrations |
| `pp_punch_attempts_total` | counter | `kind` = `cold` \| `upgrade` \| `signaling`; `result` = `ok` \| `failed` | Punches this node started |
| `pp_punch_served_total` | counter | `role` = `introducer` \| `target` \| `target_declined` | Punch requests served; `target_declined`: an initiator the node's address-disclosure audience does not allow |
| `pp_dht_records` | gauge | | Records cached |
| `pp_dht_inbound_requests_total` | counter | `op` = `find_peer` \| `store` | Served |
| `pp_dht_inbound_rate_limited_total` | counter | | Refused by the per-peer limit |
| `pp_dht_store_rejected_total` | counter | | |
| `pp_dht_lookups_total` | counter | | `find_peer` lookups issued |

The circuit relay (present while it serves):

| Name | Type | Labels | Meaning |
|------|------|--------|---------|
| `pp_circuit_relay_requests_total` | counter | `op` = `bridge` \| `reserve`; `result` = `accepted` \| `refused_admission` \| `refused_standby_full` (bridge) / `accepted` \| `refused` (reserve) | |
| `pp_circuit_relay_tunnels_total` | counter | `result` = `bridged` \| `failed` | Tunnels that ended setup |
| `pp_circuit_relay_bridge_failures_total` | counter | `reason` = `target_not_reserved` \| `target_unreachable` \| `busy` \| `refused` \| `not_ready` \| `bad_request` \| `generic` | Admitted bridges (`requests_total{op=bridge,result=accepted}`) that then failed, by the refusal the dialer heard; `target_not_reserved` is the "not registered" a callee not parked on this relay causes |
| `pp_circuit_relay_setup_seconds` | histogram | | Request → bridged (buckets 0.05 … 10) |
| `pp_circuit_relay_tunnels` | gauge | `state` = `bridged` \| `setup` | Open now |
| `pp_circuit_relay_reservations` | gauge | | Answerers parked here |
| `pp_circuit_relay_bytes_total` | counter | | Bytes spliced through bridges, both directions |
| `pp_circuit_parked_relays` | gauge | | Relays holding a reservation for this node (its own parking as a client) |

The media relay:

| Name | Type | Labels | Meaning |
|------|------|--------|---------|
| `pp_media_relay_sessions` | gauge | | Hosted sessions with participants |
| `pp_media_relay_participants` | gauge | | Across those sessions |
| `pp_media_relay_frames_total` | counter | `direction` = `received` \| `forwarded` | Data frames (forwarded counts each recipient) |
| `pp_media_relay_bytes_total` | counter | `direction` | Data frame bytes |
| `pp_media_relay_lane_frames_total` | counter | `lane` = `data` | Frames that came on a participant's data lane |
| `pp_media_relay_dropped_frames_total` | counter | `reason` = `stale` \| `not_carried` \| `not_attached` \| `no_lane` \| `control_channel` \| `congested` | Stale latest-lossy frames; a channel not agreed for the sender (video of another level, or a reserved kind); a lane frame from a peer not attached; a member whose data lane is not open; media sent on a control channel ([MEDIA_CHANNELS § Channel type](https://github.com/people-post/pp-specs/blob/main/contracts/media/MEDIA_CHANNELS.md#channel-type-relay-qos)); video above the lowest level a congested subscriber asked for (TC008) |
| `pp_media_relay_data_repairs_total` | counter | `result` = `answered` \| `asked` \| `missed` | Data-track repairs (TC009), by sequence number: answered from the relay's window, asked of the publisher, or neither (no publisher) |
| `pp_media_relay_quotes_total` | counter | `result` = `issued` \| `refused_admission` \| `refused_video_level` \| `refused_busy` | |
| `pp_media_relay_attaches_total` | counter | `result` = `ok` \| `refused` | |

The relay role and its services (pp-node-plus, [services/relay.md](services/relay.md), [services/mailbox.md](services/mailbox.md), [services/store.md](services/store.md)):

| Name | Type | Labels | Meaning |
|------|------|--------|---------|
| `pp_relay_calls_total` | counter | `op` (a call this relay serves, else `unknown`); `outcome` = `ok` \| `refused` | Relay protocol calls answered |
| `pp_relay_registrations` | gauge | | Accounts registered at this relay |
| `pp_relay_offer_price_minor` | gauge | | Price a month of the offer in force to friends, in `pp_credit` minor units; 0 free (a relay with an owner) |
| `pp_relay_pay_quotes` | gauge | `state` = `pending` \| `credited` \| `ended` | Quotes for payment the relay keeps (each up to 7 days past its end) |
| `pp_relay_pay_open_accounts` | gauge | | Ledger accounts with a reference open: the ones the relay reads |
| `pp_relay_pay_network_available` | gauge | `network` | 1 when the relay can read that ledger network to count payments; 0 with no card, after 3 failed reads, with a stale tip, or while stopped |
| `pp_relay_pay_tip_age_seconds` | gauge | `network` | Seconds since the slot of the newest ledger tip the relay verified started; past the heartbeat plus 10 minutes the network is unavailable |
| `pp_relay_pay_ledger_behind_total` | counter | `network` | Reads that skipped a ledger node 30 slots or more behind the newest verified tip |
| `pp_relay_pay_final_statement_refused_total` | counter | `network` | The beacon's signed statements of the final block (pp-ledger FN010) that named another block than the headers the relay checked; each refused, the headers' block taken, and logged as a fault of the beacon's key. Any rise is for whoever holds that key |
| `pp_mailbox_records` | gauge | | Records waiting in the mailbox, every account's |
| `pp_mailbox_bytes` | gauge | | Their bytes (the node's budget is `node.mailbox.max_total_bytes`) |
| `pp_mailbox_accounts` | gauge | | Accounts with mail waiting |
| `pp_mailbox_watches` | gauge | | Watches open (devices told of new mail at once) |
| `pp_store_blobs` | gauge | `state` = `pending` \| `complete` \| `damaged` | Blobs the store keeps, by state |
| `pp_store_withheld` | gauge | | Blobs the operator withholds (the mark outlives their bytes) |
| `pp_store_bytes` | gauge | | Bytes of every blob, each counted once (the budget is `node.store.max_total_bytes`) |
| `pp_store_full` | gauge | | 1 when nothing new fits: past the budget, or the disk at its reserve |
| `pp_store_holds` | gauge | `kind` = `expiring` \| `until_released` | Holds, with an end or until released |
| `pp_store_holds_public` | gauge | | Holds anyone may read (`read: anyone`) |
| `pp_store_damaged_chunks` | gauge | | Chunks found damaged, waiting for a holder's app to send them again |
| `pp_store_reports` | gauge | | Reports of public blobs waiting for the operator |
| `pp_store_read_bytes_today` | gauge | `reader` = `accounts` \| `strangers` | Bytes read today (UTC); `accounts` counts the owner too |
| `pp_store_transfers` | gauge | | Puts and gets open now |
| `pp_store_scrub_cycle_started_seconds` | gauge | | Unix seconds the scrubber's last cycle began; 0 none |
| `pp_store_scrub_cycle_done_seconds` | gauge | | Unix seconds the scrubber last read every blob back; 0 not yet |
| `pp_store_scrub_bytes_read_total` | counter | | Bytes the scrubber read back |
| `pp_store_scrub_chunks_lost_total` | counter | | Chunks the scrubber found no longer matching their hash |
| `pp_store_scrub_trees_rebuilt_total` | counter | | Trees the scrubber rebuilt from their bytes |

The directory heartbeat (present only while it runs: [CONFIGURATION.md](CONFIGURATION.md), mesh heartbeat):

| Name | Type | Labels | Meaning |
|------|------|--------|---------|
| `pp_node_heartbeat_total` | counter | `result` = `ok` \| `auth` \| `stale` \| `not_registered` \| `unknown_peer` \| `rejected` \| `http_error` \| `network` | Heartbeats sent, by reply (`http_error` = 429 / 5xx / sign failure) |
| `pp_node_heartbeat_last_success_timestamp_seconds` | gauge | | Unix seconds of the last accepted heartbeat; absent until the first |
| `pp_node_heartbeat_state` | gauge | `state` = `active` \| `draining` \| `retiring` | 1 for the state being reported |
| `pp_node_heartbeat_clock_skew_seconds` | gauge | | Server time minus local time at the last reply that carried `server_time` (200, and 401 when present) |

Code: pp-cpp-common `common/metrics/MetricsRegistry.*` (the registry and its rendering); `src/app/NodeMetrics.*` (the node's own series, from the mesh's operator snapshot, and which collectors run); pp-cpp-core `core/product/status/ProcessMetrics.*` (the process and build series); pp-cpp-mesh `mesh/host/MeshOperatorMetrics.*` (the mesh's reachability, Amp, channel, relay and DHT series, written at each scrape: `MeshHost::CollectOperatorMetrics`, with the node's service protocols as channel labels); the relay's, the mailbox's and the store's own collectors (`src/relay/`, `src/mailbox/`, `src/store/`). The mesh records into the registry its `MeshHost` is given; pp-node gives it the process registry (`MetricsRegistry::Global()`), the one `/metrics` renders.

The Grafana dashboard on these series, and the collector labels it expects: [`packaging/pp-node/monitoring/`](../packaging/pp-node/monitoring/README.md). Keep it in step when a series is added or renamed.
