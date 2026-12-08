# 发布 CrossDesk SP

Windows x64 使用 NSIS 安装包，Linux amd64 使用 Debian 包，macOS 分别为 Apple Silicon 和 Intel 生成 PKG。下载入口是 [GitHub Releases](https://github.com/eigenweltWu/patch-Crossdesk/releases/latest)。桌面端每次启动时在后台请求同一 Release 的 `version.json`，使用内置公钥验证本平台条目。

## 构建原生安装包

1. 在补丁源码中更新 `CROSSDESK_SP_VERSION` 并运行 `apply_patch.py --export`。提交对应的补丁及 `sp-version.json`。
2. 推送与版本一致的标签，例如 `sp-1.0.4`。也可以在 Actions 中手动运行 **CrossDesk SP release packages**。工作流检出清单指定的 CrossDesk 和 MiniRTC 提交。
3. 从同一次运行下载平台产物并解开 Actions 的 ZIP。每个安装包使用 `crossdesk-sp-<平台>-<SP>.<扩展名>`。平台键为 `windows-x64`、`linux-amd64`、`macos-arm64`、`macos-x64`。

Linux 使用官方 Ubuntu 20.04 构建镜像和 GCC 10，检查 glibc 2.31 兼容性。macOS 最低版本为 14。基础软件版本为 1.7.9，SP 1.0.4 的系统包版本为 1.7.9.10004。工作流会验证包版本可由 Windows 的四段数字表示。macOS 默认使用上游的本地签名模式；Developer ID 和 Apple 公证需由持有相应身份的发布者配置。

## 签名和发布

发布者使用 Python 3.10 或以上和 `cryptography`。在 Windows 上使用当前用户的 DPAPI 密钥时，还需安装 `pywin32`。公钥取自补丁的 `sp_release_trust.h`。每个安装包各传一次 `--artifact`。以下命令以一个 Windows 包为例。

```powershell
python release/generate_manifest.py --version 1.0.4 --release-date 2026-12-08 --stage dist/sp-1.0.4 --artifact artifacts/crossdesk-sp-windows-x64-1.0.4.exe --expected-public-key 5f2636c0705eb9d98ef416650a2a9297da89d15cf742b170d04cddd617745332 --windows-dpapi-key "$env:LOCALAPPDATA/CrossDeskSpPublisher/release-ed25519.dpapi"
```

也可通过 `--private-key-stdin` 从发布机的密钥管理器读取 PEM。为同一 SP 补充平台时，在新目录使用 `--prior-stage` 指向上次的发布目录，保留已有签名。已发布安装包的内容应保持不变。

创建相同标签的草稿 Release，把全部安装包和生成的 `version.json` 作为独立附件上传。核对每个安装包的名称、字节数、SHA-256 和签名后，将草稿发布为最新正式版本。桌面端的固定入口为 [最新更新清单](https://github.com/eigenweltWu/patch-Crossdesk/releases/latest/download/version.json)。发布后可在 Windows 上运行 `sp_update_chain_test.exe version.json --download`，通过正式下载地址验证签名、版本比较和字节内容。
