/* Copyright (C) 2026 aria2-next contributors. GPL-2.0-or-later. */
#pragma once

#include <libtorrent/peer_connection_preferences.hpp>

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

namespace aria2::bt {

struct OperatorIp {
  std::shared_ptr<libtorrent::peer_connection_preferences> preferences;
  std::string name;
  std::string path;
  std::string sha256;
  size_t rules = 0;
};

// Strict CIDR input: blank/comment lines are allowed; malformed or empty data
// rejects the entire snapshot. Throws Error. Parsing and I/O run on the disk
// pool.
OperatorIp parseOperatorIp(std::string_view content);
OperatorIp loadOperatorIp(const std::string& directory,
                          const std::string& name);

} // namespace aria2::bt
