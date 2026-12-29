# 安装与发布

目前是 Windows x64 / Billfish 3.1.5.12 的预览版本。安装器校验三个宿主文件的 SHA-256，文件不匹配即拒绝安装；相同显示版本号不保证二进制匹配。

## 普通用户：无需编译

1. 安装匹配的 Billfish 和 PowerShell 7.3 或以上。
2. 下载 Release 附件 `BillfishBookmarks-版本-win-x64.zip`，解压到一个可写、长期保留的目录。GitHub 自动生成的 Source code ZIP 不含编译好的插件。
3. 关闭 Billfish；右键 `Install.cmd` → 以管理员身份运行。
4. 也可在 PowerShell 7 中执行 `pwsh -NoProfile -File .\install.ps1`。自定义安装位置可追加 `-InstallPath 'D:/Apps/Billfish'`。
5. 启动 Billfish，双击本地视频，在右侧“精彩时刻”收藏当前时刻。按住金色标记左右拖动可暂停预览，松开即保存。在进度条上向上滚动可放大当前播放位置附近的时间段，最细显示 1 分钟，向下滚动可缩小。按 `D` 查看上一帧，按 `F` 查看下一帧，按 `Enter` 进入或退出全屏。

安装器自动验证版本、备份、生成资源补丁、安装并校验。Release 包提供 Install.cmd / Uninstall.cmd 入口；没有独立安装 EXE，也不会自动安装 PowerShell。无需 Python、Visual Studio 或 Qt SDK。

关闭 Billfish 后，执行 `pwsh -NoProfile -File .\restore.ps1` 回滚；自定义路径同样传 `-InstallPath`。不要删除解压目录中的 `_generate/bfright.original.dll` 和 `installed.json`，它们是在用户本机生成的备份与记录，不能用别人的替代。

### AV1 直接播放

插件使用 Windows Media Foundation 识别和播放 AV1 原片，无需另配播放器或命令行工具。在 PowerShell 运行 `Get-AppxPackage Microsoft.AV1VideoExtension` 可检查当前用户是否已安装扩展。若缺失，请在 Microsoft Store 搜索并安装 Microsoft 的“AV1 视频扩展”，完全退出并重启 Billfish 后再打开本地视频。系统还需支持原文件的封装格式和音轨，插件不会尝试转码。

### AV1 重新分析与导入补分析

此功能直接写入本地库的 `.bf/billfish.db` 和 `.bf/.preview`，仅适配已验证的 Billfish 3.1.5.12 和数据库版本 41。请先备份库，避免在多人、同步或网络库中启用。仅靠卸载插件无法撤销已完成的补分析。已有正常分析结果不会被覆盖。

**手动重新分析（默认支持）** 在本地固定磁盘的库里选中一个视频，让右侧“精彩时刻”面板加载，然后对目标视频或文件夹执行“重新分析”。插件每秒检查一次 `%APPDATA%/Billfish/Billfish_dev.log` 的大小，在后台读取新增记录。识别到手动分析完成后，仅对其中失败且与当前库 ID、原片完整路径、大小和修改时间匹配的素材尝试 AV1 解码。此操作不受下方 `since` 限制。

补分析会等待 Billfish 批量写入失败状态，每批最多额外等待 6 秒。写入成功后，插件通过已校验版本的宿主数据中心刷新当前视图，并在短时间内处理延迟到达的失败通知。无需重启或重新打开库。若先分析文件夹再打开视频面板，插件会在最近 4 MiB 日志内查找本次启动以来的手动分析记录。日志被清理、未记录操作或格式改变时可能无法触发。

重复分析时，只有原视频记录与插件生成的 AV1 元数据完全匹配，才会复用已有预览或补齐缺失的预览。解码遇到近黑开场时会改试视频的 50% 和 80% 位置，所有采样点都暗时保留首个有效帧。已有近黑预览仅在取到有效画面时替换。已成功分析的素材和来源不明的预览会跳过。

**新导入时自动补分析（默认关闭）** 以下配置仅控制导入时的后台扫描。如需启用，退出 Billfish 后在 `%APPDATA%/BillfishBookmarks/av1-import.json` 写入 UTF-8 JSON。将 `library` 设为本地库的规范绝对路径（使用正斜杠，不带末尾斜杠），将 `since` 设为启用时的 Unix 秒数。示例中的时间戳请换成 PowerShell 运行 `[DateTimeOffset]::UtcNow.ToUnixTimeSeconds()` 得到的值，时间早于该值的素材会跳过。

```json
{"library":"D:/ExampleLibrary","since":1800000000}
```

启动后选中一个视频使右侧面板加载。插件先检查一次本地库，然后监听数据库文件变化。监听正常且没有待处理任务时，插件不会定时扫描数据库，无法建立文件监听时每 30 秒重试。每轮最多处理四条，每条每次启动最多尝试三次。删除配置文件并重启即可关闭导入扫描。手动重新分析仍然有效。插件不替换内置导入器，因此可能先看到“分析失败”，补分析成功后会自动刷新。

## 开发者：自行编译

需要 Windows x64、PowerShell 7.3+、MSVC C++ 工具链及 Windows SDK、Qt 5.15.2 MSVC x64 SDK（Core、Gui、Widgets、Qml、Quick、QuickWidgets、Concurrent）。已验证宿主运行时为 Qt 5.15.8；其他 SDK 组合未验收。

```powershell
./build.ps1 -Qt 'C:/Qt/5.15.2/msvc2019_64' -VcVars 'C:/你的VisualStudio安装目录/VC/Auxiliary/Build/vcvars64.bat'
./package.ps1 -Version '0.1.0-preview'
```

正式构建不要传 `-Diagnostics`。诊断构建仅用于本机验收，不应发布。普通用户运行时复用 Billfish 的 Qt 库，包内不分发 Qt 或 Billfish 原文件。

## 维护者：发布 GitHub Release

1. 将此扩展作为独立仓库发布，选定许可证。不要把整个父目录 monorepo 推上去。
2. 审核源码、许可证和展示素材；本机研究报告、测试截图、诊断工具是否公开须单独决定。
3. 编译无诊断入口的 DLL，用 package.ps1 生成 ZIP 与 SHA-256 文件。打包使用固定文件清单，不会把原 DLL、安装记录或素材数据放进去。
4. 将源码提交并推送，再创建对应标签，例如 `v0.1.0-preview`。
5. GitHub 仓库页面打开 Releases → Draft a new release，选择该标签，勾选预发布，上传 ZIP 和 SHA-256 文件，填写适配版本、安装／恢复步骤和已知限制。
6. 检查草稿附件与说明，再发布。也可使用下列 CLI 创建草稿，OWNER/REPO 替换为实际仓库。

```powershell
gh release create v0.1.0-preview ./_generate/BillfishBookmarks-0.1.0-preview-win-x64.zip ./_generate/BillfishBookmarks-0.1.0-preview-win-x64.zip.sha256 --repo OWNER/REPO --verify-tag --draft --prerelease --title 'v0.1.0 Preview' --notes 'Windows x64; Billfish 3.1.5.12. See installation instructions and tested limitations.'
```

官方说明：https://docs.github.com/en/repositories/releasing-projects-on-github/managing-releases-in-a-repository
