# 正式发布

从 `0.3.0` 起使用正式版本。普通 CI 构建的客户端产物只保留在 Actions，不发布到 GitHub Releases。发布由 GitHub Actions 手动触发，不需要在本地创建或推送 git tag。

1. 合并所有待发布 PR 到 `main`，确认 Actions 通过、[Android 签名 secrets](../avalonia/README.md#android-发布签名)已配置。
2. 在 GitHub 仓库的 **Actions → release** 页面点击 **Run workflow**，分支保持 `main`：
   - **version**：填写版本号（`MAJOR.MINOR.PATCH`，例如 `0.3.1`；误带前缀 `v` 也会自动规范化）。
   - **prerelease**：正式版保持不勾选；勾选时发布为预发行版，不更新 Releases 的 `Latest`，也不覆盖 GHCR 的 `latest` / `<major>` / `<major>.<minor>` 标签。
3. [release 工作流](../.github/workflows/release.yml)会先校验当前提交属于 `main`、版本号合法且远端不存在同名标签/Release，再自动将版本号写入各平台构建工作区（CMake、桌面端程序集、Inno Setup 安装包、macOS `Info.plist` 和 Android `versionCode`/`versionName`），构建 Windows x64 安装包（含主机及可选服务）、Linux x64 压缩包（含 X11 主机）、macOS arm64/x64 App 和 Android arm64 签名 APK。全部通过后发布 amd64/arm64 中继镜像到 GHCR，并自动创建 `v<version>` 标签与 GitHub Release，附上各产物及 SHA-256。发布完成后确认 Releases 的 Latest 页面和对应镜像标签。

如需同步仓库源码里的默认版本号（`CMakeLists.txt`、`tools/installer/remoteflash.iss` 和 Android `ApplicationVersion`），可按需运行 `python3 tools/version.py bump <version>`，这不是发版前置步骤。

## 客户端更新

客户端启动时及打开期间每隔六小时检查此仓库的最新正式版；可在「设置 → 关于」关闭自动检查。Windows 用户确认下载后，客户端校验安装包 SHA-256，再打开交互式安装程序；已安装用户应沿用原安装范围及服务选项。Linux、macOS 和 Android 打开对应版本的发布页，用户自行更新。Android 原地更新需要新旧 APK 使用同一签名。
