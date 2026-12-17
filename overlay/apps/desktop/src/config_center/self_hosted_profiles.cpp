#include "self_hosted_profiles.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cctype>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <system_error>

#include <openssl/pem.h>
#include <openssl/x509.h>

#include "common/filesystem_utf8.h"

#ifndef CROSSDESK_SELF_HOSTED_PROFILES_NO_MINIRTC
#include <minirtc.h>
#endif

namespace crossdesk {
namespace {

// Config files store a single public certificate in canonical PEM form.
bool CanonicalPemCertificate(const std::string& input, std::string* output) {
  if (input.empty() || input.size() >= 16384) return false;
  const auto first = input.find_first_not_of(" \r\n\t");
  const auto last = input.find_last_not_of(" \r\n\t");
  X509* cert = nullptr;
  if (first != std::string::npos && input.compare(first, 27, "-----BEGIN CERTIFICATE-----") == 0) {
    const std::string_view text(input.data() + first, last - first + 1);
    constexpr std::string_view end = "-----END CERTIFICATE-----";
    if (text.find(end) == std::string_view::npos || text.find(end) + end.size() != text.size())
      return false;
    BIO* bio = BIO_new_mem_buf(text.data(), static_cast<int>(text.size()));
    if (bio) cert = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
  } else {
    const auto* begin = reinterpret_cast<const unsigned char*>(input.data());
    auto* cursor = begin;
    cert = d2i_X509(nullptr, &cursor, static_cast<long>(input.size()));
    if (cursor != begin + input.size()) { X509_free(cert); return false; }
  }
  if (!cert) return false;
  BIO* dest = BIO_new(BIO_s_mem());
  const bool written = dest && PEM_write_bio_X509(dest, cert) == 1;
  if (written) {
    char* data = nullptr;
    const long size = BIO_get_mem_data(dest, &data);
    output->assign(data, static_cast<size_t>(size));
  }
  BIO_free(dest);
  X509_free(cert);
  return written && output->size() < 16384;
}

// The native parser has already removed the scheme and any embedded port.
// Fold DNS host case, but preserve case in the WebSocket target.
std::string EndpointHostKey(std::string_view host) {
  std::string key(host);
  const auto path = key.find_first_of("/?");
  std::transform(key.begin(), path == std::string::npos ? key.end() : key.begin() + path,
                 key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return key;
}

std::string TrimWhitespace(std::string_view input) {
  size_t begin = 0;
  size_t end = input.size();
  while (begin < end &&
         std::isspace(static_cast<unsigned char>(input[begin]))) {
    ++begin;
  }
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(input[end - 1]))) {
    --end;
  }
  return std::string(input.substr(begin, end - begin));
}

std::optional<int> ParsePortNumber(std::string_view input) {
  const std::string trimmed = TrimWhitespace(input);
  if (trimmed.empty()) return std::nullopt;
  int value = 0;
  const char* begin = trimmed.data();
  const char* end = begin + trimmed.size();
  const auto parsed = std::from_chars(begin, end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end || value < 1 ||
      value > 65535) {
    return std::nullopt;
  }
  return value;
}

bool WriteTextAtomically(const std::filesystem::path& target,
                         const std::string& content) {
  if (target.empty()) return false;
  std::error_code ec;
  const auto parent = target.parent_path();
  if (!parent.empty()) {
    std::filesystem::create_directories(parent, ec);
    if (ec) return false;
  }
  static std::atomic<unsigned long> seq{0};
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  std::filesystem::path temp = target;
  temp += ".tmp-" + std::to_string(stamp) + "-" + std::to_string(++seq);
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.flush();
    if (!out.good()) {
      out.close();
      std::filesystem::remove(temp, ec);
      return false;
    }
  }
  std::filesystem::rename(temp, target, ec);
  if (!ec) return true;
  std::filesystem::remove(temp, ec);
  return false;
}

}  // namespace

SelfHostedProfileStore::SelfHostedProfileStore(
    std::filesystem::path storage_path, AddressParser parser)
    : storage_path_(std::move(storage_path)),
      parser_(parser ? std::move(parser) : DefaultAddressParser()) {}

