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

void CustomPatchBridge::Initialize(const ConfigCenter& config) {
  store_ = SelfHostedProfileStore(
      SelfHostedProfileStore::DefaultPathForConfig(config.GetConfigPath()));
  std::error_code ec;
  const bool exists = std::filesystem::exists(store_.StoragePath(), ec);
  storage_healthy_ = !ec && (!exists || store_.Load());
  // The official server list owns endpoint changes. Never restore a deleted
  // bookmark from a stale host field while the public server is selected.
  if (storage_healthy_ && config.IsSelfHosted())
    store_.SyncWithConfiguredEndpoint(config.GetSignalServerHost(),
                                      config.GetSignalServerPort(), true);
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
    const ConfigCenter& config, const char* raw_self_hosted_identity) {
  const auto active = config.ActiveServer();
  const auto active_key = active.Key();
  const auto formatted_id = FormatSharedSelfHostedId(raw_self_hosted_identity);
  std::string signature = active_key + "|" + formatted_id;
  for (const auto& item : store_.Profiles()) {
    signature += "\n" + item.id + "\t" + item.name + "\t" + item.host + ":" +
                 std::to_string(item.port) + (item.ca_certificate.empty() ? "\t0" : "\t1") +
                 "\t" + item.ca_certificate_source;
  }

  if (signature == last_signature_) return;
  last_signature_ = std::move(signature);

  std::string active_name = active_key;
  std::vector<ui::SelfHostedProfileEntry> rows;
  rows.reserve(store_.Profiles().size());
  for (const auto& item : store_.Profiles()) {
    ui::SelfHostedProfileEntry entry{};
    entry.id = ToShared(item.id);
    entry.name = ToShared(item.DisplayName());
    entry.host = ToShared(item.host);
    entry.port = ToShared(std::to_string(item.port));
    entry.endpoint = ToShared(item.EndpointText());
    entry.active = !active.Public() && SignalServer{item.name, item.host, item.port}.Key() == active_key;
    if (entry.active) active_name = item.DisplayName();
    entry.latency_status = ToShared("pending");
    entry.certificate_status = ToShared(item.ca_certificate.empty() ? "none" : "ready");
    entry.certificate_source = ToShared(item.ca_certificate_source);
    rows.push_back(std::move(entry));
  }
  ui::UpdateModelRows(*model_, std::move(rows));
  ProbeSavedEndpoints();

  for (const auto& window : {main_window, wall_window}) {
    window->set_self_hosted_profiles(model_);
    window->set_active_self_hosted_name(ToShared(active_name));
    window->set_shared_self_hosted_id(ToShared(formatted_id));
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
    int port, std::optional<SignalServer>& switch_target) {
  switch_target.reset();
  const int lang = localization::detail::ClampLanguageIndex(language_index);
  const auto failed = ToShared(localization::self_hosted_save_failed[lang]);
  if (!storage_healthy_) return failed;

  if (op == "select-official") {
    switch_target = SignalServer{};
    return {};
  }
  const auto* profile = store_.FindProfile(id);
  if (!id.empty() && !profile) return failed;
  if (op == "clear-certificate") {
    if (!store_.SetProfileCertificate(id, "")) return failed;
    last_signature_.clear();
    return {};
  }

  auto servers = config.SavedServers();
  const auto current = config.ActiveServer().Key();
  auto existing = servers.end();
  if (profile) {
    const auto key = SignalServer{profile->name, profile->host, profile->port}.Key();
    existing = std::find_if(servers.begin(), servers.end(),
                            [&](const auto& server) { return server.Key() == key; });
    if (existing == servers.end()) return failed;
  }
  if (op == "select") {
    if (!profile) return failed;
    switch_target = *existing;
    return {};
  }
  if (op == "delete") {
    if (!profile || existing->Key() == current) return failed;
    servers.erase(existing);
  } else if (op == "save" || op == "save-and-use") {
    const auto parsed = SignalServer::Parse(host, port, name);
    if (!parsed)
      return ToShared((port == 0 ? localization::self_hosted_port_invalid
                                 : localization::self_hosted_address_invalid)[lang]);
    const auto key = parsed->Key();
    const auto duplicate = std::find_if(servers.begin(), servers.end(),
                                       [&](const auto& server) { return server.Key() == key; });
    if (duplicate != servers.end() && duplicate != existing)
      return ToShared(SelectLocalized(lang, "此服务器已保存。", "此伺服器已儲存。",
                                     "This server is already saved.", "Этот сервер уже сохранён."));
    // Keep the previous destination and its certificate until a different
    // server has authenticated successfully. A rename stays on the same ID.
    if (existing == servers.end() || (existing->Key() == current && key != current))
      servers.push_back(*parsed);
    else
      *existing = *parsed;
    if (op == "save-and-use") switch_target = *parsed;
  } else {
    return failed;
  }
  if (!config.SaveServers(servers)) return failed;
  Initialize(config);
  return storage_healthy_ ? slint::SharedString{} : failed;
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
  if (!storage_healthy_) return error();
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
  if (muted == MuteTransferNotifications()) return true;
  if (!storage_healthy_ || !store_.SetMuteTransferNotifications(muted)) return false;
  for (const auto* window_ptr : {&main_window, &wall_window}) {
    if (window_ptr) {
      (*window_ptr)->set_show_file_transfer_notification(!muted);
    }
  }
  return true;
}

}  // namespace crossdesk
