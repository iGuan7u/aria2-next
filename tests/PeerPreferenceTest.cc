/* Copyright (C) 2026 aria2-next contributors. GPL-2.0-or-later. */
#include "base/Error.h"
#include "bt/OperatorIp.h"

#include <doctest/doctest.h>
#include <libtorrent/aux_/peer_list.hpp>
#include <libtorrent/aux_/torrent_peer_allocator.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace {
namespace lt = libtorrent;

struct PeerSelection {
  lt::aux::torrent_peer_allocator allocator;
  lt::aux::peer_list peers{allocator};
  lt::aux::torrent_state state;
  std::shared_ptr<lt::peer_connection_preferences> preference =
      aria2::bt::parseOperatorIp("198.51.100.0/24\n2001:db8:1::/48\n")
          .preferences;

  PeerSelection() { state.connection_preferences = preference; }

  lt::aux::torrent_peer* add(const std::string& address, int rank = 1)
  {
    auto* p = peers.add_peer({lt::make_address(address), 6881},
                             lt::peer_info::tracker, {}, &state);
    REQUIRE(p != nullptr);
    // Keep ordering deterministic without depending on the external-IP hash.
    p->peer_rank = static_cast<std::uint32_t>(rank);
    return p;
  }

  lt::aux::torrent_peer* take()
  {
    auto* p = peers.connect_one_peer(100, &state);
    if (p) {
      // Model a consumed attempt without opening external sockets.
      peers.set_failcount(p, state.max_failcount);
    }
    return p;
  }
};
} // namespace

TEST_CASE(
    "operator IP input validates whole snapshots and both address families")
{
  const auto data = aria2::bt::parseOperatorIp(
      "# fixture\r\n198.51.100.7/24\n198.51.100.128/25\n"
      "2001:db8:1::1/48\n::ffff:192.0.2.1/120\n");
  CHECK(data.rules == 4);
  CHECK(data.sha256.size() == 64);
  const auto& rule = *data.preferences;
  for (const auto* ip : {"198.51.100.0", "198.51.100.255", "2001:db8:1:ffff::1",
                         "192.0.2.255", "::ffff:192.0.2.9"}) {
    CHECK(rule.prefers(lt::make_address(ip)));
  }
  for (const auto* ip : {"198.51.101.0", "2001:db8:2::1", "192.0.3.0"}) {
    CHECK_FALSE(rule.prefers(lt::make_address(ip)));
  }
  const auto ranges = std::get<0>(rule.ranges.export_filter());
  CHECK(ranges.size() == 5); // two merged nonzero intervals, three zero gaps

  for (const auto* invalid :
       {"", "# no rules\n", "192.0.2.1", "192.0.2.0/33", "192.0.2.0/-1",
        "2001:db8::/129", "fe80::1%1/64", "::ffff:192.0.2.1/80",
        "192.0.2.0/24\ninvalid\n"}) {
    CHECK_THROWS_AS(aria2::bt::parseOperatorIp(invalid), aria2::Error);
  }
  CHECK_THROWS_AS(
      aria2::bt::parseOperatorIp(std::string(8 * 1024 * 1024 + 1, '#')),
      aria2::Error);
  CHECK_THROWS_AS(aria2::bt::loadOperatorIp("", "cmcc"), aria2::Error);
  CHECK_THROWS_AS(aria2::bt::loadOperatorIp(".", "../cmcc"), aria2::Error);
}

TEST_CASE_FIXTURE(PeerSelection,
                  "preferred peers get three of four equal-health attempts")
{
  for (int i = 1; i <= 15; ++i) {
    add("198.51.100." + std::to_string(i), i);
  }
  for (int i = 1; i <= 5; ++i) {
    add("203.0.113." + std::to_string(i), 100 + i);
  }
  for (int i = 0; i < 20; ++i) {
    const auto* p = take();
    REQUIRE(p != nullptr);
    CHECK(preference->prefers(p->address()) == (i % 4 != 3));
  }
  CHECK(take() == nullptr);
  CHECK(preference->preferred_attempts.load() == 15);
  CHECK(preference->other_attempts.load() == 5);
}