std::filesystem::path SelfHostedProfileStore::DefaultPathForConfig(
    const std::filesystem::path& config_file) {
  const auto parent = config_file.parent_path();
  return parent.empty() ? std::filesystem::path("crossdesk_ext_settings.json")
                        : (parent / "crossdesk_ext_settings.json");
}

SelfHostedProfileStore::AddressParser
SelfHostedProfileStore::DefaultAddressParser() {
#ifndef CROSSDESK_SELF_HOSTED_PROFILES_NO_MINIRTC
  return [](const std::string& raw) -> std::optional<ParsedEndpoint> {
    MiniRtcSignalServerAddress parsed{};
    if (MiniRtcParseSignalServerAddress(raw.data(), raw.size(), &parsed) != 0) {
      return std::nullopt;
    }
    return ParsedEndpoint{std::string(parsed.host) + parsed.target,
                          parsed.port};
  };
#else
  return [](const std::string& raw) -> std::optional<ParsedEndpoint> {
    const std::string trimmed = TrimWhitespace(raw);
    if (trimmed.empty() ||
        trimmed.find_first_of(" \t\r\n") != std::string::npos) {
      return std::nullopt;
    }
    return ParsedEndpoint{trimmed, 0};
  };
#endif
}

void SelfHostedProfileStore::SetStoragePath(
    std::filesystem::path storage_path) {
  storage_path_ = std::move(storage_path);
}

bool SelfHostedProfileStore::Load() {
  profiles_.clear();
  active_profile_id_.clear();
  mute_transfer_notifications_ = false;

  if (storage_path_.empty()) return false;
  std::error_code ec;
  if (!std::filesystem::exists(storage_path_, ec) || ec) return false;

  std::ifstream in(storage_path_, std::ios::binary);
  if (!in) return false;
  std::ostringstream buffer;
  buffer << in.rdbuf();
  const auto doc = nlohmann::json::parse(buffer.str(), nullptr, false);
  if (!doc.is_object()) return false;

  mute_transfer_notifications_ = doc.contains("mute_transfer_notifications") &&
      doc["mute_transfer_notifications"] == true;
  if (doc.contains("active_profile_id") &&
      doc["active_profile_id"].is_string()) {
    active_profile_id_ = doc["active_profile_id"].get<std::string>();
  }

  if (doc.contains("profiles") && !doc["profiles"].is_array()) return false;
  if (doc.contains("profiles")) {
    std::vector<SelfHostedProfile> loaded;
    for (const auto& item : doc["profiles"]) {
      if (!item.is_object() || !item.contains("id") || !item["id"].is_string() ||
          !item.contains("host") || !item["host"].is_string() ||
          !item.contains("port") || !item["port"].is_number_integer() ||
          item["port"] < 1 || item["port"] > 65535 ||
          (item.contains("name") && !item["name"].is_string()) ||
          (item.contains("ca_certificate") && !item["ca_certificate"].is_string()) ||
          (item.contains("ca_certificate_source") &&
           !item["ca_certificate_source"].is_string()))
        return false;
      const std::string id = item.value("id", std::string{});
      const std::string name = TrimWhitespace(item.value("name", std::string{}));
      const auto parsed = parser_(TrimWhitespace(item.value("host", std::string{})));
      if (!parsed) return false;
      const auto& host = parsed->normalized_host;
      const int port = item.value("port", 0);
      if (id.empty() || host.empty() || port < 1 || port > 65535 ||
          (parsed->embedded_port && parsed->embedded_port != port)) {
        return false;
      }
      const bool duplicate_id = std::any_of(
          loaded.begin(), loaded.end(),
          [&](const auto& existing) { return existing.id == id; });
      if (duplicate_id) {
        return false;
      }
      const std::string certificate = item.value("ca_certificate", std::string{});
      std::string canonical_certificate;
      if (!certificate.empty() &&
          !CanonicalPemCertificate(certificate, &canonical_certificate))
        return false;
      loaded.push_back(SelfHostedProfile{id, name, host, port, canonical_certificate,
                                         canonical_certificate.empty()
                                             ? std::string{}
                                             : item.value("ca_certificate_source", std::string{})});
    }
    profiles_ = std::move(loaded);
  }

  if (!active_profile_id_.empty() && !FindProfile(active_profile_id_)) {
    active_profile_id_ = profiles_.empty() ? std::string{} : profiles_.front().id;
  } else if (active_profile_id_.empty() && !profiles_.empty()) {
    active_profile_id_ = profiles_.front().id;
  }
  return true;
}

