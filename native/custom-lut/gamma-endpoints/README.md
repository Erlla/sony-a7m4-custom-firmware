# 自定义 LUT Gamma 可变末点（AP + CP）

[精确布局与地址清单](reference-layout.json) · [验证记录](validation.json) · [源码补丁](source-changes.patch) · [方法 08 说明](../../../methods/08-custom-lut/README.md)

## 背景与校验合同

早期自定义 LUT 固件在 AP 与 CP 中将 Gamma 曲线末点写死为固定常量（取景 `122844`，照片 `130944` / `130945`）。导入原生参数迁移 JSON（例如 `live.gamma` 末点为 `130944` 而非 `122844` 的滤镜，或 R5 照片末点 `131071`）时，AP `p4_json_compile` 会返回 `-11 (P4J_NATIVE)`，在快扫模式下由 `p4_library_import` 映射为 `P4L_CHANGED`（界面显示“卡已移除”）。

本修改在 **AP 与 CP 同步移除固定末点校验**，保持原有的安全与数值合同：
- 照片与取景 Gamma 均可在原有 18 位范围内指定任意非零末点（`1..262143`）；
- 曲线仍须从 `0` 开始、单调非递减、128 采样分段有效、全部 129 点不超过 `262143`；
- 记录偏移 `0x220`（字节 `544..547`）处的 32 位小端控制字必须等于 `Y[128]`；
- 除 `0x220..0x223` 外的其余控制模板字节严格保持原厂/M4 模板校验；
- CP 强度混合（10%–100%）沿用实际 Y 值与固定 ST 曲线混合，派生校验 `p6n_validate_pair` 校验可达范围 `[mixed(st, 1, s), mixed(st, 262143, s)]`；旧滤镜解码与混合结果完全不变。

> 此变更必须**同时部署到 AP 与 CP** 才会生效。

## 方式一：独立二进制修补源码（推荐，对齐主线 6.01）

无需私有完整 LUT 源码树，直接使用本目录的独立无重定位 C 源码修补已含 LUT 框架的 `appFw.so` 与 `cpapp-b.bin`：

### 1. AP `appFw.so`（[`lut_gamma_endpoints.c`](lut_gamma_endpoints.c)）

- 纯独立 AArch64 C，零可写全局变量、零动态重定位（ASLR 安全）。
- 编译后链接进组合 AP RX 段，并将原固定校验入口直接无条件跳转替换：
  - `0x0903bab8`（原 `live_valid`，原始字节 `c00900b4`）→ `b lut_live_valid`
  - `0x0903d158`（原 `gamma_valid`，原始字节 `200100b4`）→ `b lut_gamma_valid`

```powershell
zig cc -target aarch64-freestanding-none -O2 -fno-lto -mgeneral-regs-only `
  -ffreestanding -fno-builtin -fno-stack-protector `
  -fno-unwind-tables -fno-asynchronous-unwind-tables `
  -Wall -Wextra -Werror `
  -c native/custom-lut/gamma-endpoints/lut_gamma_endpoints.c `
  -o output/lut_gamma_endpoints.o
```

### 2. CP `cpapp-b.bin`（[`cp_gamma_endpoints.c`](cp_gamma_endpoints.c) + [`cp_gamma.ld`](cp_gamma.ld)）

- 在已受扩展 CRC（`0x00ba5a14`，覆盖 `0x00120000..0x00128000`）保护的原位槽内原地替换 3 个函数，不占用额外 RX 洞空间，空余字节以 Thumb NOP（`00bf`）填充：
  - `.cp_gamma_live`：`0x00126070..0x0012610c`（156 B），入口 `cp_live_valid_part0`，替换 `live_valid.part.0`
  - `.cp_gamma_p6`：`0x001262a8..0x001264ec`（580 B），入口 `cp_p6n_validate_pair`，替换 `p6n_validate_pair`
  - `.cp_gamma_photo`：`0x00126710..0x00126818`（264 B），入口 `cp_gamma_valid`，替换 `gamma_valid`
- 写入后重算扩展 CRC `0x00ba5a14`（`zlib.crc32(cp[0x120000:0x128000])`）。

独立编译命令：

```powershell
zig cc -target thumb-freestanding-eabihf -mcpu=cortex_a9 `
  -mthumb -mno-unaligned-access -Oz -g -std=c11 `
  -ffreestanding -fno-builtin -fno-stack-protector `
  -fno-unwind-tables -fno-asynchronous-unwind-tables `
  -nostdlib -Wall -Wextra -Werror `
  -Wl,--build-id=none,-e,cp_p6n_validate_pair `
  -Wl,-u,cp_live_valid_part0 -Wl,-u,cp_p6n_validate_pair -Wl,-u,cp_gamma_valid `
  -Wl,-T,native/custom-lut/gamma-endpoints/cp_gamma.ld `
  native/custom-lut/gamma-endpoints/cp_gamma_endpoints.c `
  -o output/cp_gamma_endpoints.elf
```

统一 CP 构建脚本 [`native/open-gate/build_og_cp_avcam.py`](../../open-gate/build_og_cp_avcam.py) 默认已集成此 CP 原位替换（可用 `--no-gamma-endpoints` 关闭）。

## 方式二：从 LUT 源码树应用补丁（[`source-changes.patch`](source-changes.patch)）

若本地拥有包含 `20261021/task28_p1_runtime_codec`、`20261023_p3_native_engine` 和 `20261027_p6_reclaim` 的 LUT 源码工作副本，也可直接应用源码补丁并重编 AP 与 CP：

```powershell
git apply --check native/custom-lut/gamma-endpoints/source-changes.patch
git apply native/custom-lut/gamma-endpoints/source-changes.patch
```

适配 R5 预设时，照片部分可保留 `131071` 和前 128 个 Y 值，取景部分亦可保留任意非零 18 位末点（如 `130944`）；各记录仍须采用对应的 M4 控制模板、同步 `0x220` 并重算 `payload_sha256`。

## English

Both AP and CP validators now accept record-defined nonzero 18-bit Gamma endpoints (`1..262143`) on photo and live branches instead of rejecting curves whose endpoint differs from fixed factory constants (`122844` / `130944` / `130945`). The curve must still start at `0`, be monotonic nondecreasing, sum to 128 sampling intervals, match the little-endian endpoint control word at offset `0x220`, and preserve all non-endpoint M4 control template bytes. Derived strength checks (`p6n_validate_pair`) validate the reachable blended range `[mixed(st, 1, s), mixed(st, 262143, s)]` for strengths `10%..100%`.

Two deployment paths are provided (both AP and CP must be updated together):
1. **Standalone binary patching (recommended)**: compile [`lut_gamma_endpoints.c`](lut_gamma_endpoints.c) for AArch64 (`appFw.so` hooks `0x0903bab8` and `0x0903d158`) and [`cp_gamma_endpoints.c`](cp_gamma_endpoints.c) with [`cp_gamma.ld`](cp_gamma.ld) for Thumb-2 in-place replacement of the three CP validators inside `0x00120000..0x00128000` (recomputing CRC `0x00ba5a14`; integrated by default in [`native/open-gate/build_og_cp_avcam.py`](../../open-gate/build_og_cp_avcam.py)). Exact addresses and original bytes are listed in [`reference-layout.json`](reference-layout.json).
2. **Source-tree patch**: apply [`source-changes.patch`](source-changes.patch) to a matching LUT source checkout and rebuild both processors.
