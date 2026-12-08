#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include "config_center/self_hosted_profiles.h"

namespace {

struct CertificateFixture {
  std::string pem;
  std::string der;
};

CertificateFixture MakeCertificate() {
  CertificateFixture result;
  EVP_PKEY_CTX* key_context = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
  assert(key_context);
  assert(EVP_PKEY_keygen_init(key_context) == 1);
  assert(EVP_PKEY_CTX_set_rsa_keygen_bits(key_context, 1024) == 1);
  EVP_PKEY* key = nullptr;
  assert(EVP_PKEY_keygen(key_context, &key) == 1);
  EVP_PKEY_CTX_free(key_context);

  X509* cert = X509_new();
  assert(cert);
  assert(X509_set_version(cert, 2) == 1);
  assert(ASN1_INTEGER_set(X509_get_serialNumber(cert), 1) == 1);
  assert(X509_gmtime_adj(X509_get_notBefore(cert), 0));
  assert(X509_gmtime_adj(X509_get_notAfter(cert), 86400));
  assert(X509_set_pubkey(cert, key) == 1);
  X509_NAME* subject = X509_get_subject_name(cert);
  assert(X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_ASC,
                                    reinterpret_cast<const unsigned char*>("crossdesk-test"),
                                    -1, -1, 0) == 1);
  assert(X509_set_issuer_name(cert, subject) == 1);
  assert(X509_sign(cert, key, EVP_sha256()) > 0);

  BIO* pem_bio = BIO_new(BIO_s_mem());
  assert(pem_bio && PEM_write_bio_X509(pem_bio, cert) == 1);
  char* pem_data = nullptr;
  const long pem_size = BIO_get_mem_data(pem_bio, &pem_data);
  result.pem.assign(pem_data, static_cast<size_t>(pem_size));
  BIO_free(pem_bio);

  const int der_size = i2d_X509(cert, nullptr);
  assert(der_size > 0);
  result.der.resize(static_cast<size_t>(der_size));
  unsigned char* der_data = reinterpret_cast<unsigned char*>(result.der.data());
  assert(i2d_X509(cert, &der_data) == der_size);
  X509_free(cert);
  EVP_PKEY_free(key);
  return result;
}

#define CHECK(condition)                                                        \
  do {                                                                          \
    if (!(condition)) {                                                         \
      std::cerr << "FAIL: " << #condition << " at line " << __LINE__ << '\n'; \
      return 1;                                                                 \
    }                                                                           \
  } while (false)

}  // namespace

