# CopiPop 推送与发布

- 公开仓库 `JavaYIC/CopiPop-Windows` 从 1.0.0 开始。用户要求 push 时，默认运行 `./scripts/advance-version.ps1`，将补丁号加一，例如 1.0.0 → 1.0.1。用户明确要求加 0.1 时，运行 `./scripts/advance-version.ps1 -Minor`，将次版本号加一、补丁号归零，例如 1.0.1 → 1.1.0。再构建、提交和推送。重试同一次 push 时沿用本次版本。
- push 更新源码。用户明确要求 release 时，从当前已推送的版本构建并创建 GitHub Release。发布操作使用当前完整版本号，例如 1.0.1 对应 `v1.0.1`，使用便携 ZIP 及原名为 `CopiPop.exe` 的独立附件。
- 发布后确认 GitHub Latest Release 的正式标签、EXE 附件的 SHA-256 和下载地址。一键升级依赖该 EXE 附件。
- 公开提交只包含程序源码、构建脚本和发布说明等项目文件。剪贴历史、素材备份、凭据和本机文件留在本地。
