# RemoteFlash

用 Windows、Mac、Linux 或 Android 设备查看和操作另一台 Windows 或 Linux（X11）电脑。你可以在笔记本上继续操作家里的电脑，也可以只看对方的画面，或者把文件发到远端。同一局域网内可直接连接，不用注册账号，也不用搭中继。

## 下载

到 [GitHub Releases](https://github.com/zekexiao/remoteflash/releases/latest) 下载对应平台的安装包。Windows 和 Linux（X11）端既能发起连接，也能共享本机；macOS 和 Android 端只能发起连接。

| 平台 | 下载哪个文件 |
| --- | --- |
| Windows（x64） | `*-setup.exe` |
| macOS | Apple 芯片选 `*-macos-arm64.zip`，Intel 芯片选 `*-macos-x64.zip` |
| Linux（X11，x64） | `*-linux-x64.tar.gz` |
| Android 9.0 或更高版本（ARM64） | `*-arm64.apk` |

Mac 上解压后打开 `RemoteFlash.app`；如果系统阻止打开，可到「系统设置 → 隐私与安全性」允许。Linux 压缩包在 Ubuntu 24.04 上构建，解压后运行 `app/remoteflash`；需在 X11 会话下使用，运行库见[构建参考](docs/build-and-deploy.md#构建-linux-端x11)。

客户端会自动检查正式版本，但不会在未确认时安装更新。可在「设置 → 关于」关闭自动检查。

## 第一次连接

1. **在要被控制的 Windows 电脑上开启共享。** 打开 RemoteFlash，进入「共享本机」→「开始共享」。在这里可以看到访问密码和局域网地址；共享端口在「设置 → 本机共享」中查看，默认是 `47800`。
2. **在手边设备上发起连接。** 打开「设备」→「快速连接」，按下表选择连接方式，再输入被控电脑上的访问密码。经常用的电脑可以通过「添加设备」保存，下次从设备列表连接。

   | 两台设备在哪里？ | 怎么连？ |
   | --- | --- |
   | 同一局域网 | 选「IP 直连（局域网）」，填被控电脑的局域网地址和端口。首次连接时，与被控电脑「共享本机 → 主机指纹」里显示的指纹核对，一致才继续。 |
   | 自建独立 Forward | 双方在「设置 → 连接方式」选「独立 Forward」，配置同一个[自建服务](docs/build-and-deploy.md#独立-forward不运行-master-或账号服务)的地址和访问密钥，再用 9 位设备 ID 和主机密码连接。首次连接必须独立核对主机指纹。 |
   | 企业部署 | 选「企业部署」，配置管理员提供的服务地址并登录；被控主机必须已在该部署登记。使用 9 位设备 ID 连接。 |

![RemoteFlash 的快速连接窗口，可输入局域网主机地址、端口和访问密码](docs/screenshots/quick-connect.png)

默认临时密码在第一次成功使用后自动轮换。下次连接时，请以被控电脑当前显示的密码为准。

## 连上以后

![RemoteFlash 中已连接的远程桌面，窗口顶部显示画质、全屏和断开等控件](docs/screenshots/remote-session.png)

*会话界面截图取自本地测试环境；连接时请填写实际被控电脑的地址和端口。*

- **像坐在电脑前一样操作。** 用鼠标和键盘操作远端桌面；Android 端也有软键盘和快捷键面板。
- **只看，不操作。** 从设备详情选择「观看模式」，不会向远端发送鼠标、键盘或剪贴板内容；想操作时可点「接管控制」。
- **把文件发到远端。** 从设备详情选择「文件传输」，或在会话中点击「更多 → 发送文件」。暂不支持从远端下载文件。
- **按网络情况调画质。** 在会话工具栏切换画质，网络不稳时可选「省流」；也可以切到全屏。

点「断开」只会结束当前连接。如果不再需要这台 Windows 电脑接受连接，请在被控电脑的「共享本机」页点「停止共享」。

## 更多文档

[源码构建、部署中继与发布](docs/build-and-deploy.md) · [连接与身份验证](docs/identity-and-reachability.md) · [开发指南](AGENTS.md)

本项目采用 [GNU Affero General Public License v3.0](LICENSE)（AGPL-3.0-only）。
