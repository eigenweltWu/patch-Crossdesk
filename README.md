# CrossDesk 定制补丁

补丁版本 **SP 1.0.1**。本版修复了已有自托管路径时，显示或刷新延迟可能导致桌面端崩溃的问题。补丁基于官方 `dev` 提交 `a03fd3ff`，对应 `v1.7.9-14-ga03fd3ff`。官方版本号继续用于 CrossDesk 的更新比较，桌面端的版本显示另附 SP 号。自动化工具可以读取 [sp-version.json](sp-version.json) 的 `sp_version`、`upstream_commit` 和 `minirtc_commit`，也可以执行 `python3 apply_patch.py --version`。

## 使用

- **自托管配置**中每条路径显示本机解析地址并建立 TCP 连接所用的毫秒数。点击“刷新延迟”可以重测。共用同一主机和端口的不同 WebSocket 路径可能得到相近的读数。此数值衡量到信令入口的连接时间，桌面视频的端到端延迟需要在会话中测量。
- **证书管理**支持为已保存的服务器导入一份 PEM 或 DER 编码的 X.509 公共证书（`.crt`、`.cer` 或 `.pem`），也支持替换和移除。证书保存在 CrossDesk 配置中，作用域为该信令主机、端口和区分大小写的路径。相同端点的配置共享证书，改名保留绑定，换地址后使用新地址的绑定。TLS 连接仍校验服务器身份。
- **MCP → 高级设置**提供官方、自托管和手动输入选项。面板默认跟随本机桌面端当前配置。没有桌面配置时，新设备使用 MCP 自己的默认值，已保存的设备沿用其端点。切换到另一端点连接已保存设备时需要重新输入密码。使用便携桌面版时，可将 `CROSSDESK_DESKTOP_CONFIG_DIR` 指向存有 `config.ini` 与 `crossdesk_ext_settings.json` 的目录。
- 保留原补丁的多套自托管配置、状态栏快捷切换、共享本机 ID 与密码、文件传输整批关闭及静默设置。关闭传输提示后，后台传输继续执行。

## 安装和升级

从官方源码目录旁边执行以下命令。Windows 可以使用 `python` 或对应的 `apply_patch.ps1`。已应用原无版本补丁的工作区可直接升级。已应用 SP 1.0.0 的工作区也可直接升级，脚本会使用随包保存的上一版补丁计算迁移差异。

~~~sh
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
xmake f -m release --CROSSDESK_VERSION=1.7.9 --CROSSDESK_BUILD_CLI=true --USE_CUDA=false -y
xmake b crossdesk
xmake b crossdesk-cli
cd apps/mcp
npm ci
npm run build
node --test tests/sp-routes.test.mjs
~~~

如使用源码构建的 MCP，启动命令可采用 `node apps/mcp/dist/main.js serve --stdio --native-binary <本次构建的原生 CLI 绝对路径>`。带私有证书的路由需要配套的 CLI 和 MiniRTC。

### 跟进官方版本

~~~sh
python3 crossdesk-custom-patch/apply_patch.py --revert crossdesk
git -C crossdesk pull --ff-only
git -C crossdesk submodule update --init --recursive
python3 crossdesk-custom-patch/apply_patch.py --check crossdesk
python3 crossdesk-custom-patch/apply_patch.py crossdesk
~~~

`overlay/` 存放新增文件，`hooks.patch` 记录对上游已有文件的修改，`legacy/unversioned.patch` 是迁移旧安装的基线。完成源码调整后运行 `python3 crossdesk-custom-patch/apply_patch.py --export crossdesk`，同步补丁包及版本清单。SP 版本的源码定义在 `apps/desktop/src/config_center/custom_patch_version.h`。
