#ifdef NDEBUG
#undef NDEBUG
#endif

#include <atomic>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "config_center/custom_patch_version.h"
#include "updater/update_core.h"
#include "version_checker/update_checker.h"

namespace {

#define CHECK(condition)                                                        \
  do {                                                                          \
    if (!(condition)) {                                                         \
      std::cerr << "FAIL: " << #condition << " at line " << __LINE__ << '\n'; \
      return 1;                                                                 \
    }                                                                           \
  } while (false)

std::string Read(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) throw std::runtime_error("cannot read manifest: " + path.string());
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

bool Rejects(const std::string& envelope, const std::string& key,
             const std::string& platform, const std::string& current) {
  try {
    (void)crossdesk::updater::VerifyEnvelope(envelope, key, platform, current);
    return false;
  } catch (const std::exception&) {
    return true;
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2 || argc > 3) {
    std::cerr << "usage: sp_update_chain_test <production-version.json> [--download]\n";
    return 2;
  }
  const bool download = argc == 3 && std::string(argv[2]) == "--download";
  if (argc == 3 && !download) {
    std::cerr << "unknown option: " << argv[2] << '\n';
    return 2;
  }

  try {
    const auto manifest_text = Read(argv[1]);
    const auto manifest = nlohmann::json::parse(manifest_text);
    const auto platform = crossdesk::updater::PlatformKey(
        std::filesystem::absolute(argv[0]));
    CHECK(!platform.empty());
    const auto envelope = crossdesk::updater::SignedDownload(manifest.dump(), platform);
    CHECK(!envelope.empty());

    // The production artifact must be signed by the pinned SP key and newer than 1.0.5.
    const auto artifact = crossdesk::updater::VerifyEnvelope(
        envelope, crossdesk::updater::SpPublicKey(), platform, "1.0.5");
    CHECK(artifact.channel == "crossdesk-sp");
    CHECK(artifact.version == crossdesk::updater::SpVersion());
    CHECK(artifact.platform == platform);
    CHECK(artifact.package_version == crossdesk::updater::PackageVersion());
    CHECK(artifact.url == crossdesk::updater::DownloadUrl(manifest.dump(), platform,
                                                          artifact.version));

    // Version gates: equal and newer installed versions must not downgrade.
    CHECK(Rejects(envelope, crossdesk::updater::SpPublicKey(), platform, artifact.version));
    CHECK(Rejects(envelope, crossdesk::updater::SpPublicKey(), platform, "999.999.999"));

    // The signature and platform are independently trusted-boundary checks.
    auto tampered = nlohmann::json::parse(envelope);
    auto signature = tampered.at("signature").get<std::string>();
    signature.back() = signature.back() == '0' ? '1' : '0';
    tampered["signature"] = signature;
    CHECK(Rejects(tampered.dump(), crossdesk::updater::SpPublicKey(), platform, "1.0.5"));
    CHECK(Rejects(envelope, crossdesk::updater::SpPublicKey(),
                  platform == "windows-x64" ? "windows-x86" : "windows-x64", "1.0.5"));

    if (download) {
      for (const std::string installed : {std::string("1.0.5"), artifact.version}) {
        crossdesk::UpdateChecker checker(installed);
        checker.Poll();
        CHECK(checker.status() == crossdesk::UpdateChecker::Status::Checking);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
        while (!checker.Poll() && std::chrono::steady_clock::now() < deadline)
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(checker.latest() && checker.latest()->update_envelope == envelope);
        CHECK(checker.update_available() == (installed != artifact.version));
      }
      const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
      const auto destination = std::filesystem::temp_directory_path() /
                              ("crossdesk-sp-update-chain-" + std::to_string(nonce) + ".pkg");
      std::atomic<int> progress{0};
      std::atomic<bool> cancel{false};
      crossdesk::updater::DownloadPackage(artifact, destination, progress, cancel);
      CHECK(progress == 100);
      crossdesk::updater::VerifyPackage(destination, artifact);
      std::error_code ec;
      std::filesystem::remove(destination, ec);
      CHECK(!ec);
    }

    std::cout << "sp_update_chain_test: PASS (" << artifact.version << ", " << platform
              << (download ? ", downloaded" : ", no download") << ")\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
