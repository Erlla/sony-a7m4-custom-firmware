# M4 相机工具 1.04

- **预编译单模板 + 常驻 RPC 工作器**：构建期用 Zig 预编译 AArch64 `app/rpc_worker/libJit_template.so`（仅 18 KB，LZSS 压缩静态 `worker.elf` + 128B `M4BT0001` 配置槽），运行期零编译，成品包移除 200 MiB `tools/zig`，解压体积缩减约 78%。
- **单次服务会话 + 持久化 `dat4` 版本改写（取代 600 秒 RAM 菜单窗口）**：一键流程在单次会话内完成「256 KiB 流式备份完整 `p1` 并核验兼容性 → 备份原版本号并将 `/setting/updater/dat4` 原子设为 `6.00` → 写入 `p1` 四点免签跨版本放行（`VerifySignature=0`、`isVersionOK=1`、`chkFirmInfo_before` 两处）→ 同会话独立完整回读校验 → 自动尝试恢复普通 USB」。完成后拔线重启相机一次即可在原生菜单手动安装，无 10 分钟倒计时限制。
- **低内存 256 KiB 流式读回**：读 `p1` 时相机 tmpfs 占用从 ~25 MiB 降至 < 1 MiB，每块核对 SHA-256 并经 `OP_HASH_BLOCK` 做整分区实时哈希交叉复核；提交差异窗口时省去重复的逐窗 USB 回读（由相机 `OP_P1_COMMIT` 写前统一核对全表与全窗 SHA-256）。
- **四模块解耦 + 常驻服务模式（彻底消除反复进退服务模式耗时）**：桌面端精简为 **进入服务模式**（顶部独立）、**备份（纯 USB 流式备份）**、**刷写（第一步：修改版本号 → 第二步：免签 + 可选 p1 还原）**、**恢复 USB**（顶部独立）。「进入服务模式」与「恢复 USB」永远独立可用（除非 Windows 驱动报错需重启电脑）；进入服务模式后保持 `PID 0336` 与常驻 RPC 工作器在线，连续执行多次备份、改版本号、免签无需重复切换驱动或重连 USB。
- **AI Agent 1.04 同步精简**：统一到单会话流程（`1.04-agent-20261223-r1`），移除 600 秒倒计时与二次菜单会话续接复杂度。
- **同一台电脑逐台支持多台 M4 机身 + 原生 SetupAPI 驱动引擎**：桌面端「进入服务模式」与「恢复 USB」改用 Windows 原生 `SetupAPI/CfgMgr32` 检测与按需 UAC 直调 `pnputil`/`UpdateDriverForPlugAndPlayDevicesW`，彻底移除旧版 `ProgramData` 计划任务 Broker 与 `NEEDS_REVIEW` 全局锁死；已安装 WinUSB 时零提权复用，卸载时仅备份并移除严格属于 `054C:0DA5`/`054C:0336` 的 OEM 包；本地备份自动按机身指纹分目录归档（`backups/body_<8位指纹>/`）。

参考致谢：常驻预编译 RPC Worker、`dat4` 原子修改与板端直拷 SD 卡设计参考了 [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions)（GPLv3）。
