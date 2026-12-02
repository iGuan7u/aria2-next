/* Copyright (c) 2026, aria2-next contributors
 * Distributed under the BSD license; see LICENSE in the libtorrent root. */
#ifndef TORRENT_PEER_CONNECTION_PREFERENCES_HPP_INCLUDED
#define TORRENT_PEER_CONNECTION_PREFERENCES_HPP_INCLUDED

#include "libtorrent/ip_filter.hpp"

#include <atomic>
#include <cstdint>

namespace libtorrent {

// Publish through a shared_ptr<const ...>; ranges must never be mutated after
// publication. Nonzero range flags mark preferred outgoing download peers.
// Selection counters are shared across torrents using this snapshot. They count
// candidates handed to connect_to_peer(), including attempts that fail locally,
// not completed handshakes. Incoming connections and seeding are unaffected.
struct peer_connection_preferences
{
	bool prefers(address remote) const
	{
		if (remote.is_v6() && remote.to_v6().is_v4_mapped())
			remote = make_address_v4(boost::asio::ip::v4_mapped, remote.to_v6());
		return ranges.access(remote) != 0;
	}

	ip_filter ranges;
	std::uint64_t revision = 0;
	mutable std::atomic<std::uint64_t> preferred_attempts{0};
	mutable std::atomic<std::uint64_t> other_attempts{0};
	mutable std::atomic<std::uint64_t> fallbacks{0};
};

}

#endif
