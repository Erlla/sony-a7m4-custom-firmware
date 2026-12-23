# 桌面与 Agent 1.04 构建与发布核对

在开发用 Windows x64 电脑、`no-fastboot-install/software/` 目录运行，使用 Python 3.12+、系统 C# 编译器与构建期 Zig 0.15.2（通过 `--assets` 或 `--zig` 提供，不再打入用户分发包）。以下步骤构建新目录并进行离线检查，不请求管理员授权或访问相机。

```powershell
py -3 -I -B prepare_assets.py --download --cache D:\M4-cache --output D:\M4-assets
# 已有可信 ZIP 时，改用 --from-package D:\M4-portable.zip 或直接将 ZIP 传给 build.py --assets。
py -3 -I -B build.py --assets D:\M4-assets --output D:\M4-1.04-build
D:\M4-1.04-build\M4相机工具.exe --verify
py -3 -I -B tests\run_offline.py --package D:\M4-1.04-build --report D:\M4-checks.json --junit D:\M4-checks.xml
powershell -NoProfile -ExecutionPolicy Bypass -File tests\test_agent_download.ps1
```

1.04 运行时锁定 8 个资产分组（`dependencies.json` 中的 `groups`），将 ~200 MiB `tools/zig` 移至仅构建期使用的 `build_only_groups`，不再打包进用户分发目录；预编译相机侧工作器 `app/rpc_worker/libJit_template.so`（18,344 B）随 `app/` 源码一并纳入完整性清单，成品总大小约 **60.3 MiB**。下载来源、摘要和许可见 `assets-sources.json` 与 [THIRD_PARTY.md](THIRD_PARTY.md)。

版本来自 `app/product_version.py`（当前为 **`1.04`**，Agent `build_id` 为 **`1.04-agent-20261223-r1`**），必须与 `dependencies.json` 一致。输入/输出目录分开，构建不得覆盖用户安装目录或记录。

检查范围见[离线测试说明](tests/OFFLINE.md)。测试使用临时目录和替身，报告记录缺失范围及平台跳过；离线 PASS 不表示全新 Windows、真实 UAC/驱动或相机安装验收通过。下载器测试使用惰性 ZIP，不联网或执行其中的 EXE。

发布时保存源码提交、构建标识、ZIP 字节数和 SHA-256，填写上层 `resources.json`。ZIP 中只放干净的成品，不带备份、运行记录或个人配置。运行源码和第三方依赖遵循各自许可。

现有正式 ZIP 不因源码提交而变化。需要替换时应从统一源码重新构建、核对并发布新构建标识，再更新资源清单。不得把更新过的说明文档误记成旧包已经包含的内容。

桌面和 Agent 从相同源码构建，分发根目录分别为 `M4相机工具_1.04` 和 `M4Agent_1.04`；核心文件与 EXE 必须逐字一致。源码只维护 `software/`，`agent/source/` 仅保留迁移入口。