bool SelfHostedProfileStore::Save() const {
  if (storage_path_.empty()) return false;
  nlohmann::json list = nlohmann::json::array();
  for (const auto& profile : profiles_) {
    list.push_back({{"id", profile.id},
                    {"name", profile.name},
                    {"host", profile.host},
                    {"port", profile.port},
                    {"ca_certificate", profile.ca_certificate},
                    {"ca_certificate_source", profile.ca_certificate_source}});
  }
  const nlohmann::json doc = {
      {"version", 1},
      {"active_profile_id", active_profile_id_},
      {"mute_transfer_notifications", mute_transfer_notifications_},
      {"profiles", std::move(list)},
  };
  return WriteTextAtomically(storage_path_, doc.dump(2) + "\n");
}

void SelfHostedProfileStore::SyncWithConfiguredEndpoint(
    const std::string& configured_host, int configured_port,
    bool self_hosted_enabled) {
  const std::string host = TrimWhitespace(configured_host);
  if (host.empty() || configured_port < 1 || configured_port > 65535) {
    if (active_profile_id_.empty() && !profiles_.empty()) {
      active_profile_id_ = profiles_.front().id;
    }
    return;
  }

  const auto found = std::find_if(
      profiles_.begin(), profiles_.end(), [&](const SelfHostedProfile& item) {
        return EndpointHostKey(item.host) == EndpointHostKey(host) && item.port == configured_port;
      });
  if (found != profiles_.end()) {
    if (self_hosted_enabled || active_profile_id_.empty()) {
      if (active_profile_id_ != found->id) {
        active_profile_id_ = found->id;
        Save();
      }
    }
    return;
  }

  SelfHostedProfile imported;
  imported.id = NextProfileId();
  imported.host = host;
  imported.port = configured_port;
  profiles_.push_back(imported);
  if (self_hosted_enabled || active_profile_id_.empty()) {
    active_profile_id_ = imported.id;
  }
  Save();
}

SelfHostedProfileStore::ValidationResult SelfHostedProfileStore::UpsertProfile(
    const std::string& id, const std::string& raw_name,
    const std::string& raw_host, const std::string& raw_port,
    std::string* out_id) {
  const auto parsed = parser_ ? parser_(raw_host) : std::nullopt;
  if (!parsed || parsed->normalized_host.empty()) {
    return ValidationResult::InvalidAddress;
  }
  const std::optional<int> port =
      parsed->embedded_port > 0 ? std::optional<int>(parsed->embedded_port)
                                : ParsePortNumber(raw_port);
  if (!port || *port < 1 || *port > 65535) {
    return ValidationResult::InvalidPort;
  }

  const std::string trimmed_name = TrimWhitespace(raw_name);
  const auto previous_profiles = profiles_;
  const auto previous_active = active_profile_id_;

  std::string target_id = id;
  auto existing = std::find_if(
      profiles_.begin(), profiles_.end(),
      [&](const SelfHostedProfile& item) { return !id.empty() && item.id == id; });
  const auto destination_certificate = CertificateForEndpoint(parsed->normalized_host, *port);
  const auto destination_source = CertificateSourceForEndpoint(parsed->normalized_host, *port);
  if (existing != profiles_.end()) {
    existing->name = trimmed_name;
    existing->host = parsed->normalized_host;
    existing->port = *port;
    existing->ca_certificate = destination_certificate;
    existing->ca_certificate_source = destination_source;
  } else {
    target_id = NextProfileId();
    profiles_.push_back(SelfHostedProfile{target_id, trimmed_name,
                                          parsed->normalized_host, *port,
                                          destination_certificate, destination_source});
    if (active_profile_id_.empty()) {
      active_profile_id_ = target_id;
    }
  }

  if (!Save()) {
    profiles_ = previous_profiles;
    active_profile_id_ = previous_active;
    return ValidationResult::SaveFailed;
  }

  if (out_id) *out_id = target_id;
  return ValidationResult::Ok;
}

