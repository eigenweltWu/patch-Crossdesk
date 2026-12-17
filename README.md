# CrossDesk 定制补丁

补丁版本 **SP 1.0.6**。桌面端每次启动时都会在后台检查 GitHub Releases 上的 SP 更新。安装版每 6 小时复查一次。可在设置中启用自动下载。Windows 支持空闲时自动安装，仍需批准系统提权。macOS 和 Linux 由用户确认安装。安装前会验证 Ed25519 签名、安装包大小和 SHA-256。SP 1.0.3 及更早版本首次升级需要手动安装。请从 [GitHub Releases](https://github.com/eigenweltWu/patch-Crossdesk/releases/latest) 选择对应平台的安装包。

在 ID 连接模式下，桌面端同时向官方服务器和所有已保存的自托管端点注册。默认路线用于发起连接。在自托管列表中点某条路线的“连接信息”可以查看该服务器分配的设备 ID 和密码。证书、编辑与删除操作直接显示在每条路线旁。Windows 正常卸载保留无人值守设置和设备身份，卸载时勾选清除本地数据会删除身份。

Windows 无人值守服务使用当前信令端点绑定的证书。升级时，桌面端可用已保存的证书修复旧版后台配置里的空绑定。桌面端按信令服务器分别保存设备 ID 和连接密码，切回原服务器时恢复对应身份。补丁基于官方 `v1.7.12-20261215` 提交 `7c6cdb85`。桌面端保留官方基础版本，独立比较 SP 版本。自动化工具可以读取 [sp-version.json](sp-version.json) 的 `sp_version`、`upstream_commit` 和 `minirtc_commit`，也可以执行 `python3 apply_patch.py --version`。

## 使用

- **设备身份**以信令主机、有效端口和区分大小写的 WebSocket 路径为范围。首次连接新端点时，客户端向该服务器申请自己的 ID，改名不会改变身份。1.7.12 使用受访问权限保护的 `server_identities.json` 按端点存储身份，并兼容旧 SP 的系统凭据。Windows 桌面端还会在认证成功后同步系统凭据库。
- **从 SP 1.0.1 升级**时，如果只保存了一条自托管配置，旧身份会迁移到它。保存了多条配置且已知哪条签发了原 ID 时，可在首次启动前，在 `config.ini` 所在目录创建 UTF-8 无 BOM 的 `legacy-self-hosted-owner.txt`，只写入该配置在 `crossdesk_ext_settings.json` 中的 `id`。这是配置条目的标识，不是设备 ID 或密码。未指定归属时，旧身份保留待迁移，各新端点按正常注册流程连接。

- **自托管配置**中每条路径显示本机解析地址并建立 TCP 连接所用的毫秒数。名称右侧的信号图标显示最近一次测量：低于 100 ms 为绿色，100–249 ms 为黄色，250 ms 及以上为红色。测量中显示灰色，探测失败单独标注。点击“刷新延迟”可以重测。共用同一主机和端口的不同 WebSocket 路径可能得到相近的读数。此数值衡量到信令入口的连接时间，桌面视频的端到端延迟需要在会话中测量。
- **证书管理**支持为已保存的服务器导入一份 PEM 或 DER 编码的 X.509 公共证书（`.crt`、`.cer` 或 `.pem`），也支持替换和移除。证书详情会显示新导入证书的原文件路径。旧版导入的证书仍可使用，未记录的原路径不会推断。证书内容保存在 CrossDesk 配置中，作用域为该信令主机、端口和区分大小写的路径。相同端点的配置共享证书，改名保留绑定，换地址后使用新地址的绑定。TLS 连接仍校验服务器身份。
- **MCP → 高级设置**提供官方、自托管和手动输入选项。面板默认跟随本机桌面端当前配置。没有桌面配置时，新设备使用 MCP 自己的默认值，已保存的设备沿用其端点。切换到另一端点连接已保存设备时需要重新输入密码。使用便携桌面版时，可将 `CROSSDESK_DESKTOP_CONFIG_DIR` 指向存有 `config.ini` 与 `crossdesk_ext_settings.json` 的目录。
- 保留原补丁的多套自托管配置、状态栏快捷切换、文件传输整批关闭及静默设置。关闭传输提示后，后台传输继续执行。

## 安装和升级

从官方源码目录旁边执行以下命令。Windows 可以使用 `python` 或对应的 `apply_patch.ps1`。升级源码时请先备份本地改动，在旧工作区运行 `python3 crossdesk-custom-patch/apply_patch.py --revert crossdesk`，再切换到下方的官方标签。也可以直接准备干净的官方源码目录。已安装的客户端可通过应用内更新升级。

~~~sh
git -C crossdesk checkout --detach v1.7.12-20261215
git -C crossdesk submodule update --init --recursive
python3 crossdesk-custom-patch/apply_patch.py --check crossdesk
python3 crossdesk-custom-patch/apply_patch.py crossdesk
~~~

脚本预检本体和 MiniRTC 后再写入，保留 Git 暂存区。遇到无法合并的本地改动会报告涉及的文件。重复运行可检查安装状态。手动传递单文件完整补丁时，在干净的本体工作区执行以下两步。第二个补丁由第一步创建。

~~~sh
git apply --whitespace=nowarn /path/to/crossdesk-multi-selfhosted-and-transfer-close.patch
git -C deps/submodules/minirtc apply --whitespace=nowarn ../../patches/crossdesk-sp-minirtc.patch
~~~

### 构建

使用官方项目的平台构建环境。在源码根目录构建桌面端与原生 CLI，然后构建 MCP 面板。若桌面端与 MCP 在不同电脑上运行，两边各自读取本机的服务器配置和已注册证书。

~~~sh
xmake f -m release --CROSSDESK_VERSION=1.7.12 --CROSSDESK_BUILD_CLI=true --USE_CUDA=false -y
xmake b crossdesk
xmake b crossdesk-cli
cd apps/mcp
npm ci
npm run build
node --test tests/sp-routes.test.mjs
~~~

如使用源码构建的 MCP，启动命令可采用 `node apps/mcp/dist/main.js serve --stdio --native-binary <本次构建的原生 CLI 绝对路径>`。带私有证书的路由需要配套的 CLI 和 MiniRTC。

三平台安装包的构建、签名和发布步骤见 [发布说明](RELEASE.md)。

### SP MCP 平台包

桌面和 MCP 分别安装。MCP 的平台包内含路线选择面板和匹配的原生 CLI。请在现有 MCP 的 npm 安装目录运行以下命令，选择与本机处理器对应的 `.tgz`。[下载平台包](https://github.com/eigenweltWu/patch-Crossdesk/releases/latest)

~~~sh
npm install /absolute/path/crossdesk-sp-mcp-macos-arm64-1.0.6.tgz
~~~

若 Windows 上注册的 MCP 位于 `%LOCALAPPDATA%\CrossDeskMCP`，可直接在 PowerShell 中安装。

~~~powershell
npm install --prefix "$env:LOCALAPPDATA\CrossDeskMCP" "$env:USERPROFILE\Downloads\crossdesk-sp-mcp-windows-x64-1.0.6.tgz"
~~~

安装后重启客户端的 CrossDesk MCP 进程，再打开新面板。已打开的面板及长驻进程会继续使用启动时加载的页面。在“高级设置 → 信令服务器”可选择官方路线、各条自托管路线或自定义地址。

### 跟进官方版本

~~~sh
python3 crossdesk-custom-patch/apply_patch.py --revert crossdesk
git -C crossdesk pull --ff-only
git -C crossdesk submodule update --init --recursive
python3 crossdesk-custom-patch/apply_patch.py --check crossdesk
python3 crossdesk-custom-patch/apply_patch.py crossdesk
~~~

`overlay/` 存放新增文件，`hooks.patch` 记录对上游已有文件的修改，`legacy/sp-1.0.5.patch`、`legacy/sp-1.0.4.patch`、`legacy/sp-1.0.3.patch`、`legacy/sp-1.0.2.patch`、`legacy/sp-1.0.1.patch`、`legacy/sp-1.0.0.patch` 和 `legacy/unversioned.patch` 依次用于迁移旧安装。完成源码调整后运行 `python3 crossdesk-custom-patch/apply_patch.py --export crossdesk`，同步补丁包及版本清单。导出仅更新补丁已收录的文件。SP 版本的源码定义在 `apps/desktop/src/config_center/custom_patch_version.h`。
