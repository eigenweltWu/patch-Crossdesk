#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>

#include "common/scoped_device_identity.h"

namespace {

struct Cleanup {
  std::string legacy;
  std::string a;
  std::string b;
  ~Cleanup() {
    using crossdesk::credential_store::Purpose;
    crossdesk::credential_store::Remove(Purpose::Connection, legacy);
    crossdesk::credential_store::Remove(Purpose::Connection, a);
    crossdesk::credential_store::Remove(Purpose::Connection, b);
  }
};

#define CHECK(condition) \
  do { \
    if (!(condition)) { \
      std::cerr << "FAIL: " << #condition << " at line " << __LINE__ << '\n'; \
      return 1; \
    } \
  } while (false)

}  // namespace

int main() {
  using crossdesk::credential_store::Purpose;
  using crossdesk::credential_store::Secret;
  using crossdesk::scoped_device_identity::Status;

  if (!crossdesk::credential_store::Available(Purpose::Connection)) {
    std::cout << "sp_scoped_identity_test: SKIP (connection credential backend unavailable)\n";
    return 0;
  }

  const auto nonce = static_cast<std::uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
  Cleanup names{
      "CrossDesk/self-hosted/legacy-owner-a-" + std::to_string(nonce),
      "CrossDesk/self-hosted/" + crossdesk::scoped_device_identity::Key(
          "Endpoint-A-" + std::to_string(nonce) + ".test/ws", 443),
      "CrossDesk/self-hosted/" + crossdesk::scoped_device_identity::Key(
          "Endpoint-B-" + std::to_string(nonce) + ".test/ws", 8443)};

  // A legacy/unscoped owner must never satisfy a lookup for the active B route.
  Secret legacy_value;
  legacy_value.text = "111111111@L12345";
  CHECK(crossdesk::credential_store::Save(Purpose::Connection, names.legacy, legacy_value));

  Secret a_value;
  a_value.text = "222222222@A12345";
  CHECK(crossdesk::scoped_device_identity::Save(
      names.a.substr(std::string("CrossDesk/self-hosted/").size()), a_value.text));
  Secret b_value;
  b_value.text = "333333333@B12345";
  CHECK(crossdesk::scoped_device_identity::Save(
      names.b.substr(std::string("CrossDesk/self-hosted/").size()), b_value.text));

  // New Secret objects model a fresh process and prove values do not bleed on switch.
  Secret loaded;
  CHECK(crossdesk::scoped_device_identity::Key("Example.test/Stream", 443) ==
        crossdesk::scoped_device_identity::Key("example.test/Stream", 443));
  CHECK(crossdesk::scoped_device_identity::Key("example.test/Stream", 443) !=
        crossdesk::scoped_device_identity::Key("example.test/stream", 443));
  CHECK(crossdesk::scoped_device_identity::Load(
            names.a.substr(std::string("CrossDesk/self-hosted/").size()), loaded) ==
        Status::Loaded);
  CHECK(loaded.text == a_value.text);
  loaded.text.clear();
  CHECK(crossdesk::scoped_device_identity::Load(
            names.b.substr(std::string("CrossDesk/self-hosted/").size()), loaded) ==
        Status::Loaded);
  CHECK(loaded.text == b_value.text);
  CHECK(crossdesk::scoped_device_identity::Load(
            crossdesk::scoped_device_identity::Key("active-b.test", 9443), loaded) ==
        Status::Missing);

  Secret malformed;
  malformed.text = "not-a-device-identity";
  CHECK(crossdesk::credential_store::Save(Purpose::Connection, names.a, malformed));
  CHECK(crossdesk::scoped_device_identity::Load(
            names.a.substr(std::string("CrossDesk/self-hosted/").size()), loaded) ==
        Status::Error);

  CHECK(crossdesk::credential_store::Remove(Purpose::Connection, names.a));
  CHECK(crossdesk::credential_store::Remove(Purpose::Connection, names.a));
  CHECK(crossdesk::scoped_device_identity::Load(
            names.a.substr(std::string("CrossDesk/self-hosted/").size()), loaded) ==
        Status::Missing);

  std::cout << "sp_scoped_identity_test: PASS\n";
  return 0;
}
