# 修改原理与位置

适用模型：Sony ILCE-7M4（A7M4），模型标识 `01030081`。以下是已核对布局的修改位置，不是通用固件搜索替换规则。所有地址与补丁均需先核对完整库、ELF 映射、原指令和调用语义。

## 1. 普通 USB 服务入口与常驻预编译 RPC 工作器（1.04）

### Windows 驱动与连接层
- 桌面端通过 Windows 原生 `SetupAPI` + `CfgMgr32`（[win_usb_driver.py](software/app/workflow/win_usb_driver.py)）枚举 Sony `054C:0DA5`（普通大容量存储）与 `054C:0336`（服务模式），单次会话仅允许连接 1 台 M4。
- 仅在需要安装/切换 WinUSB 或卸载 M4 专属 OEM 驱动包时按需通过 `ShellExecuteExW("runas")` 弹一次 UAC，使用已锁定哈希的 `tools/driver/`（`ilce-7m4.inf`、`ilce-7m4-svc.inf` 及对应 `.cat`）配合 `pnputil` 与 `UpdateDriverForPlugAndPlayDevicesW` 完成切换；已就绪则零提权直接复用。
- 卸载恢复 `USBSTOR` 时只移除硬件 ID 严格限定在 `{054C:0DA5, 054C:0336}` 内的 OEM 包，且若 `pnputil /delete-driver` 等待超过 8 秒而相机已切回 `USBSTOR`，会自动对已验证的相机 USB Hub 端口触发一次 `IOCTL_USB_HUB_CYCLE_PORT` 软重枚举以加速完成。

### 相机侧预编译常驻工作器（零运行时编译）
- 通过 Senser/Jiritsu 服务协议（`PID 0DA5 → first4 认证 → PID 0336 → keyappend 认证`）向 `/tmp/jiritsu/libJit.so` 上传构建期预编译的单模板 ELF（[libJit_template.so](software/app/rpc_worker/libJit_template.so)，18,344 字节，`DT_INIT` 入口、`DT_NEEDED = 0`、仅 `R_AARCH64_RELATIVE` 重定位）。
- 主机每次仅修补模板中 128 字节 `M4BT0001` 配置槽位（填入 16 字节会话 nonce、`/tmp_wbshd/m4rpc_<nonce>` 目录与空闲超时），`_init` 自动解压内置 LZSS 静态 AArch64 工作器并双 `fork` 脱离父进程以 `EUID 0` 常驻运行（[bootstrap.c](software/app/rpc_worker/bootstrap.c)、[worker.c](software/app/rpc_worker/worker.c)）。
- 1.04 桌面端点击「进入服务模式」后保持 `PID 0336` 与常驻工作器在线（默认 1800 秒空闲超时，每次 RPC 自动续期），后续连续执行备份、修改版本号、免签、还原均复用同一通道，直至点击「恢复 USB」时发送 `OP_EXIT` 清理临时目录并执行 `SenserAuth.stop()` 退出服务模式。
- 分区读回使用 `OP_READ_BLOCK` 256 KiB 流式单缓冲（相机 tmpfs 占用 `< 1 MiB`），每块核对 SHA-256，并在整分区读完后结合板端 `OP_HASH_BLOCK` 做全分区 SHA-256 交叉校验。

## 2. 第一步：持久化版本号修改（`/setting/updater/dat4` · 1.04 新增）

为使相机原生拍摄菜单「版本／软件更新」直接放行自定义 `6.01+` 包或官方 `6.02` 包（取消旧版 600 秒 RAM 菜单倒计时），1.04 通过 `OP_WRITE_DAT4` 修改挂载于 `/setting`（`/dev/nflasha2`，VFAT `rw`）的 2 字节小端 BCD 版本文件 `/setting/updater/dat4`：

| 逻辑版本号 | 文件字节（2 B 小端 BCD） | 用途说明 |
|---|---|---|
| `6.02` | `02 06` | 索尼官方 6.02 原始值 |
| `6.01` | `01 06` | 本项目自定义固件常用标签 |
| **`6.00`** | **`00 06`** | **1.04 推荐目标值**（低于 `6.01+` 与 `6.02`，重启相机一次后原生菜单直接允许更新） |

安全写入序列（不直接对已挂载的 `/dev/nflasha2` 块设备做裸写）：
1. 校验 `/setting` 以 `rw` 挂载，读取当前 2 字节并校验与主机期望旧值一致；主机侧先保存不可覆盖备份 `backups/body_<指纹>/dat4_<原版本>_<时间戳>.orig`。
2. 在 `/setting/updater/` 同目录写入临时文件 `dat4.tmp` → `fsync` → 回读比对 2 字节 → 原子 `rename` 替换 `dat4` → 目录 `fsync` + 全局 `sync` → 最终回读核验。
3. 拔线并重启相机一次后，机身版本页与拍摄菜单更新入口即按新版本号生效。

