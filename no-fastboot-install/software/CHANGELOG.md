# M4 相机工具 1.04

- **预编译单模板 + 常驻 RPC 工作器**：构建期用 Zig 预编译 AArch64 `app/rpc_worker/libJit_template.so`（仅 18 KB，LZSS 压缩静态 `worker.elf` + 128B `M4BT0001` 配置槽），运行期零编译，成品包移除 200 MiB `tools/zig`，解压体积缩减约 78%。
- **单次服务会话 + 持久化 `dat4` 版本改写（取代 600 秒 RAM 菜单窗口）**：一键流程在单次会话内完成「256 KiB 流式备份完整 `p1` 并核验兼容性 → 备份原版本号并将 `/setting/updater/dat4` 原子设为 `6.00` → 写入 `p1` 四点免签跨版本放行（`VerifySignature=0`、`isVersionOK=1`、`chkFirmInfo_before` 两处）→ 同会话独立完整回读校验 → 自动尝试恢复普通 USB」。完成后拔线重启相机一次即可在原生菜单手动安装，无 10 分钟倒计时限制。
- **低内存 256 KiB 流式读回**：读 `p1` 时相机 tmpfs 占用从 ~25 MiB 降至 < 1 MiB，每块核对 SHA-256 并经 `OP_HASH_BLOCK` 做整分区实时哈希交叉复核；提交差异窗口时省去重复的逐窗 USB 回读（由相机 `OP_P1_COMMIT` 写前统一核对全表与全窗 SHA-256）。
- **四标签桌面工具箱界面**：除「一键准备升级」外，新增「版本号管理 (`dat4`)」、「更新器与还原 (`p1`)」与「分区备份（支持板端高速直拷相机 SD 卡 `A7IV_BACKUP/` 或 USB 流式保存到电脑）」。
- **AI Agent 1.04 同步精简**：统一到单会话流程（`1.04-agent-20261223-r1`），移除 600 秒倒计时与二次菜单会话续接复杂度。
- **同一台电脑逐台支持多台 M4 机身**：驱动授权升级为“机型级初始化 + 单次会话动态锁机”（`body_scope = any_single_ilce_7m4`），不再永久锁死在首台机身；每次操作仍严格限定同一时刻仅连 1 台 M4 且中途禁止换机，本地备份自动按机身指纹分目录归档（`backups/body_<8位指纹>/`）并在还原下拉框标明来源机身。

参考致谢：常驻预编译 RPC Worker、`dat4` 原子修改与板端直拷 SD 卡设计参考了 [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions)（GPLv3）。