bool SelfHostedProfileStore::ReplaceProfiles(std::vector<SelfHostedProfile> profiles) {
  if (profiles == profiles_) return true;
  auto previous = std::move(profiles_);
  const auto previous_active = active_profile_id_;
  profiles_ = std::move(profiles);
  if (!FindProfile(active_profile_id_))
    active_profile_id_ = profiles_.empty() ? std::string{} : profiles_.front().id;
  if (Save()) return true;
  profiles_ = std::move(previous);
  active_profile_id_ = previous_active;
  return false;
}

bool SelfHostedProfileStore::DeleteProfile(const std::string& id) {
  const auto it = std::find_if(
      profiles_.begin(), profiles_.end(),
      [&](const SelfHostedProfile& item) { return item.id == id; });
  if (it == profiles_.end()) return false;

  const auto previous_profiles = profiles_;
  const auto previous_active = active_profile_id_;
  profiles_.erase(it);
  if (active_profile_id_ == id) {
    active_profile_id_ = profiles_.empty() ? std::string{} : profiles_.front().id;
  }
  if (!Save()) {
    profiles_ = previous_profiles;
    active_profile_id_ = previous_active;
    return false;
  }
  return true;
}

bool SelfHostedProfileStore::SetActiveProfileId(const std::string& id) {
  if (!FindProfile(id)) return false;
  if (active_profile_id_ == id) return true;
  const auto previous_active = active_profile_id_;
  active_profile_id_ = id;
  if (!Save()) {
    active_profile_id_ = previous_active;
    return false;
  }
  return true;
}

bool SelfHostedProfileStore::SetProfileCertificate(
    const std::string& id, const std::string& pem_certificate,
    const std::string& source_path) {
  auto it = std::find_if(profiles_.begin(), profiles_.end(),
                         [&](const auto& profile) { return profile.id == id; });
  if (it == profiles_.end())
    return false;
  std::string canonical;
  if (!pem_certificate.empty() && !CanonicalPemCertificate(pem_certificate, &canonical))
    return false;
  const auto key = EndpointHostKey(it->host);
  const auto previous = profiles_;
  for (auto& profile : profiles_) {
    if (profile.port == it->port && EndpointHostKey(profile.host) == key) {
      profile.ca_certificate = canonical;
      profile.ca_certificate_source = canonical.empty() ? std::string{} : source_path;
    }
  }
  if (Save()) return true;
  profiles_ = previous;
  return false;
}

std::string SelfHostedProfileStore::CertificateForEndpoint(std::string_view host, int port) const {
  const auto key = EndpointHostKey(host);
  for (const auto& profile : profiles_)
    if (profile.port == port && EndpointHostKey(profile.host) == key && !profile.ca_certificate.empty())
      return profile.ca_certificate;
  return {};
}

std::string SelfHostedProfileStore::CertificateSourceForEndpoint(
    std::string_view host, int port) const {
  const auto key = EndpointHostKey(host);
  for (const auto& profile : profiles_)
    if (profile.port == port && EndpointHostKey(profile.host) == key &&
        !profile.ca_certificate.empty())
      return profile.ca_certificate_source;
  return {};
}

bool SelfHostedProfileStore::IsValidCertificate(const std::string& bytes) {
  std::string pem;
  return CanonicalPemCertificate(bytes, &pem);
}

const SelfHostedProfile* SelfHostedProfileStore::ActiveProfile() const {
  if (!active_profile_id_.empty()) {
    if (const auto* found = FindProfile(active_profile_id_)) return found;
  }
  return profiles_.empty() ? nullptr : &profiles_.front();
}

const SelfHostedProfile* SelfHostedProfileStore::FindProfile(
    const std::string& id) const {
  const auto it = std::find_if(
      profiles_.begin(), profiles_.end(),
      [&](const SelfHostedProfile& item) { return item.id == id; });
  return it == profiles_.end() ? nullptr : &(*it);
}

bool SelfHostedProfileStore::SetMuteTransferNotifications(bool muted) {
  if (mute_transfer_notifications_ == muted) return true;
  const bool previous = mute_transfer_notifications_;
  mute_transfer_notifications_ = muted;
  if (!Save()) {
    mute_transfer_notifications_ = previous;
    return false;
  }
  return true;
}

std::string SelfHostedProfileStore::NextProfileId() const {
  for (size_t index = 1;; ++index) {
    const std::string candidate = "sh-" + std::to_string(index);
    if (!FindProfile(candidate)) return candidate;
  }
}

}  // namespace crossdesk
