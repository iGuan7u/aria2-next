# BitTorrent throughput diagnostics

Capture a slow period with the same torrent, destination disk and normal
configuration:

```sh
build/default/aria2-next --log=/tmp/aria2-bt.log --log-level=debug \
  --console-log-level=notice /path/to/download.torrent
```

For an RPC-managed engine, add these logging arguments to its normal startup
command and reproduce through the client. Keep the log from before the speed
peak until at least 30 seconds after the drop. Debug logs include peer addresses,
torrent names and tracker messages; review them before sharing.

Debug mode emits snapshots approximately every two seconds while torrents run.
Peer snapshots are asynchronous and can arrive after their torrent snapshot.
No extra peer queries run when debug logging is disabled. Each snapshot includes
an aggregate of all peers and details for the five peers with the highest
connection download-rate peaks, so a formerly fast peer remains visible after
stalling. The peak and byte totals reset when that connection is recreated.
Connection events and errors include the task GID, native event name, endpoint
and transport. Disconnects also include the numeric error, its category,
operation and close reason. Compare event timestamps for the same GID and
endpoint to measure the observed gap until reconnection; this does not report
when libtorrent scheduled a retry, and a changed incoming port can prevent
matching the two connections. In this libtorrent version, an outgoing connection
event is emitted when the asynchronous connection attempt starts, before TCP
or BT handshake completion. Its `stage` is `outgoing_attempt`; incoming
association uses `incoming_associated`. Neither event establishes that payload
reception resumed.

Log timestamps reflect control-thread dispatch. `alert_delay_ms` measures the
time since libtorrent created the alert using libtorrent's clock. Large delays
mean the line's timestamp is not a good estimate of when the network event
occurred. Subtract the delay for an approximate event time; a cluster of log
lines alone does not establish simultaneous network failures. This delay does
not identify which thread or operation held up alert delivery.
Performance warnings appear at `info` level.

| Evidence | Interpretation |
| --- | --- |
| `payload_down_bytes` stops growing and both `payload_down_Bps` and `meter_down_Bps` fall | Actual payload reception has slowed; this is more than a display fluctuation. |
| `disk_blocked` / `peer.num_peers_down_disk` rises with pending writes | Local disk backpressure is stopping socket reads. Inspect disk throughput, free space and competing I/O. |
| `remote_choked` rises while `downloading` falls | Remote peers are withholding data. Compare upload limits, peer counts and connection events. A choke alone does not explain why a peer withheld data. |
| `snubbed` / `timed_out_requests` rises with outstanding requests | Peers are not delivering requested blocks promptly; inspect connection errors and TCP/uTP behavior. |
| `rate_limited` / `bandwidth_waiters` rises | Receive bandwidth quota is blocking peers. Compare per-task and overall limits. |
| Performance warning about the outstanding request limit | The request pipeline is capped (currently 500 blocks per peer). Compare `requests` and `target_requests`; high-latency, fast peers may need a deeper pipeline. |
| Few seeds, few interested peers or exhausted candidates | Swarm supply or file selection may constrain useful data. Check sequential mode and selected files. |
| `failed_bytes` grows | Downloaded pieces failed verification and must be fetched again. |
| `redundant_bytes` grows | Duplicate or otherwise unused payload is consuming bandwidth; some duplication is expected near completion. |
| `peer.connreset_peers` rises and a fast peer disconnects | The transport reported a reset. This does not identify who generated it. Compare endpoint events and the preceding peer snapshots. |
| TCP/uTP or RC4/handshake-only error counters grow differently | Compare failures with the corresponding connection counts and traffic; raw counts alone do not establish which mode is more reliable. |

`encryption_policy` is the requested policy; per-peer `encryption` is the
observed mode. `encryptedHandshake` means the handshake was encrypted but the
payload is plaintext; `rc4` means stream encryption. The current `required`
policy still permits handshake-only encryption. A peer still connecting or
handshaking may not yet show its final encryption mode. Aggregate encryption
counts include those connections as well. The session reset, timeout and error
counters are cumulative and can overlap; do not add them as independent events.

`BitTorrent settings` records the effective libtorrent encryption and reconnect
settings at startup and after session option changes. Encryption policy values
are `0` forced, `1` enabled and `2` disabled; allowed encryption levels are `1`
handshake-only, `2` RC4 stream and `3` both. `min_reconnect_time_s` is the base
backoff, not a promised reconnect delay: candidate selection also accounts for
failure count, connection limits and peer availability.

Client logs cannot establish ISP interference. A reset may originate from the
remote peer or an intermediate device; distinguishing injected resets generally
requires packet captures at both endpoints. A speed drop without disconnects
should first be compared with choke, request, bandwidth and disk wait fields.

Rates use bytes per second; limits use bytes per second with zero meaning
unlimited. `failed_bytes`, `redundant_bytes`, session payload byte counters and
`disk.disk_write_time` / `disk.disk_hash_time` are cumulative: compare successive
samples. Disk times are microseconds accumulated across jobs, not wall time or
individual write latency. Session counters include all torrents; peer and task
snapshots identify the affected torrent by GID. `timed_out_requests` is the
number of timed-out requests still queued, not a cumulative timeout count.

The configured disk queue ceiling is 64 MiB. A receiver at roughly 14 MB/s can
fill that budget in several seconds if writes cannot drain it. This is a reason
to inspect backpressure, not proof of a disk bottleneck; require corresponding
disk-blocked peers and pending-write evidence before changing disk settings.

After collecting a baseline, compare one variable at a time: the same torrent
on a different local disk, or `--bt-transport=tcp` versus `--bt-transport=utp`.
Keep the swarm and other limits as consistent as possible. Loopback transfer
validation verifies correctness but cannot reproduce Internet swarm behavior.
