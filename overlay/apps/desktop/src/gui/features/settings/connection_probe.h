#ifndef CROSSDESK_GUI_FEATURES_SETTINGS_CONNECTION_PROBE_H_
#define CROSSDESK_GUI_FEATURES_SETTINGS_CONNECTION_PROBE_H_

#include <chrono>
#include <asio.hpp>
#include <minirtc.h>
#include <string>

namespace crossdesk::settings {

inline bool ProbeEndpoint(const std::string& host, int port, int* elapsed_ms) {
  MiniRtcSignalServerAddress parsed{};
  if (MiniRtcParseSignalServerAddress(host.data(), host.size(), &parsed) != 0)
    return false;
  const int target_port = parsed.port > 0 ? parsed.port : port;
  if (target_port < 1 || target_port > 65535) return false;
  std::string resolve_host(parsed.host);
  if (resolve_host.size() > 2 && resolve_host.front() == '[' &&
      resolve_host.back() == ']') {
    resolve_host = resolve_host.substr(1, resolve_host.size() - 2);
  }
  asio::io_context io;
  asio::ip::tcp::resolver resolver(io);
  asio::ip::tcp::socket socket(io);
  asio::steady_timer timer(io);
  bool connected = false;
  bool expired = false;
  const auto started = std::chrono::steady_clock::now();
  resolver.async_resolve(
      resolve_host, std::to_string(target_port),
      [&](const asio::error_code& ec,
          asio::ip::tcp::resolver::results_type results) {
        if (ec || expired) { timer.cancel(); return; }
        asio::async_connect(
            socket, results,
            [&](const asio::error_code& connect_ec,
                const asio::ip::tcp::endpoint&) {
              connected = !connect_ec && !expired;
              timer.cancel();
            });
      });
  timer.expires_after(std::chrono::milliseconds(1200));
  timer.async_wait([&](const asio::error_code& ec) {
    if (!ec) {
      expired = true;
      resolver.cancel();
      asio::error_code ignored;
      socket.close(ignored);
    }
  });
  io.run();
  if (connected && elapsed_ms) {
    *elapsed_ms = static_cast<int>(std::chrono::duration_cast<
        std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)
                                        .count());
  }
  return connected;
}

}  // namespace crossdesk::settings

#endif
