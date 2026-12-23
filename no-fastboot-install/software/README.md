# M4 相机工具 / AI Agent 1.04 源码

桌面端与 AI Agent 使用本目录的同一套预编译相机工作器、版本管理、p1 免签放行与连接恢复逻辑。普通用户下载成品，不需要 Python、Git 或编译器。

- [桌面下载（1.04）](https://github.com/Erlla/sony-a7m4-custom-firmware/releases/tag/M4%E7%9B%B8%E6%9C%BA%E5%B7%A5%E5%85%B7-v0.1.4)
- [AI Agent 入口](../agent/README.md) · [操作提示词](../agent/PROMPT.zh-CN.md) · [资源清单](../agent/resources.json)
- [English](README.en.md) · [构建与发布](RELEASING.md) · [源码来源](SOURCE.json)

## 1.04 改进

1. **常驻服务模式 + 四模块解耦流程（消除反复进退服务模式耗时）**：
   - **进入服务模式**与**恢复 USB**为顶部独立功能（除非驱动报错需重启电脑，否则任何时候都能独立触发）。
   - 进入服务模式后保持 `PID 0336` 与预编译相机工作器在线，后续所有操作零重复切驱动、零重复认证：
     - **备份**：仅使用 **USB 256 KiB 流式备份到电脑**（`< 1 MiB` 相机 tmpfs 占用 + `OP_HASH_BLOCK` 全分区 SHA-256 校验）。
     - **刷写（两步）**：**第一步：修改版本号**（`/setting/updater/dat4` 原子设为 `6.00`，自动备份原版本）；**第二步：免签**（先完整备份 `/dev/cnflasha1` 并检验兼容性，写入 4 点免签跨版本放行补丁 `VerifySignature -> 0` / `isVersionOK -> 1` / 两处 `chkFirmInfo_before -> w19=0` 并同会话独立完整回读校验；另提供本地备份还原入口）。
   - 全部完成后点击**恢复 USB**，自动退出工作器与服务模式并恢复普通 `USBSTOR` 驱动；用户重启相机一次即可随时在原生拍摄菜单手动安装 `BODYDATA.DAT`（取消 600 秒倒计时）。
2. **预编译单模板常驻 AArch64 RPC 工作器（零运行时编译）**：新增 `app/rpc_worker/libJit_template.so`（约 18 KiB，LZSS 压缩静态 worker + 128 B 配置槽位），每次连接只修补 128 字节 `M4BT0001` 槽位即直启。用户便携包不再携带 ~200 MiB `tools/zig`，总体积由约 255 MiB 降至约 60 MiB。
3. **256 KiB 流式分块读与板端全盘校验**：`OP_READ_BLOCK` 每次复用单个 tmpfs 传输文件（占用 `< 1 MiB` 内存，替代旧版 766 个 32 KiB 文件），并结合 `OP_HASH_BLOCK` 做整盘 SHA-256 交叉校验。
4. **4 页签桌面工具箱与同步 AI Agent API**：桌面端提供「一键准备升级」「版本号管理 (dat4)」「更新器与还原 (p1)」「分区备份（支持机身 SD 卡 `A7IV_BACKUP/` 直拷或 USB 流式传电脑）」；`--agent doctor/status/start/resume/recover-usb` CLI 入口保持兼容，同步切至 1.04 单会话流。
5. **同一电脑逐台支持多台 M4 机身**：驱动授权改为“机型级初始化 + 单次会话动态锁机”（`body_scope = any_single_ilce_7m4`），不再把同一 Windows 账号永久锁死在第一台机身；每次操作仍严格要求同一时刻仅连接 1 台 M4、中途禁止换机，本地 `p1`/`dat4` 备份自动按机身指纹分目录存放（`backups/body_<8位指纹>/`）。

固件兼容性仍按实际库内容与偏移规则判断，显示版本号不设白名单；若更新器不兼容，在任何写入（含 `dat4`）之前即中止，确保零写入。

## 使用范围

桌面默认启动 `M4相机工具.exe`；Agent 调用同一原生入口的 `--agent doctor/status/start/resume/recover-usb`。软件不读取、检查、复制或安装 `BODYDATA.DAT`，卡升级由用户在相机上执行。每次操作只做完整性校验，不运行开发故障测试。

普通连接恢复、p1/dat4 备份、原子提交与独立完整回读均分别留存证据。驱动任务要求 Windows 重启时必须真正重启电脑。原生入口保留完整性检查、受保护运行目录和读句柄缓存；未提供 Authenticode 签名，完整性校验不代表杀毒软件不会误报。

## 构建

开发电脑需要 Windows x64、Python 3.12+ 和系统 C# 编译器；用户运行包自带依赖（不含 `tools/zig`）。若重新编译 `app/rpc_worker/libJit_template.so`（源码变更时），开发机需提供 Zig 0.15.2（通过 `--zig` 或旧资产包中的 `tools/zig`）。

```powershell
py -3 -I -B prepare_assets.py --download --cache D:\M4-cache --output D:\M4-assets
# 也可 --from-package D:\可信便携包.zip，离线提取锁定资产。
py -3 -I -B build.py --assets D:\M4-assets --output D:\M4-build
D:\M4-build\M4相机工具.exe --verify
py -3 -I -B tests\run_offline.py --package D:\M4-build --report D:\M4-tests.json
```

运行时资产组锁定 8 个分组（`tools/zig` 转为仅开发构建期使用的 `build_only_groups`，不再打包进用户分发目录）。输入包只提供匹配资产；`app` 来自当前源码，不复制旧状态和固件。构建只允许新输出目录。版本统一为 **1.04**，Agent `build_id` 为 **1.04-agent-20261223-r1**。

包级测试使用一次性临时副本和替身，不得对用户安装目录运行。详见[离线检查](tests/OFFLINE.md)与[故障矩阵](tests/FAULT_MATRIX.md)。干净 Windows、实际 UAC/驱动和真机实测仍需分别验收；离线 PASS 不等于实机通过。

## 参考与许可

- 免 Fastboot 方案参考 [YuuLuo/a7c2-camera-tools](https://github.com/YuuLuo/a7c2-camera-tools)。
- 连接状态、驱动复用及恢复分离参考 [QAQLeonard/a7c2-tools](https://github.com/QAQLeonard/a7c2-tools/tree/ef7db116e13e37be91e9af20360dc9bba8d64a9b)。
- 预编译单模板常驻 RPC 工作器、256 KiB 流式分块读、`/setting/updater/dat4` 持久化版本绕过以及 4 点 p1 更新器放行思路参考 [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions)（GPLv3）。

第三方运行组件沿用各自许可，见 [THIRD_PARTY.md](THIRD_PARTY.md)。公开源码与运行包不含完整固件、相机固件库、机身绑定、p1 备份或私人日志。
