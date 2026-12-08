#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>
#include <thread>

#include <asio.hpp>

#include "gui/features/settings/connection_probe.h"

int main() {
  asio::io_context io;
  asio::ip::tcp::acceptor listener(io, {asio::ip::tcp::v4(), 0});
  const auto port = listener.local_endpoint().port();
  asio::ip::tcp::socket accepted(io);
  listener.async_accept(accepted, [](const asio::error_code&) {});
  std::thread server([&] { io.run(); });

  int elapsed_ms = -1;
  const bool connected = crossdesk::settings::ProbeEndpoint(
      "127.0.0.1", static_cast<int>(port), &elapsed_ms);
  assert(connected);
  assert(elapsed_ms >= 0);

  listener.close();
  io.stop();
  server.join();

  asio::io_context reserve_io;
  asio::ip::tcp::acceptor reserve(reserve_io,
                                  {asio::ip::tcp::v4(), 0});
  const auto closed_port = reserve.local_endpoint().port();
  reserve.close();
  assert(!crossdesk::settings::ProbeEndpoint(
      "127.0.0.1", static_cast<int>(closed_port), &elapsed_ms));
  std::cout << "sp_latency_test: PASS\n";
}
