#ifndef CROSSDESK_CONFIG_CENTER_SELF_HOSTED_PROFILES_H_
#define CROSSDESK_CONFIG_CENTER_SELF_HOSTED_PROFILES_H_

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace crossdesk {

struct SelfHostedProfile {
  std::string id;
  std::string name;
  std::string host;
  int port = 0;
  std::string ca_certificate;
  std::string ca_certificate_source;

  std::string EndpointText() const {
    if (port <= 0) return host;
    std::string endpoint = host;
    const auto target = endpoint.find_first_of("/?");
    endpoint.insert(target == std::string::npos ? endpoint.size() : target, ":" + std::to_string(port));
    return endpoint;
  }

  std::string DisplayName() const {
    return name.empty() ? EndpointText() : name;
  }

  bool operator==(const SelfHostedProfile& other) const {
    return id == other.id && name == other.name && host == other.host &&
           port == other.port && ca_certificate == other.ca_certificate &&
           ca_certificate_source == other.ca_certificate_source;
  }
};

// Stores multiple self-hosted signaling profiles and patch UI preferences in a
// companion JSON file next to config.ini. Keeping this state out of config.ini
// and ConfigCenter::IniStorage avoids merge conflicts on upstream updates while
// keeping active endpoint fields synchronized with ConfigCenter.
class SelfHostedProfileStore {
 public:
  struct ParsedEndpoint {
    std::string normalized_host;
    int embedded_port = 0;
  };

  using AddressParser =
      std::function<std::optional<ParsedEndpoint>(const std::string&)>;

  enum class ValidationResult {
    Ok = 0,
    InvalidAddress,
    InvalidPort,
    SaveFailed,
  };

  explicit SelfHostedProfileStore(std::filesystem::path storage_path = {},
                                  AddressParser parser = {});

  static std::filesystem::path DefaultPathForConfig(
      const std::filesystem::path& config_ini_path);
  static AddressParser DefaultAddressParser();

  void SetStoragePath(std::filesystem::path storage_path);
  const std::filesystem::path& StoragePath() const { return storage_path_; }

  bool Load();
  bool Save() const;

  // Imports or aligns with the single active self-hosted endpoint in
  // ConfigCenter so existing installations seamlessly gain multi-profile
  // support without losing their current server.
  void SyncWithConfiguredEndpoint(const std::string& configured_host,
                                  int configured_port,
                                  bool self_hosted_enabled);

  ValidationResult UpsertProfile(const std::string& id,
                                 const std::string& raw_name,
                                 const std::string& raw_host,
                                 const std::string& raw_port,
                                 std::string* out_id = nullptr);

  // Replace one complete, validated server list without exposing intermediate
  // additions or deletions to the listener registry.
  bool ReplaceProfiles(std::vector<SelfHostedProfile> profiles);
  bool DeleteProfile(const std::string& id);
  bool SetProfileCertificate(const std::string& id,
                             const std::string& pem_certificate,
                             const std::string& source_path = {});
  bool SetActiveProfileId(const std::string& id);

  const std::vector<SelfHostedProfile>& Profiles() const { return profiles_; }
  const std::string& ActiveProfileId() const { return active_profile_id_; }
  const SelfHostedProfile* ActiveProfile() const;
  const SelfHostedProfile* FindProfile(const std::string& id) const;
  std::string CertificateForEndpoint(std::string_view host, int port) const;
  std::string CertificateSourceForEndpoint(std::string_view host, int port) const;
  static bool IsValidCertificate(const std::string& bytes);

  bool MuteTransferNotifications() const {
    return mute_transfer_notifications_;
  }
  bool SetMuteTransferNotifications(bool muted);

 private:
  std::string NextProfileId() const;

  std::filesystem::path storage_path_;
  AddressParser parser_;
  std::vector<SelfHostedProfile> profiles_;
  std::string active_profile_id_;
  bool mute_transfer_notifications_ = false;
};

}  // namespace crossdesk

#endif  // CROSSDESK_CONFIG_CENTER_SELF_HOSTED_PROFILES_H_
