/* Copyright (C) 2026 aria2-next contributors. GPL-2.0-or-later. */
#include "bt/BtTask.h"

#include "base/Log.h"
#include "bt/Session.h"

#include <libtorrent/alert_types.hpp>
#include <libtorrent/operations.hpp>
#include <libtorrent/peer_info.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/settings_pack.hpp>
#include <libtorrent/torrent_flags.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <vector>

namespace aria2::bt {

void Session::logSettings() const
{
  if (!log::enabled(log::Level::Debug)) {
    return;
  }
  const auto settings = session_->get_settings();
  log::debug("BitTorrent settings: in_enc_policy={} out_enc_policy={} "
             "allowed_enc_level={} prefer_rc4={} min_reconnect_time_s={} "
             "max_failcount={} connection_speed_per_s={} "
             "peer_connect_timeout_s={}",
             settings.get_int(lt::settings_pack::in_enc_policy),
             settings.get_int(lt::settings_pack::out_enc_policy),
             settings.get_int(lt::settings_pack::allowed_enc_level),
             settings.get_bool(lt::settings_pack::prefer_rc4),
             settings.get_int(lt::settings_pack::min_reconnect_time),
             settings.get_int(lt::settings_pack::max_failcount),
             settings.get_int(lt::settings_pack::connection_speed),
             settings.get_int(lt::settings_pack::peer_connect_timeout));
}

void Session::logAlert(lt::alert* alert) const
{
  if (!log::enabled(log::Level::Debug) ||
      !(alert->category() &
        (lt::alert_category::error | lt::alert_category::connect |
         lt::alert_category::peer))) {
    return;
  }
  auto* torrent = dynamic_cast<lt::torrent_alert*>(alert);
  const auto task = torrent ? taskFor(torrent->handle) : nullptr;
  const auto owner = task ? gidText(task->gid()) : std::string("session");
  // The log prefix is dispatch time. Alerts can accumulate while the control
  // thread is busy, so preserve their age before interpreting clustered logs.
  const auto delay = std::chrono::duration_cast<std::chrono::milliseconds>(
                         lt::clock_type::now() - alert->timestamp())
                         .count();
  // The native message includes endpoint and transport. Numeric errors and
  // their category remain comparable across localized OS error messages.
  if (auto* disconnected = lt::alert_cast<lt::peer_disconnected_alert>(alert)) {
    log::debug(
        "{}: BT event={} alert_delay_ms={} error_category={} error_value={} "
        "operation={} reason={} detail={}",
        owner, alert->what(), delay, disconnected->error.category().name(),
        disconnected->error.value(), lt::operation_name(disconnected->op),
        static_cast<int>(disconnected->reason), alert->message());
  }
  else if (auto* error = lt::alert_cast<lt::peer_error_alert>(alert)) {
    log::debug(
        "{}: BT event={} alert_delay_ms={} error_category={} error_value={} "
        "operation={} detail={}",
        owner, alert->what(), delay, error->error.category().name(),
        error->error.value(), lt::operation_name(error->op), alert->message());
  }
  else if (auto* connected = lt::alert_cast<lt::peer_connect_alert>(alert)) {
    // In this libtorrent version an outgoing alert is posted immediately
    // after async_connect(), before the socket or BT handshake completes.
    log::debug("{}: BT event={} alert_delay_ms={} stage={} detail={}", owner,
               alert->what(), delay,
               connected->direction == lt::peer_connect_alert::direction_t::out
                   ? "outgoing_attempt"
                   : "incoming_associated",
               alert->message());
  }
  else {
    log::debug("{}: BT event={} alert_delay_ms={} detail={}", owner,
               alert->what(), delay, alert->message());
  }
}

void BtTask::diagnose()
{
  if (phase_ != Phase::Running || !hasStatus_ ||
      !log::enabled(log::Level::Debug)) {
    return;
  }
  log::debug(
      "{}: BT snapshot info_hash={} state={} paused={} payload_down_Bps={} "
      "meter_down_Bps={} payload_up_Bps={} payload_down_bytes={} "
      "wanted_done_bytes={} peers={} seeds={} candidates={} "
      "bandwidth_waiters={} failed_bytes={} "
      "redundant_bytes={} down_limit={} up_limit={} max_peers={} sequential={} "
      "encryption_policy={} transport_policy={}",
      gidText(gid()), infoHash(), torrentState(),
      bool(status_.flags & lt::torrent_flags::paused),
      status_.download_payload_rate, downloadSpeed(),
      status_.upload_payload_rate, status_.total_payload_download,
      status_.total_wanted_done, status_.num_peers, status_.num_seeds,
      status_.connect_candidates, status_.down_bandwidth_queue,
      status_.total_failed_bytes, status_.total_redundant_bytes,
      options().integer("max-download-limit"),
      options().integer("max-upload-limit"), options().integer("bt-max-peers"),
      bool(status_.flags & lt::torrent_flags::sequential_download),
      options().get("bt-encryption"), options().get("bt-transport"));
  handle_.post_peer_info();
}

void BtTask::logPeers(const std::vector<lt::peer_info>& peers) const
{
  int interested = 0, choked = 0, snubbed = 0, disk = 0, limited = 0;
  int downloading = 0;
  int tcp = 0, utp = 0, rc4 = 0, handshake = 0, plain = 0, tls = 0;
  int64_t requests = 0, timedOut = 0, pendingDisk = 0, queueBytes = 0;
  std::vector<const lt::peer_info*> ranked;
  ranked.reserve(peers.size());
  for (const auto& peer : peers) {
    interested += bool(peer.flags & lt::peer_info::interesting);
    choked += bool(peer.flags & lt::peer_info::remote_choked);
    snubbed += bool(peer.flags & lt::peer_info::snubbed);
    disk += bool(peer.read_state & lt::peer_info::bw_disk);
    limited += bool(peer.read_state & lt::peer_info::bw_limit);
    downloading += peer.payload_down_speed > 0;
    const bool isUtp = bool(peer.flags & lt::peer_info::utp_socket);
    utp += isUtp;
    tcp += !isUtp;
    if (peer.flags & lt::peer_info::ssl_socket) {
      ++tls;
    }
    else if (peer.flags & lt::peer_info::rc4_encrypted) {
      ++rc4;
    }
    else if (peer.flags & lt::peer_info::plaintext_encrypted) {
      ++handshake;
    }
    else {
      ++plain;
    }
    requests += peer.download_queue_length;
    timedOut += peer.timed_out_requests;
    pendingDisk += peer.pending_disk_bytes;
    queueBytes += peer.queue_bytes;
    ranked.push_back(&peer);
  }
  log::debug("{}: BT peers count={} downloading={} interested={} "
             "remote_choked={} snubbed={} disk_blocked={} rate_limited={} "
             "requests={} timed_out_requests={} pending_disk_bytes={} "
             "requested_bytes={} tcp={} utp={} tls={} rc4={} "
             "encrypted_handshake={} plain={}",
             gidText(gid()), peers.size(), downloading, interested, choked,
             snubbed, disk, limited, requests, timedOut, pendingDisk,
             queueBytes, tcp, utp, tls, rc4, handshake, plain);

  // Keep formerly fast peers visible after a stall. These peaks reset on
  // reconnect; totals above still cover every peer in the snapshot.
  const auto count = std::min<size_t>(5, ranked.size());
  std::partial_sort(ranked.begin(), ranked.begin() + count, ranked.end(),
                    [](const auto* a, const auto* b) {
                      return a->download_rate_peak > b->download_rate_peak;
                    });
  for (size_t i = 0; i < count; ++i) {
    const auto& peer = *ranked[i];
    const auto endpoint = peer.remote_endpoint();
    const char* encryption = peer.flags & lt::peer_info::ssl_socket      ? "tls"
                             : peer.flags & lt::peer_info::rc4_encrypted ? "rc4"
                             : peer.flags & lt::peer_info::plaintext_encrypted
                                 ? "encryptedHandshake"
                                 : "plain";
    log::debug(
        "{}: BT peer [{}]:{} transport={} encryption={} down_Bps={} up_Bps={} "
        "peak_down_Bps={} downloaded_bytes={} uploaded_bytes={} "
        "remote_choked={} snubbed={} requests={} target_requests={} "
        "timed_out_requests={} pending_disk_bytes={} rtt_ms={}",
        gidText(gid()), endpoint.address().to_string(), endpoint.port(),
        bool(peer.flags & lt::peer_info::utp_socket) ? "utp" : "tcp",
        encryption, peer.payload_down_speed, peer.payload_up_speed,
        peer.download_rate_peak, peer.total_download, peer.total_upload,
        bool(peer.flags & lt::peer_info::remote_choked),
        bool(peer.flags & lt::peer_info::snubbed), peer.download_queue_length,
        peer.target_dl_queue_length, peer.timed_out_requests,
        peer.pending_disk_bytes, peer.rtt);
  }
}

} // namespace aria2::bt
