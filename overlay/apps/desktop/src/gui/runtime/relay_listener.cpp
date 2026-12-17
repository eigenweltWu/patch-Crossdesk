#include "runtime/relay_listener.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>
#include <web_clipboard_protocol.h>

#include "common/scoped_device_identity.h"
#include "config_center/config_center.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "runtime/peer_event_handler.h"

namespace crossdesk {
int PeerReconnectSignal(MiniRtcPeerPtr*);
namespace {
constexpr auto kRetryDelay = std::chrono::seconds(5);
constexpr auto kReconcileInterval = std::chrono::seconds(1);
constexpr auto kSignalRetryInterval = std::chrono::minutes(2);

std::string EndpointKey(const std::string& host, int port) {
  return scoped_device_identity::Key(host, port);
}

void CopyEndpoint(MiniRtcParams& params, const std::string& host, int port) {
  std::strncpy(params.signal_server_ip, host.c_str(),
               sizeof(params.signal_server_ip) - 1);
  params.signal_server_ip[sizeof(params.signal_server_ip) - 1] = '\0';
  params.signal_server_port = port;
}
}  // namespace

void GuiRuntime::ReconcileRelayListeners() {
  if (!relay_listeners_) relay_listeners_ = std::make_unique<RelayListenerRegistry>(*this);
  relay_listeners_->Reconcile();
}

void GuiRuntime::StopRelayListeners() {
  relay_listeners_.reset();
}

void GuiRuntime::InvalidateRelayListeners() {
  if (relay_listeners_) relay_listeners_->Invalidate();
}

RelayListenerRegistry::RelayListenerRegistry(GuiRuntime& owner) : owner_(owner) {}

RelayListenerRegistry::~RelayListenerRegistry() { Stop(); }

void RelayListenerRegistry::RetirePrimary(const std::string& host, int port) {
  const auto found = entries_.find(EndpointKey(host, port));
  if (found != entries_.end()) {
    Stop(*found->second);
    entries_.erase(found);
  }
  Invalidate();
}

void RelayListenerRegistry::Reconcile() {
  if (stopped_ || owner_.stopping_ || owner_.managed_host_frontend_ ||
      owner_.server_switching_) return;
  const auto now = std::chrono::steady_clock::now();
  if (now < next_reconcile_) return;
  next_reconcile_ = now + kReconcileInterval;
  ReconcileNow();
}

void RelayListenerRegistry::ReconcileNow() {
  const auto proxy = owner_.config_center_->GetProxySettings();
  const bool allowed = owner_.IdConnectionsAllowed() &&
                       owner_.config_center_->HasValidSignalingProxy() &&
                       !owner_.config_center_->IsIpDirectOnly();
  if (!allowed || proxy != proxy_) {
    for (auto& [_, entry] : entries_) Stop(*entry);
    entries_.clear();
    proxy_ = proxy;
    if (!allowed) return;
  }
  // Wait for the primary peer to prepare the codec, SRTP and timing policy.
  if (!owner_.params_.on_signal_exchange) return;
  std::map<std::string, SelfHostedProfile> desired;
  const auto official_key = EndpointKey(owner_.config_center_->GetDefaultServerHost(),
                                        owner_.config_center_->GetDefaultSignalServerPort());
  {
    SelfHostedProfile official;
    official.id = "public";
    official.name = "official";
    official.host = owner_.config_center_->GetDefaultServerHost();
    official.port = owner_.config_center_->GetDefaultSignalServerPort();
    desired.emplace(official_key, official);
  }
  const auto selected_host = owner_.config_center_->IsSelfHosted()
                                 ? owner_.config_center_->GetSignalServerHost()
                                 : owner_.config_center_->GetDefaultServerHost();
  const auto selected_port = owner_.config_center_->IsSelfHosted()
                                 ? owner_.config_center_->GetSignalServerPort()
                                 : owner_.config_center_->GetDefaultSignalServerPort();
  const auto selected_key = EndpointKey(selected_host, selected_port);
  for (auto profile : owner_.config_center_->InboundSelfHostedProfiles()) {
    if (profile.host.empty() || profile.port <= 0) continue;
    const auto key = EndpointKey(profile.host, profile.port);
    // The selected endpoint is already owned by the primary peer.
    if (key == selected_key || key == official_key) continue;
    desired[key] = std::move(profile);
  }
  desired.erase(selected_key);

  for (auto it = entries_.begin(); it != entries_.end();) {
    if (!desired.contains(it->first)) {
      Stop(*it->second);
      it = entries_.erase(it);
    } else {
      ++it;
    }
  }
  for (const auto& [endpoint, profile] : desired) {
    auto found = entries_.find(endpoint);
    if (found == entries_.end()) {
      auto entry = std::make_unique<Entry>();
      entry->profile = profile;
      entry->canonical = endpoint == official_key ? "public" : endpoint;
      entry->identity_namespace = endpoint == official_key ? std::string{}
          : HistoryServerEndpoint(profile.host, profile.port);
      entry->route_prefix = "relay/" + entry->canonical + "/";
      found = entries_.emplace(endpoint, std::move(entry)).first;
    } else if (!(found->second->profile == profile)) {
      Stop(*found->second);
      found->second->profile = profile;
      found->second->retry_at = {};
    }
    auto& entry = *found->second;
    const auto now = std::chrono::steady_clock::now();
    if (!entry.peer && !owner_.connection_peer_cleanup_.valid() && now >= entry.retry_at) {
      Start(entry);
    } else if (entry.peer && entry.events) {
      const auto status = entry.events->SecondarySignalStatus();
      if (status == MiniRtcSignalConnected || entry.events->Login().IdentityRejected() ||
          status == MiniRtcSignalTlsCertError ||
          status == MiniRtcSignalReconnecting ||
          status == MiniRtcSignalServerRestarting) {
        entry.signal_retry_at = {};
      } else if (entry.signal_retry_at == std::chrono::steady_clock::time_point{}) {
        entry.signal_retry_at = now + kSignalRetryInterval;
      } else if (now >= entry.signal_retry_at) {
        LOG_INFO("Relay signaling still offline after two minutes; retrying {}",
                 entry.profile.EndpointText());
        entry.signal_retry_at = {};
        PeerReconnectSignal(entry.peer);
      }
    }
  }
}

void RelayListenerRegistry::Start(Entry& entry) {
  if (entry.peer || entry.stopping) return;
  entry.identity.clear();
  if (!owner_.settings_.LoadRelayIdentity(entry.identity_namespace, entry.identity)) {
    entry.retry_at = std::chrono::steady_clock::now() + kRetryDelay;
    return;
  }
  if (entry.profile.host.size() >= sizeof(entry.params.signal_server_ip) ||
      (!entry.identity_namespace.empty() && entry.identity.empty() &&
       (!owner_.settings_.UnassignedIdentity().empty() || owner_.settings_.HasPendingPasswordChange()))) {
    entry.retry_at = std::chrono::steady_clock::now() + kRetryDelay;
    return;
  }
  entry.events = std::make_shared<PeerEventHandler>(
      owner_, nullptr, entry.profile.host, entry.profile.port,
      entry.identity_namespace, entry.route_prefix);
  entry.params = owner_.params_;
  entry.params.use_cfg_file = false;
  CopyEndpoint(entry.params, entry.profile.host, entry.profile.port);
  entry.params.user_id = entry.identity.c_str();
  entry.params.user_data = entry.events.get();
  entry.params.on_receive_video_buffer = nullptr;
  entry.params.on_receive_video_frame = nullptr;
  entry.params.on_receive_audio_buffer = PeerEventHandler::OnReceiveAudioBuffer;
  entry.params.on_receive_data_buffer = PeerEventHandler::OnReceiveDataBuffer;
  entry.params.on_signal_status = PeerEventHandler::OnSignalStatus;
  entry.params.on_signal_message = PeerEventHandler::OnSignalMessage;
  entry.params.on_signal_exchange = PeerEventHandler::OnSignalExchange;
  entry.params.on_connection_status = PeerEventHandler::OnConnectionStatus;
  entry.params.on_net_status_report = PeerEventHandler::OnNetStatusReport;

  entry.peer = owner_.config_center_->CreateIdPeer(
      &entry.params, owner_.dll_log_path_.c_str(), owner_.preferred_video_codec_,
      !entry.identity_namespace.empty());
  if (!entry.peer) {
    entry.events->Deactivate();
    entry.events.reset();
    entry.retry_at = std::chrono::steady_clock::now() + kRetryDelay;
    return;
  }
  if (owner_.unattended_host_ && owner_.devices_.EnsureCaptureReady() != 0) {
    Stop(entry);
    entry.retry_at = std::chrono::steady_clock::now() + kRetryDelay;
    return;
  }
  owner_.RegisterStreams(entry.peer,
                         std::max<size_t>(1, owner_.devices_.display_info_list().size()));
  MiniRtcAddDataStream(entry.peer, web_clipboard::kStream, true);
  entry.events->BindPeer(entry.peer);
  entry.signal_retry_at = {};
  entry.events->SetDirectTransmissionId(entry.identity);
  {
    std::unique_lock lock(owner_.remote_sessions_mutex_);
    owner_.relay_controller_routes_[entry.route_prefix] = entry.events;
  }
  if (MiniRtcInit(entry.peer) != 0) {
    Stop(entry);
    entry.retry_at = std::chrono::steady_clock::now() + kRetryDelay;
    return;
  }
  LOG_INFO("Relay listener started for {}", entry.profile.EndpointText());
}

void RelayListenerRegistry::Stop(Entry& entry) {
  if (!entry.peer) {
    if (entry.events) entry.events->Deactivate();
    entry.events.reset();
    return;
  }
  entry.stopping = true;
  if (entry.events) entry.events->StopAccepting();
  if (entry.events) entry.events->Deactivate();
  // Remove only this endpoint's admitted controllers before detaching its
  // route; other relay endpoints and the primary peer remain live.
  owner_.CloseRelayControllers(entry.route_prefix, entry.events.get());
  {
    std::unique_lock lock(owner_.remote_sessions_mutex_);
    auto found = owner_.relay_controller_routes_.find(entry.route_prefix);
    if (found != owner_.relay_controller_routes_.end() &&
        found->second == entry.events)
      owner_.relay_controller_routes_.erase(found);
  }
  MiniRtcDestroyPeer(&entry.peer);
  entry.events.reset();
  entry.stopping = false;
}

void RelayListenerRegistry::Stop() {
  if (stopped_) return;
  stopped_ = true;
  for (auto& [_, entry] : entries_) Stop(*entry);
  entries_.clear();
}
}  // namespace crossdesk
