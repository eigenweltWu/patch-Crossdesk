#pragma once

#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "config_center.h"
#include "self_hosted_profiles.h"

namespace crossdesk {

// SP 1.0.1 cached one identity without its issuer. For several saved routes,
// the operator may identify its owner with a saved profile ID before upgrade.
inline std::optional<std::pair<std::string, int>> LegacySelfHostedOwner(
    const ConfigCenter& config) {
  const auto path = SelfHostedProfileStore::DefaultPathForConfig(config.GetConfigPath());
  const auto hint = path.parent_path() / "legacy-self-hosted-owner.txt";
  const bool has_hint = std::filesystem::exists(hint);
  SelfHostedProfileStore profiles(path);
  if (std::filesystem::exists(path) && !profiles.Load())
    throw std::runtime_error("Cannot read saved profiles for identity migration");
  if (has_hint) {
    std::ifstream input(hint, std::ios::binary);
    std::string id;
    if (!std::getline(input, id) || input.peek() != std::char_traits<char>::eof())
      throw std::runtime_error("Expected one profile ID in legacy-self-hosted-owner.txt");
    if (!id.empty() && id.back() == '\r') id.pop_back();
    const auto* profile = profiles.FindProfile(id);
    if (!profile) throw std::runtime_error("Unknown profile in legacy-self-hosted-owner.txt");
    return std::make_pair(profile->host, profile->port);
  }
  if (config.HasLegacySpProfiles() && profiles.Profiles().size() == 1) {
    const auto& profile = profiles.Profiles().front();
    return std::make_pair(profile.host, profile.port);
  }
  return std::nullopt;
}

}  // namespace crossdesk
