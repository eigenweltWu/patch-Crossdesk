#ifndef CROSSDESK_GUI_RELAY_LISTENER_H_
#define CROSSDESK_GUI_RELAY_LISTENER_H_

#include <chrono>
#include <map>
#include <memory>
#include <string>

#include <minirtc.h>

#include "config_center/proxy_settings.h"
#include "config_center/self_hosted_profiles.h"

namespace crossdesk {
class GuiRuntime;
class PeerEventHandler;

// Owns the independent inbound signaling peers. It deliberately has no UI
// state: each entry is keyed by its canonical endpoint and has its own
// callback owner and identity buffer.
class RelayListenerRegistry {
 public:
  explicit RelayListenerRegistry(GuiRuntime& owner);
  ~RelayListenerRegistry();

  void Reconcile();
  void Stop();
  void RetirePrimary(const std::string& host, int port);
  void Invalidate() { next_reconcile_ = {}; }

 private:
  struct Entry {
    SelfHostedProfile profile;
    std::string canonical;
    std::string identity_namespace;
    std::string route_prefix;
    std::string identity;
    std::shared_ptr<PeerEventHandler> events;
    MiniRtcPeerPtr* peer = nullptr;
    MiniRtcParams params{};
    std::chrono::steady_clock::time_point retry_at{};
    std::chrono::steady_clock::time_point signal_retry_at{};
    bool stopping = false;
  };

  void Start(Entry& entry);
  void Stop(Entry& entry);
  void ReconcileNow();
  GuiRuntime& owner_;
  std::map<std::string, std::unique_ptr<Entry>> entries_;
  std::chrono::steady_clock::time_point next_reconcile_{};
  bool stopped_ = false;
  ProxySettings proxy_;
};
}  // namespace crossdesk

#endif
