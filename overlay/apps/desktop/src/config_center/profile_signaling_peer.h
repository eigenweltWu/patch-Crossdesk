#pragma once

#include <minirtc.h>

#include "config_center/config_center.h"
#include "config_center/self_hosted_profiles.h"

namespace crossdesk {

// The listener and outbound sessions both take a fresh trust snapshot before
// MiniRtcInit. Removing a certificate affects the next TLS connection.
inline MiniRtcPeerPtr* CreateProfileSignalingPeer(
    ConfigCenter& config, const MiniRtcParams& params, const char* log_directory,
    MiniRtcVideoCodec codec, const char* signaling_proxy) {
  auto* peer = MiniRtcCreatePeerWithSignalingProxy(&params, log_directory, codec, signaling_proxy);
  if (!peer || !config.IsSelfHosted()) return peer;
#ifdef _WIN32
  const auto pem = config.SharedSignalCertificate(params.signal_server_ip, params.signal_server_port);
#else
  SelfHostedProfileStore profiles(SelfHostedProfileStore::DefaultPathForConfig(config.GetConfigPath()));
  profiles.Load();
  const auto pem = profiles.CertificateForEndpoint(params.signal_server_ip, params.signal_server_port);
#endif
  if (!pem.empty() && MiniRtcSetPeerSignalCertificate(peer, pem.data(), pem.size()) != 0)
    MiniRtcDestroyPeer(&peer);
  return peer;
}

}  // namespace crossdesk