## 3. 第二步：`p1` 更新环境四点免签跨版本放行（`/dev/cnflasha1`）

完整 `/dev/cnflasha1` 为 **25,100,288 字节**。其 FAT 卷为 **19,377,152 字节**；包内 FAT 成员不能代替整分区备份。修改 `boot/initrd.img` 的 SquashFS 内容后重建容器及 `p1chksum`，保留设备文件、元数据、其他内容和分区尾部。

下表偏移属于解包后的库文件，原始字节与修改字节均按文件中的小端顺序表示：

| 文件／函数 | 文件偏移 | 原字节 | 修改字节 | 语义 |
|---|---:|---|---|---|
| `usr/lib/libsdfileinputupdaterapi.so` / `SignatureVerification::VerifySignature` | `0xABF0` | `fd7bbba9fd030091` | `00008052c0035fd6` | `mov w0,#0; ret`，签名验签返回成功 |
| 同上 / `SDUUDConditionChecker::isVersionOK` | `0x9FD4` | `220440b900008052` | `20008052c0035fd6` | `mov w0,#1; ret`，版本条件返回布尔真 |
| `usr/lib/libupdatercorecommon.so` / `RVchk4PI::chkFirmInfo_before` | `0xD208` | `13008012` | `13008052` | 局部拒绝结果 `w19=-1` 改为 `w19=0` |
| 同上 | `0xD27C` | `f3c39f5a` | `13008052` | 另一局部版本拒绝结果改为成功 |

- 签名状态 **0** 和版本布尔 **1** 不能混用；强制 `isVersionOK` 返回 `0` 会导致更新被拒绝。工具还会核验调用方与虚表，遇到未知或混合状态立即零写入中止。
- 官方起点保留官方 `etc/VerificationKey.pem` 和四个原 `verifyKey` 入口；已验证的自定义起点保留其已有公钥及 `verifyKey` 状态。写入上述四点补丁不要求把所有相机的公钥换成作者公钥。
- 写入事务（`OP_P1_COMMIT`）严格执行：校验 `cnflasha1` 未挂载 + `O_EXCL` 打开 → 整盘写前 SHA-256 比对 → 校验差异表与全部窗口的 before/after SHA-256 → 逐窗写前校验并写入（任何一步失败自动逆序回滚）→ `fsync` + 整盘写后 SHA-256 核对 → 主机端再执行一次同会话 256 KiB 独立完整回读校验。

## 4. 历史 1.00–1.03 方案归档：拍摄系统 600 秒 RAM 菜单窗口

> [!NOTE]
> **1.04 起已由第 2 节的持久化 `/setting/updater/dat4` 修改取代**，以下两处 RAM 偏移保留供历史版本维护与逆向参考。

| 组件 | ELF 相对虚拟地址 | 原字节 → 修改字节 | 语义 |
|---|---:|---|---|
| `libupdaterufp.so` | `0x1F50` | `00c84479` → `00c08052` | 局部比较的机身版本改为 `mov w0,#0x600`（即 `6.00`） |
| `appFw.so` | `0x265B2C8` | `e3050054` → `2f000014` | 条件 `b.lo` 改为同目标无条件分支，避免卡版本较旧或相同禁用更新入口 |

## 5. 目标 `BODYDATA.DAT` 与再次更新 / 恢复官方

当前相机里的接收端决定此次包是否被接受；仅修改待安装 DAT 内的更新器不能替代当前接收端补丁。安装完成后，目标包的 `p1` 会成为下一次更新的接收端；因此目标包也必须保留正确的签名状态与版本布尔语义，才能继续按正常菜单安装官方 6.02 或升级新自定义包。

已验证自定义目标包含作者公钥、四库 `verifyKey` 成功返回以及上述 `p1` 补丁。四个 `verifyKey` 文件偏移为：`libsdfileinputupdaterapi.so +0xA9A8`、`libupdaterapi.so +0x13324`、`libseninputupdaterapi.so +0x5244`、`libuudfileinputupdaterapi.so +0x95AC`，既有桩均为 `00008052c0035fd6`。

DAT 内保留原官方 256 字节签名，但修改后的内容与该签名不匹配；此处没有生成官方有效签名。兼容性配方见 [patches.json](patches.json)，历史样本身份及验收范围见 [VALIDATION.md](VALIDATION.md)。
