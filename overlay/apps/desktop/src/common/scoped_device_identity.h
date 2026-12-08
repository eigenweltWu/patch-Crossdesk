#ifndef CROSSDESK_SCOPED_DEVICE_IDENTITY_H_
#define CROSSDESK_SCOPED_DEVICE_IDENTITY_H_

#include "history_server_endpoint.h"

#include <openssl/sha.h>

#include <array>
#include <string>

#include "credential_store.h"

namespace crossdesk::scoped_device_identity {

enum class Status { Missing, Loaded, Error };

inline std::string Key(const std::string& host, int port) {
  const auto endpoint = HistoryServerEndpoint(host, port);
  std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
  SHA256(reinterpret_cast<const unsigned char*>(endpoint.data()), endpoint.size(),
         digest.data());
  constexpr char hex[] = "0123456789abcdef";
  std::string result;
  result.reserve(SHA256_DIGEST_LENGTH * 2);
  for (const auto byte : digest) {
    result.push_back(hex[byte >> 4]);
    result.push_back(hex[byte & 0x0f]);
  }
  return result;
}

inline std::string Target(const std::string& key) {
  return "CrossDesk/self-hosted/" + key;
}

inline bool ValidIdentity(const std::string& identity) {
  if ((identity.size() != 9 && identity.size() != 16) ||
      identity.find('\0') != std::string::npos)
    return false;
  for (size_t index = 0; index < 9; ++index)
    if (identity[index] < '0' || identity[index] > '9') return false;
  if (identity.size() == 9) return true;
  if (identity[9] != '@') return false;
  for (size_t index = 10; index < identity.size(); ++index)
    if (identity[index] == '@' || identity[index] < 0x21 || identity[index] > 0x7e)
      return false;
  return true;
}

inline Status Load(const std::string& key, credential_store::Secret& result) {
  if (key.empty()) return Status::Error;
  bool missing = false;
  if (!credential_store::Load(credential_store::Purpose::Connection,
                              Target(key), result, &missing))
    return missing ? Status::Missing : Status::Error;
  return ValidIdentity(result.text) ? Status::Loaded : Status::Error;
}

inline bool Save(const std::string& key, const std::string& identity) {
  if (key.empty() || !ValidIdentity(identity) ||
      !credential_store::Available(credential_store::Purpose::Connection))
    return false;
  credential_store::Secret value;
  value.text = identity;
  return credential_store::Save(credential_store::Purpose::Connection,
                                Target(key), value);
}

}  // namespace crossdesk::scoped_device_identity

#endif  // CROSSDESK_SCOPED_DEVICE_IDENTITY_H_
