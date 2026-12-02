/* Copyright (C) 2026 aria2-next contributors. GPL-2.0-or-later. */
#include "bt/OperatorIp.h"

#include "base/Error.h"
#include "base/Path.h"
#include "base/Text.h"

#include <boost/asio/ip/network_v4.hpp>
#include <boost/asio/ip/network_v6.hpp>
#include <openssl/evp.h>

#include <array>
#include <fstream>

namespace aria2::bt {
namespace {
namespace ip = boost::asio::ip;
constexpr size_t maxBytes = 8 * 1024 * 1024;
constexpr size_t maxRules = 100000;

void addCidr(libtorrent::ip_filter& filter, std::string_view line,
             size_t number)
{
  boost::system::error_code error;
  if (line.find('/') == std::string_view::npos) {
    fail(ErrorCode::Option, "Operator IP line {} requires a CIDR prefix",
         number);
  }
  if (line.find(':') == std::string_view::npos) {
    const auto network = ip::make_network_v4(std::string(line), error);
    if (!error) {
      filter.add_rule(network.network(), network.broadcast(), 1);
      return;
    }
  }
  else {
    const auto network = ip::make_network_v6(std::string(line), error);
    if (!error && network.address().scope_id() == 0) {
      if (network.address().is_v4_mapped()) {
        if (network.prefix_length() < 96) {
          fail(ErrorCode::Option,
               "Operator IP line {} has an ambiguous mapped prefix", number);
        }
        const ip::network_v4 mapped(
            ip::make_address_v4(ip::v4_mapped, network.address()),
            network.prefix_length() - 96);
        filter.add_rule(mapped.network(), mapped.broadcast(), 1);
        return;
      }
      auto last = network.network().to_bytes();
      for (unsigned bit = network.prefix_length(); bit < 128; ++bit) {
        last[bit / 8] |= static_cast<unsigned char>(1u << (7 - bit % 8));
      }
      filter.add_rule(network.network(), ip::address_v6(last), 1);
      return;
    }
  }
  fail(ErrorCode::Option, "Invalid operator IP CIDR at line {}", number);
}
} // namespace

OperatorIp parseOperatorIp(std::string_view content)
{
  if (content.size() > maxBytes) {
    fail(ErrorCode::Option, "Operator IP data exceeds {} bytes", maxBytes);
  }
  OperatorIp result;
  result.preferences =
      std::make_shared<libtorrent::peer_connection_preferences>();
  size_t number = 0;
  size_t position = 0;
  while (position < content.size()) {
    ++number;
    const auto end = content.find('\n', position);
    const auto length = end == std::string_view::npos
                            ? content.size() - position
                            : end - position;
    const auto line = text::trim(content.substr(position, length));
    position += length + (end != std::string_view::npos ? 1 : 0);
    if (line.empty() || line.starts_with('#') || line.starts_with("//")) {
      continue;
    }
    if (++result.rules > maxRules) {
      fail(ErrorCode::Option, "Operator IP data exceeds {} rules", maxRules);
    }
    addCidr(result.preferences->ranges, line, number);
  }
  if (result.rules == 0) {
    fail(ErrorCode::Option, "Operator IP data contains no CIDR rules");
  }
  std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
  unsigned size = 0;
  if (!EVP_Digest(content.data(), content.size(), digest.data(), &size,
                  EVP_sha256(), nullptr)) {
    fail(ErrorCode::Option, "Cannot hash operator IP data");
  }
  result.sha256 =
      text::toHex({reinterpret_cast<const char*>(digest.data()), size});
  return result;
}

OperatorIp loadOperatorIp(const std::string& directory, const std::string& name)
{
  if (directory.empty()) {
    fail(
        ErrorCode::Option,
        "bt-operator-ip-dir is required when bt-preferred-operator is enabled");
  }
  if (name != "chinanet" && name != "unicom" && name != "cmcc" &&
      name != "cernet" && name != "cstnet") {
    fail(ErrorCode::Option, "Unsupported preferred operator {}", name);
  }
  const auto path = joinPath(directory, name + "46.txt");
  std::error_code error;
  if (!fs::is_regular_file(toPath(path), error)) {
    fail(ErrorCode::Option,
         "Operator IP data is not a readable regular file: {}", path);
  }
  std::ifstream input(toPath(path), std::ios::binary);
  if (!input) {
    fail(ErrorCode::Option, "Cannot read operator IP data {}", path);
  }
  std::string content(maxBytes + 1, '\0');
  input.read(content.data(), static_cast<std::streamsize>(content.size()));
  if (input.bad() || (input.fail() && !input.eof())) {
    fail(ErrorCode::Option, "Cannot read operator IP data {}", path);
  }
  content.resize(static_cast<size_t>(input.gcount()));
  auto result = parseOperatorIp(content);
  result.name = name;
  result.path = path;
  return result;
}

} // namespace aria2::bt
