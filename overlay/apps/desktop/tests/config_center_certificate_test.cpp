#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <nlohmann/json.hpp>

#include "config_center/config_center.h"
#include "config_center/self_hosted_profiles.h"

namespace {
std::string MakeCertificate() {
  EVP_PKEY_CTX* context = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
  assert(context && EVP_PKEY_keygen_init(context) == 1 &&
         EVP_PKEY_CTX_set_rsa_keygen_bits(context, 1024) == 1);
  EVP_PKEY* key = nullptr;
  assert(EVP_PKEY_keygen(context, &key) == 1);
  EVP_PKEY_CTX_free(context);
  X509* cert = X509_new();
  assert(cert && X509_set_version(cert, 2) == 1 &&
         ASN1_INTEGER_set(X509_get_serialNumber(cert), 7) == 1 &&
         X509_gmtime_adj(X509_get_notBefore(cert), 0) &&
         X509_gmtime_adj(X509_get_notAfter(cert), 86400) &&
         X509_set_pubkey(cert, key) == 1);
  X509_NAME* name = X509_get_subject_name(cert);
  assert(X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                    reinterpret_cast<const unsigned char*>("crossdesk-test"),
                                    -1, -1, 0) == 1 &&
         X509_set_issuer_name(cert, name) == 1 && X509_sign(cert, key, EVP_sha256()) > 0);
  BIO* bio = BIO_new(BIO_s_mem());
  assert(bio && PEM_write_bio_X509(bio, cert) == 1);
  char* data = nullptr;
  const long size = BIO_get_mem_data(bio, &data);
  std::string result(data, static_cast<size_t>(size));
  BIO_free(bio); X509_free(cert); EVP_PKEY_free(key);
  return result;
}

#define CHECK(value) do { \
  if (!(value)) { std::cerr << "FAIL: " #value << " at line " << __LINE__ << '\\n'; return 1; } \
} while (false)
}  // namespace

int main() {
  const std::string host = "signal.example.test";
  constexpr int port = 443;
  const std::string pem = MakeCertificate();
  const auto root = std::filesystem::temp_directory_path() /
      ("crossdesk-config-center-cert-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto path = root / "config.ini";
  std::error_code ec;
  std::filesystem::create_directories(root);

  {
    crossdesk::SelfHostedProfileStore routes(
        crossdesk::SelfHostedProfileStore::DefaultPathForConfig(path.string()));
    crossdesk::ConfigCenter config(path.string());
    CHECK(config.SetServerEndpoint(host, port) == 0);
    CHECK(config.SetSelfHosted(true) == 0);
    CHECK(config.SetLanguage(crossdesk::ConfigCenter::LANGUAGE::CHINESE) == 0);
    CHECK(config.RepairSharedSignalCertificate(host, port, pem) == 0);
    CHECK(config.SharedSignalCertificate(host, port) == pem);
    CHECK(routes.UpsertProfile("", "Primary", host, "443") ==
          crossdesk::SelfHostedProfileStore::ValidationResult::Ok);
    CHECK(routes.UpsertProfile("", "Backup", "backup.example.test/ws", "8443") ==
          crossdesk::SelfHostedProfileStore::ValidationResult::Ok);
    CHECK(routes.SetProfileCertificate(routes.Profiles().back().id, pem,
                                       "user-store-backup"));
    CHECK(routes.SetProfileCertificate(routes.Profiles().front().id, pem,
                                       "user-store-primary"));
    const auto inbound = config.InboundSelfHostedProfiles();
    CHECK(inbound.size() == 2);
    CHECK(inbound[0].ca_certificate == pem);
    CHECK(inbound[1].host == "backup.example.test/ws");
    CHECK(inbound[1].ca_certificate == pem);
    const auto roundtrip_path = root / "roundtrip.ini";
    crossdesk::ConfigCenter roundtrip(roundtrip_path.string());
    CHECK(roundtrip.ApplySharedHostConfig(config.ExportSharedHostConfig()) == 0);
    const auto provisioned = roundtrip.InboundSelfHostedProfiles();
    CHECK(provisioned.size() == 2 && provisioned[0].ca_certificate == pem);
    CHECK(config.RepairSharedSignalCertificate(host, port, MakeCertificate()) != 0);
    CHECK(config.RepairSharedSignalCertificate("other.example.test", port, pem) != 0);
    CHECK(config.RepairSharedSignalCertificate(host, port, "not-a-certificate") != 0);
    CHECK(crossdesk::ConfigCenter::SharedSignalCertificateFromHostConfig(
              config.ExportSharedHostConfig(), host, port) == pem);
    CHECK(config.MarkSharedSignalCertificateRemoved(host, port) == 0);
    CHECK(config.SharedSignalCertificate(host, port).empty());
  }
  {
    crossdesk::ConfigCenter reloaded(path.string(), crossdesk::ConfigCenter::LoadMode::ReadOnly);
    CHECK(reloaded.GetLanguage() == crossdesk::ConfigCenter::LANGUAGE::CHINESE);
    CHECK(reloaded.SharedSignalCertificate(host, port).empty());
    CHECK(reloaded.RepairSharedSignalCertificate(host, port, pem) != 0);
  }

  const auto legacy_root = root / "legacy";
  std::filesystem::create_directories(legacy_root);
  const auto legacy_path = legacy_root / "legacy.ini";
  {
    crossdesk::ConfigCenter legacy(legacy_path.string());
    CHECK(legacy.SetServerEndpoint(host, port) == 0);
    CHECK(legacy.SetSelfHosted(true) == 0);
    CHECK(legacy.SharedSignalCertificate(host, port).empty());
    const auto migrated = legacy.InboundSelfHostedProfiles();
    CHECK(migrated.size() == 1 && migrated.front().host == host &&
          migrated.front().port == port);
    CHECK(legacy.RepairSharedSignalCertificate(host, port, pem) == 0);
    CHECK(legacy.SharedSignalCertificate(host, port) == pem);
  }

  const auto binding = [&](const std::string& route, const std::string& value) {
    return "[Settings]\nself_hosted_ca_certificate=" +
        nlohmann::json{{"host", route}, {"port", port}, {"pem", value}}.dump() + "\n";
  };
  const std::string good = binding(host, pem);
  const std::string empty = binding(host, "");
  const std::string wrong_route = binding("other.example.test", "bad");
  CHECK(crossdesk::ConfigCenter::SharedSignalCertificateFromHostConfig(good, host, port) == pem);
  CHECK(crossdesk::ConfigCenter::SharedSignalCertificateFromHostConfig(empty, host, port).empty());
  CHECK(crossdesk::ConfigCenter::SharedSignalCertificateFromHostConfig(wrong_route, host, port).empty());

  std::filesystem::remove_all(root, ec);
  std::cout << "config_center_certificate_test: PASS\n";
  return 0;
}
