// Asio selects Winsock2 before the desktop and Slint headers include windows.h.
#include "features/settings/connection_probe.h"
#include "features/settings/custom_patch_bridge.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <vector>

#include "common/filesystem_utf8.h"
#include "localization.h"
#include "ui/model_update.h"

namespace crossdesk {
namespace {

slint::SharedString ToShared(std::string_view text) {
  return slint::SharedString(text);
}

const char* SelectLocalized(int language_index, const char* zh_hans,
                            const char* zh_hant, const char* en,
                            const char* ru) {
  const int lang = localization::detail::ClampLanguageIndex(language_index);
  if (lang == 0) return zh_hans;
  if (lang == 3) return zh_hant;
  if (lang == 2) return ru;
  return en;
}

}  // namespace

CustomPatchBridge::CustomPatchBridge()
    : model_(
          std::make_shared<slint::VectorModel<ui::SelfHostedProfileEntry>>()) {}

CustomPatchBridge::~CustomPatchBridge() {
  ++*probe_generation_;
  if (probe_workers_) probe_workers_->stop();
}

void CustomPatchBridge::Initialize(ConfigCenter& config) {
  store_.SetStoragePath(
      SelfHostedProfileStore::DefaultPathForConfig(config.GetConfigPath()));
  std::error_code ec;
  const bool exists = std::filesystem::exists(store_.StoragePath(), ec) && !ec;
  storage_healthy_ = !ec && (!exists || store_.Load());
  if (!storage_healthy_) {
    // Preserve the unreadable file; never synthesize profiles over it.
    last_signature_.clear();
    return;
  }
  if (!exists || config.IsSelfHosted())
    store_.SyncWithConfiguredEndpoint(config.GetSignalServerHost(),
                                      config.GetSignalServerPort(),
                                      config.IsSelfHosted());
  if (const auto* active = store_.ActiveProfile()) {
    if (config.GetSignalServerHost().empty() ||
        config.GetSignalServerPort() <= 0) {
      config.SetServerEndpoint(active->host, active->port);
    }
  }
  last_signature_.clear();
}

std::string CustomPatchBridge::FormatSharedSelfHostedId(
    const char* raw_identity) {
  if (!raw_identity || raw_identity[0] == '\0') return {};
  const char* at = std::strchr(raw_identity, '@');
  const std::string digits =
      at ? std::string(raw_identity, static_cast<size_t>(at - raw_identity))
         : std::string(raw_identity);
  if (digits.size() == 9) {
    return digits.substr(0, 3) + " " + digits.substr(3, 3) + " " +
           digits.substr(6, 3);
  }
  return digits;
}

void CustomPatchBridge::SyncWindowModels(
    const slint::ComponentHandle<ui::MainWindow>& main_window,
    const slint::ComponentHandle<ui::MainWindow>& wall_window,
    const ConfigCenter& config, const char* raw_self_hosted_identity,
    bool sync_settings_draft) {
  const auto* active = store_.ActiveProfile();
  const std::string active_id = active ? active->id : std::string{};
  const std::string active_name = active ? active->DisplayName() : std::string{};
  const std::string formatted_id =
      FormatSharedSelfHostedId(raw_self_hosted_identity);
  const bool show_notifications = !store_.MuteTransferNotifications();
  const bool self_hosted = config.IsSelfHosted();

  std::string signature = active_id + "|" + formatted_id + "|" +
                          (self_hosted ? "1" : "0") + "|" +
                          (show_notifications ? "1" : "0");
  for (const auto& item : store_.Profiles()) {
    signature += "\n" + item.id + "\t" + item.name + "\t" + item.host + ":" +
                 std::to_string(item.port) + (item.ca_certificate.empty() ? "\t0" : "\t1") +
                 "\t" + item.ca_certificate_source;
  }

  const bool signature_changed = signature != last_signature_;
  if (!sync_settings_draft && !signature_changed) {
    return;
  }
  last_signature_ = std::move(signature);

  if (signature_changed || model_->row_count() != int(store_.Profiles().size())) {
    std::vector<ui::SelfHostedProfileEntry> rows;
    rows.reserve(store_.Profiles().size());
    for (const auto& item : store_.Profiles()) {
      ui::SelfHostedProfileEntry entry{};
      entry.id = ToShared(item.id);
      entry.name = ToShared(item.DisplayName());
      entry.host = ToShared(item.host);
      entry.port = ToShared(std::to_string(item.port));
      entry.endpoint = ToShared(item.EndpointText());
      entry.active = (item.id == active_id);
      entry.latency_status = ToShared("pending");
      entry.certificate_status = ToShared(
          item.ca_certificate.empty() ? "none" : "ready");
      entry.certificate_source = ToShared(item.ca_certificate_source);
      entry.latency_ms_value = 0;
      rows.push_back(std::move(entry));
    }
    ui::UpdateModelRows(*model_, std::move(rows));
  }
  if (signature_changed) ProbeSavedEndpoints();

  const auto shared_id = ToShared(formatted_id);
  const auto active_label = ToShared(active_name);
  const std::string endpoint_host =
      active ? active->host : config.GetSignalServerHost();
  const int endpoint_port =
      active ? active->port : config.GetSignalServerPort();
  const auto host_text = ToShared(endpoint_host);
  const auto port_text = endpoint_port > 0
                             ? ToShared(std::to_string(endpoint_port))
                             : slint::SharedString{};

  for (const auto* window_ptr : {&main_window, &wall_window}) {
    if (!window_ptr) continue;
    const auto& window = *window_ptr;
    window->set_self_hosted_profiles(model_);
    window->set_active_self_hosted_name(active_label);
    window->set_shared_self_hosted_id(shared_id);
    if (sync_settings_draft || !window->get_settings_open()) {
      window->set_show_file_transfer_notification(show_notifications);
      window->set_self_hosted_enabled(self_hosted);
      window->set_server_host(host_text);
      window->set_server_port(port_text);
    }
  }
}

void CustomPatchBridge::ProbeSavedEndpoints() {
  const auto generation = probe_generation_->fetch_add(1) + 1;
  if (store_.Profiles().empty()) return;
  if (!probe_workers_) probe_workers_ = std::make_unique<asio::thread_pool>(4);
  std::weak_ptr<slint::VectorModel<ui::SelfHostedProfileEntry>> weak_model = model_;
  for (int i = 0; i < model_->row_count(); ++i) {
    auto row = model_->row_data(i);
    if (!row) continue;
    row->latency = slint::SharedString{};
    row->latency_status = ToShared("pending");
    model_->set_row_data(i, *row);
    const auto& profile = store_.Profiles().at(static_cast<size_t>(i));
    asio::post(*probe_workers_, [generation, token = probe_generation_, weak_model, i,
                                 id = profile.id, host = profile.host, port = profile.port] {
      if (generation != token->load()) return;
      int elapsed = 0;
      const bool ok = settings::ProbeEndpoint(host, port, &elapsed);
      if (generation != token->load()) return;
      slint::invoke_from_event_loop([generation, token, weak_model, i, id, ok, elapsed] {
        if (generation != token->load()) return;
        if (auto model = weak_model.lock()) {
          auto row = model->row_data(i);
          if (!row || std::string(row->id) != id) return;
          row->latency_status = ToShared(ok ? "ok" : "failed");
          row->latency = ok ? ToShared(std::to_string(elapsed)) : slint::SharedString{};
          row->latency_ms_value = ok ? elapsed : 0;
          model->set_row_data(i, *row);
        }
      });
    });
  }
}

slint::SharedString CustomPatchBridge::HandleProfileAction(
    ConfigCenter& config, int language_index, const std::string& op,
    const std::string& id, const std::string& name, const std::string& host,
    const std::string& port, const ProfileActionHooks& hooks) {
  if (!storage_healthy_) return ToShared(localization::self_hosted_save_failed[
      localization::detail::ClampLanguageIndex(language_index)]);
  const int lang =
      localization::detail::ClampLanguageIndex(language_index);
  const auto busy = [&]() {
    return hooks.is_switching_busy && hooks.is_switching_busy();
  };
  const auto commit = [&]() -> slint::SharedString {
    last_signature_.clear();
    if (hooks.publish_and_apply && !hooks.publish_and_apply()) {
      return ToShared(localization::self_hosted_save_failed[lang]);
    }
    if (hooks.sync_ui_draft) hooks.sync_ui_draft();
    return {};
  };

  if (op == "select-official") {
    if (busy()) return ToShared(localization::console_settings_busy[lang]);
    if (config.SetSelfHosted(false) != 0) {
      return ToShared(localization::self_hosted_save_failed[lang]);
    }
    return commit();
  }

  if (op == "select") {
    if (busy()) return ToShared(localization::console_settings_busy[lang]);
    const auto* target = store_.FindProfile(id);
    if (!target || !store_.SetActiveProfileId(id)) {
      return ToShared(localization::self_hosted_save_failed[lang]);
    }
    if (config.SetServerEndpoint(target->host, target->port) != 0 ||
        config.SetSelfHosted(true) != 0) {
      return ToShared(localization::self_hosted_save_failed[lang]);
    }
    return commit();
  }

  if (op == "save" || op == "save-and-use") {
    if ((op == "save-and-use" || (config.IsSelfHosted() && id == store_.ActiveProfileId())) && busy()) {
      return ToShared(localization::console_settings_busy[lang]);
    }
    std::string saved_id;
    const auto validation =
        store_.UpsertProfile(id, name, host, port, &saved_id);
    if (validation == SelfHostedProfileStore::ValidationResult::InvalidAddress) {
      return ToShared(localization::self_hosted_address_invalid[lang]);
    }
    if (validation == SelfHostedProfileStore::ValidationResult::InvalidPort) {
      return ToShared(localization::self_hosted_port_invalid[lang]);
    }
    if (validation != SelfHostedProfileStore::ValidationResult::Ok) {
      return ToShared(localization::self_hosted_save_failed[lang]);
    }

    const auto* saved = store_.FindProfile(saved_id);
    if (!saved) return ToShared(localization::self_hosted_save_failed[lang]);

    if (op == "save-and-use") {
      store_.SetActiveProfileId(saved_id);
      if (config.SetServerEndpoint(saved->host, saved->port) != 0 ||
          config.SetSelfHosted(true) != 0) {
        return ToShared(localization::self_hosted_save_failed[lang]);
      }
      return commit();
    }

    const bool affects_active =
        (store_.ActiveProfileId() == saved_id) ||
        config.GetSignalServerHost().empty();
    if (affects_active) {
      if (config.IsSelfHosted() && busy() &&
          (saved->host != config.GetSignalServerHost() ||
           saved->port != config.GetSignalServerPort())) {
        return ToShared(localization::console_settings_busy[lang]);
      }
      if (config.SetServerEndpoint(saved->host, saved->port) != 0) {
        return ToShared(localization::self_hosted_save_failed[lang]);
      }
      if (config.IsSelfHosted()) {
        return commit();
      }
    }
    last_signature_.clear();
    if (hooks.sync_ui_draft) hooks.sync_ui_draft();
    if (hooks.publish_inventory && !hooks.publish_inventory())
      return ToShared(localization::self_hosted_save_failed[lang]);
    return {};
  }

  if (op == "delete") {
    const bool deleting_active =
        config.IsSelfHosted() && (store_.ActiveProfileId() == id);
    if (deleting_active && busy()) {
      return ToShared(localization::console_settings_busy[lang]);
    }
    if (!store_.DeleteProfile(id)) {
      return ToShared(localization::self_hosted_save_failed[lang]);
    }
    if (const auto* next = store_.ActiveProfile()) {
      if (config.SetServerEndpoint(next->host, next->port) != 0) {
        return ToShared(localization::self_hosted_save_failed[lang]);
      }
    } else if (config.IsSelfHosted()) {
      if (config.SetSelfHosted(false) != 0) {
        return ToShared(localization::self_hosted_save_failed[lang]);
      }
    }
    if (deleting_active) {
      return commit();
    }
    last_signature_.clear();
    if (hooks.sync_ui_draft) hooks.sync_ui_draft();
    if (hooks.publish_inventory && !hooks.publish_inventory())
      return ToShared(localization::self_hosted_save_failed[lang]);
    return {};
  }

  if (op == "clear-certificate") {
    if (!store_.SetProfileCertificate(id, "")) {
      return ToShared(localization::self_hosted_save_failed[lang]);
    }
    last_signature_.clear();
    if (hooks.sync_ui_draft) hooks.sync_ui_draft();
    return {};
  }

  return {};
}

slint::SharedString CustomPatchBridge::SetProfileCertificate(
    int language_index, const std::string& id, const std::string& path) {
  const int lang = localization::detail::ClampLanguageIndex(language_index);
  const auto error = [&]() {
    static constexpr const char* kError[] = {
        "无法读取或注册证书文件。", "Could not read or register the certificate file.",
        "Не удалось прочитать или зарегистрировать файл сертификата.",
        "無法讀取或註冊憑證檔案."};
    return ToShared(kError[lang == 0 ? 0 : lang == 2 ? 2 : lang == 3 ? 3 : 1]);
  };
  const auto file = PathFromUtf8(path);
  auto extension = file.extension().string();
  std::transform(extension.begin(), extension.end(), extension.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (extension != ".crt" && extension != ".pem" && extension != ".cer") return error();
  std::ifstream input(file, std::ios::binary);
  std::string bytes(16384, char{});
  input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  if (input.bad() || !input.eof() || input.gcount() == 0) return error();
  bytes.resize(static_cast<size_t>(input.gcount()));
  if (!store_.SetProfileCertificate(id, bytes, path)) return error();
  last_signature_.clear();
  return {};
}

void CustomPatchBridge::ApplyFileTransferNotificationStrings(
    const slint::ComponentHandle<ui::FileTransferNotification>& window,
    int language_index) const {
  window->set_close_text(ToShared(SelectLocalized(
      language_index, "一键关闭", "一鍵關閉", "Close", "Закрыть")));
  window->set_mute_text(ToShared(SelectLocalized(
      language_index, "不再弹出", "不再彈出", "Mute", "Скрыть")));
}

void CustomPatchBridge::ApplyClipboardNotificationStrings(
    const slint::ComponentHandle<ui::ClipboardFileNotification>& window,
    int language_index) const {
  window->set_dismiss_label(ToShared(SelectLocalized(
      language_index, "一键关闭", "一鍵關閉", "Close", "Закрыть")));
}

bool CustomPatchBridge::SetMuteTransferNotifications(
    bool muted, const slint::ComponentHandle<ui::MainWindow>& main_window,
    const slint::ComponentHandle<ui::MainWindow>& wall_window) {
  if (!store_.SetMuteTransferNotifications(muted)) return false;
  last_signature_.clear();
  for (const auto* window_ptr : {&main_window, &wall_window}) {
    if (window_ptr) {
      (*window_ptr)->set_show_file_transfer_notification(!muted);
    }
  }
  return true;
}

}  // namespace crossdesk