int main() {
  const auto fixture = MakeCertificate();
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto storage = std::filesystem::temp_directory_path() /
                        ("crossdesk-sp-certificate-test-" + std::to_string(nonce) + ".json");
  std::error_code ec;
  std::filesystem::remove(storage, ec);

  crossdesk::SelfHostedProfileStore store(storage);
  CHECK(store.UpsertProfile("", "Primary", "Example.com/ws", "443") ==
        crossdesk::SelfHostedProfileStore::ValidationResult::Ok);
  CHECK(store.Profiles().size() == 1);
  const std::string first_id = store.Profiles().front().id;
  CHECK(store.SetProfileCertificate(first_id, fixture.pem, "C:/certs/primary.pem"));
  CHECK(store.Profiles().front().ca_certificate == fixture.pem);
  CHECK(store.Profiles().front().ca_certificate_source == "C:/certs/primary.pem");
  CHECK(store.CertificateForEndpoint("EXAMPLE.COM/ws", 443) == fixture.pem);

  crossdesk::SelfHostedProfileStore reloaded(storage);
  CHECK(reloaded.Load());
  CHECK(reloaded.Profiles().size() == 1);
  CHECK(reloaded.Profiles().front().ca_certificate == fixture.pem);
  CHECK(reloaded.Profiles().front().ca_certificate_source == "C:/certs/primary.pem");
  CHECK(reloaded.SetProfileCertificate(first_id, fixture.der, "C:/certs/reimported.crt"));
  CHECK(reloaded.Profiles().front().ca_certificate == fixture.pem);
  CHECK(reloaded.Profiles().front().ca_certificate_source == "C:/certs/reimported.crt");

  const auto before_bad = reloaded.Profiles().front().ca_certificate;
  CHECK(!reloaded.SetProfileCertificate(first_id, std::string("bad-der")));
  CHECK(reloaded.Profiles().front().ca_certificate == before_bad);
  CHECK(!reloaded.SetProfileCertificate(first_id, fixture.der + std::string("x")));
  CHECK(reloaded.Profiles().front().ca_certificate == before_bad);
  CHECK(!reloaded.SetProfileCertificate(first_id, fixture.pem + "PRIVATE KEY"));
  CHECK(reloaded.Profiles().front().ca_certificate == before_bad);

  std::string second_id;
  CHECK(reloaded.UpsertProfile("", "Second", "example.com/ws", "443", &second_id) ==
        crossdesk::SelfHostedProfileStore::ValidationResult::Ok);
  CHECK(second_id != first_id);
  CHECK(reloaded.FindProfile(second_id)->ca_certificate == fixture.pem);
  CHECK(reloaded.FindProfile(second_id)->ca_certificate_source == "C:/certs/reimported.crt");
  CHECK(reloaded.SetProfileCertificate(first_id, ""));
  CHECK(reloaded.FindProfile(first_id)->ca_certificate.empty());
  CHECK(reloaded.FindProfile(first_id)->ca_certificate_source.empty());
  CHECK(reloaded.FindProfile(second_id)->ca_certificate.empty());
  CHECK(reloaded.SetProfileCertificate(second_id, fixture.pem, "D:/certs/alias.pem"));
  CHECK(reloaded.FindProfile(first_id)->ca_certificate == fixture.pem);
  CHECK(reloaded.FindProfile(second_id)->ca_certificate == fixture.pem);
  CHECK(reloaded.FindProfile(first_id)->ca_certificate_source == "D:/certs/alias.pem");

  CHECK(reloaded.UpsertProfile(first_id, "Moved", "example.com/Other", "444") ==
        crossdesk::SelfHostedProfileStore::ValidationResult::Ok);
  CHECK(reloaded.FindProfile(first_id)->ca_certificate.empty());
  CHECK(reloaded.FindProfile(second_id)->ca_certificate == fixture.pem);
  CHECK(reloaded.UpsertProfile(first_id, "Moved again", "example.com/WS", "443") ==
        crossdesk::SelfHostedProfileStore::ValidationResult::Ok);
  CHECK(reloaded.FindProfile(first_id)->ca_certificate.empty());
  CHECK(reloaded.FindProfile(first_id)->ca_certificate_source.empty());
  CHECK(reloaded.CertificateForEndpoint("example.com/WS", 443).empty());
  CHECK(reloaded.SetProfileCertificate(first_id, ""));
  CHECK(reloaded.FindProfile(second_id)->ca_certificate == fixture.pem);

  // A legacy GUI snapshot can leave the companion binding blank. Reopening
  // that profile must allow the normal attach/import path to repair it.
  {
    std::ofstream legacy(storage, std::ios::binary | std::ios::trunc);
    legacy << R"({"version":1,"active_profile_id":"fixture-primary","profiles":[{"id":"fixture-primary","name":"Primary","host":"example.com/ws","port":443,"ca_certificate":""}]})";
  }
  crossdesk::SelfHostedProfileStore repaired(storage);
  CHECK(repaired.Load());
  CHECK(repaired.CertificateForEndpoint("example.com/ws", 443).empty());
  CHECK(repaired.SetProfileCertificate("fixture-primary", fixture.pem));
  crossdesk::SelfHostedProfileStore repaired_reload(storage);
  CHECK(repaired_reload.Load());
  CHECK(repaired_reload.CertificateForEndpoint("EXAMPLE.COM/ws", 443) == fixture.pem);
  CHECK(repaired_reload.Profiles().front().ca_certificate_source.empty());

  // Invalid persisted CA material is rejected without exposing it as usable.
  {
    std::ofstream invalid(storage, std::ios::binary | std::ios::trunc);
    invalid << R"({"version":1,"profiles":[{"id":"bad","name":"Bad","host":"example.com","port":443,"ca_certificate":"not-a-certificate"}]})";
  }
  crossdesk::SelfHostedProfileStore invalid_store(storage);
  CHECK(!invalid_store.Load());
  CHECK(invalid_store.Profiles().empty());

  std::filesystem::remove(storage, ec);
  std::cout << "sp_certificate_test: PASS\n";
  return 0;
}
