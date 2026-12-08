# 正式发布

从 `0.3.0` 起使用正式版本。普通 CI 构建的客户端产物只保留在 Actions，不发布到 GitHub Releases。

1. 在 PR 中更新版本：运行 `python3 tools/version.py bump 0.3.0`（后续可用 `major`、`minor`、`patch` 或指定版本），再运行 `python3 tools/version.py check v0.3.0`。版本以根目录 `CMakeLists.txt` 为准；脚本同步 Inno Setup 默认值和 Android versionCode。桌面端与 Android 显示版本直接从 CMake 读取。
2. 合并 PR，确认 Actions 通过、[Android 签名 secrets](../avalonia/README.md#android-发布签名)已配置。只有维护者批准发布后，从最新的 `main` 创建并推送标签（以下以 `v0.3.0` 为例）：

   ```bash
   git switch main
   git pull --ff-only
   git tag -a v0.3.0 -m "RemoteFlash 0.3.0"
   git push origin refs/tags/v0.3.0
   ```

3. [release 工作流](../.github/workflows/release.yml)验证标签来自 `main` 且版本一致，构建 Windows x64 安装包（含主机及可选服务）、Linux x64 压缩包（含 X11 主机）、macOS arm64/x64 App 和 Android arm64 签名 APK。它发布 amd64/arm64 中继镜像到 GHCR，再创建 GitHub Release，附上各产物及 SHA-256。确认 Releases 的 Latest 页面和对应镜像标签。

## 客户端更新

客户端启动时及打开期间每隔六小时检查此仓库的最新正式版；可在「设置 → 关于」关闭自动检查。Windows 用户确认下载后，客户端校验安装包 SHA-256，再打开交互式安装程序；已安装用户应沿用原安装范围及服务选项。Linux、macOS 和 Android 打开对应版本的发布页，用户自行更新。Android 原地更新需要新旧 APK 使用同一签名。