TEST_CASE_FIXTURE(
    PeerSelection,
    "preference preserves eligibility failure order and local peers")
{
  auto* preferred = add("198.51.100.1");
  auto* other = add("203.0.113.1");
  SUBCASE("lower failure count wins")
  {
    peers.set_failcount(preferred, 1);
    CHECK(take() == other);
  }
  SUBCASE("banned preferred peer is excluded")
  {
    peers.ban_peer(preferred);
    CHECK(take() == other);
  }
  SUBCASE("retry cooldown is honored")
  {
    preferred->last_connected = 90;
    CHECK(take() == other);
    CHECK(take() == nullptr);
    CHECK(preference->fallbacks.load() == 1);
  }
  SUBCASE("local ordinary peer wins at equal failure count")
  {
    auto* local = add("192.168.1.1");
    CHECK(take() == local);
  }
  SUBCASE("seeding uses native rank")
  {
    state.is_finished = true;
    other->peer_rank = 100;
    CHECK(take() == other);
    CHECK(preference->other_attempts.load() == 0);
  }
  SUBCASE("disabled preference uses native rank")
  {
    state.connection_preferences.reset();
    other->peer_rank = 100;
    CHECK(take() == other);
  }
}

TEST_CASE_FIXTURE(PeerSelection,
                  "cached peer health is reconsidered before selection")
{
  auto* first = add("198.51.100.1", 100);
  auto* failed = add("198.51.100.2", 90);
  auto* healthy = add("198.51.100.3", 80);
  add("203.0.113.1", 200);
  CHECK(take() == first);
  peers.set_failcount(failed, 1);
  CHECK(take() == healthy);
}

TEST_CASE_FIXTURE(PeerSelection,
                  "preference fallback borrows every unused opportunity")
{
  for (int i = 1; i <= 8; ++i) {
    add("203.0.113." + std::to_string(i));
  }
  for (int i = 0; i < 8; ++i) {
    REQUIRE(take() != nullptr);
  }
  CHECK(preference->other_attempts.load() == 8);
  CHECK(preference->fallbacks.load() == 6);
}

TEST_CASE_FIXTURE(PeerSelection,
                  "new peers and replacement rules invalidate cached decisions")
{
  add("203.0.113.1");
  add("203.0.113.2");
  REQUIRE(take() != nullptr);
  auto* preferred = add("198.51.100.1");
  CHECK(take() == preferred);
  auto replacement = aria2::bt::parseOperatorIp("203.0.113.0/24\n").preferences;
  state.connection_preferences = replacement;
  REQUIRE(take() != nullptr);
  CHECK(replacement->preferred_attempts.load() == 1);
}

TEST_CASE_FIXTURE(
    PeerSelection,
    "bounded scans eventually reach preferred peers beyond 300 entries")
{
  for (int i = 1; i <= 350; ++i) {
    add("192.0." + std::to_string(i / 256) + "." + std::to_string(i % 256), i);
  }
  auto* preferred = add("198.51.100.1");
  bool found = false;
  for (int i = 0; i < 20 && !found; ++i) {
    found = take() == preferred;
  }
  CHECK(found);
}

TEST_CASE_FIXTURE(PeerSelection,
                  "cached peers removed by filters cannot be reused")
{
  add("198.51.100.1");
  add("198.51.100.2");
  add("203.0.113.1");
  REQUIRE(take() != nullptr);
  lt::ip_filter block;
  block.add_rule(lt::make_address("198.51.100.0"),
                 lt::make_address("198.51.100.255"), lt::ip_filter::blocked);
  std::vector<lt::address> disconnected;
  peers.apply_ip_filter(block, &state, disconnected);
  const auto* p = take();
  REQUIRE(p != nullptr);
  CHECK_FALSE(preference->prefers(p->address()));
  CHECK(take() == nullptr);
}
