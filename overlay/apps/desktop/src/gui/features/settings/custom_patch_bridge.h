#ifndef CROSSDESK_GUI_FEATURES_SETTINGS_CUSTOM_PATCH_BRIDGE_H_
#define CROSSDESK_GUI_FEATURES_SETTINGS_CUSTOM_PATCH_BRIDGE_H_

#include <chrono>
#include <atomic>
#include <functional>
#include <memory>
#include <string>

#include "config_center/config_center.h"
#include "config_center/self_hosted_profiles.h"
#include "crossdesk_ui.h"
#include "features/file_transfer/transfer_wave_dismissal.h"

namespace asio { class thread_pool; }

namespace crossdesk {

// Encapsulates multi-profile self-hosted management and one-click file transfer
// notification dismissal outside GuiApplication's main translation unit so
// upstream updates rarely conflict with custom functionality.
class CustomPatchBridge {
 public:
  struct ProfileActionHooks {
    std::function<bool()> is_switching_busy;
    std::function<bool()> publish_and_apply;
    std::function<void()> sync_ui_draft;
    std::function<bool()> publish_inventory;
  };

  CustomPatchBridge();
  ~CustomPatchBridge();

  void Initialize(ConfigCenter& config);

  void SyncWindowModels(
      const slint::ComponentHandle<ui::MainWindow>& main_window,
      const slint::ComponentHandle<ui::MainWindow>& wall_window,
      const ConfigCenter& config,
      const char* raw_self_hosted_identity,
      bool sync_settings_draft = false);

  slint::SharedString HandleProfileAction(
      ConfigCenter& config,
      int language_index,
      const std::string& op,
      const std::string& id,
      const std::string& name,
      const std::string& host,
      const std::string& port,
      const ProfileActionHooks& hooks);

  slint::SharedString SetProfileCertificate(
      int language_index, const std::string& id, const std::string& path);

  void ApplyFileTransferNotificationStrings(
      const slint::ComponentHandle<ui::FileTransferNotification>& window,
      int language_index) const;

  void ApplyClipboardNotificationStrings(
      const slint::ComponentHandle<ui::ClipboardFileNotification>& window,
      int language_index) const;

  // Starts bounded probes for saved endpoints. Results are discarded when a
  // newer profile snapshot is published.
  void ProbeSavedEndpoints();

  static std::string FormatSharedSelfHostedId(const char* raw_identity);

  SelfHostedProfileStore& store() { return store_; }
  const SelfHostedProfileStore& store() const { return store_; }

  transfer_notification::WaveDismissal& wave_dismissal() {
    return wave_dismissal_;
  }

  bool MuteTransferNotifications() const {
    return store_.MuteTransferNotifications();
  }

  bool SetMuteTransferNotifications(
      bool muted,
      const slint::ComponentHandle<ui::MainWindow>& main_window,
      const slint::ComponentHandle<ui::MainWindow>& wall_window);

 private:
  SelfHostedProfileStore store_;
  transfer_notification::WaveDismissal wave_dismissal_;
  std::shared_ptr<slint::VectorModel<ui::SelfHostedProfileEntry>> model_;
  std::string last_signature_;
  std::unique_ptr<asio::thread_pool> probe_workers_;
  std::shared_ptr<std::atomic<uint64_t>> probe_generation_ =
      std::make_shared<std::atomic<uint64_t>>(0);
  bool storage_healthy_ = true;
};

}  // namespace crossdesk

#endif  // CROSSDESK_GUI_FEATURES_SETTINGS_CUSTOM_PATCH_BRIDGE_H_
