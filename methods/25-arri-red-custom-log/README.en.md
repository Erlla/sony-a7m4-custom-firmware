# Method 25: Native ISP Frontend 5-Profile Custom Log (ARRI LogC3 / RED Log3G10 / V-Log / F-Log2 / F-Log2 C)

[中文](README.md) · [Native Source & Architecture](../../native/arri-red-custom-log/README.md) · [Layout Manifest](../../native/arri-red-custom-log/reference-layout.json) · [New features](../../README.en.md#2-modification-methods)

Extends Sony ILCE-7M4's (A7 IV) native **Log Shooting** pipeline directly inside the CP ISP frontend, adding **5 native Log profiles** under **`Exposure/Color → Color/Tone → Log Shooting Setting → Color Gamut`** (Base ISO 800): **`ARRI LogC3 / AWG3`**, **`RED Log3G10 / RWG`**, **`V-Log / V-Gamut`** (Panasonic), **`F-Log2 / F-Gamut`** (FUJIFILM), and **`F-Log2 C / F-Gamut C`** (FUJIFILM), with custom 11-segment Gamma tables, 13-illuminant 3×3 color matrices, 16-slot MR persistence, User `.cube` LUT monitoring (including `YC2RGB +0x00A0` zero-offset L1D bypass fix and Cine EI unity EIGAIN guard), and Album `0x41..0x45` playback LUT integration.

---

## Architecture & Data Path

```mermaid
flowchart TD
    subgraph AP["AP Side: 8-Row Color Gamut Menu & 16-Slot Persistence (log_profile_ap.c)"]
        MENU["Exposure/Color -> Color/Tone -> Log Shooting Setting -> Color Gamut (PRMID 1439)
[0] S-Gamut3.Cine / S-Log3 (stock raw=0)
[1] S-Gamut3 / S-Log3 (stock raw=1)
[2] ARRI LogC3 / AWG3 (alias 5654, UXC 0x0204E8FF..0x0204E900)
[3] RED Log3G10 / RWG (alias 5655, UXC 0x0204E901..0x0204E902)
[4] V-Log / V-Gamut (alias 5656, UXC 0x0204E93B..0x0204E93C)
[5] F-Log2 / F-Gamut (alias 5657, UXC 0x0204E93D..0x0204E93E)
[6] F-Log2 C / F-Gamut C (alias 5660, UXC 0x0204E93F..0x0204E940)
[7] '-' (stock placeholder raw=2)"]
        STORE["16-Slot Atomic Persistence (/setting/log_profile.bin, 'OLP1' 32 B)
Movie Normal + Body MR1..3 + Card M1..M4
S&Q Normal + Body MR1..3 + Card M1..M4
Stock PRMID 1439 strictly stays in {0, 1, 2} (zero model/NVRAM corruption)"]
        GUARD["Select LUT & Embed LUT File Protection
Grays out S-Log3-only built-ins (s709 / 709(800%)) while Custom Log 1..5 is active
Suppresses erroneous SL3SG3*.cube embedding while keeping User .cube LUTs active"]
        MENU --> STORE
        MENU --> GUARD
    end

    subgraph CP["CP Side: Native ISP Frontend Gamma & 3x3 Matrix Engine (custom_log_cp.c + custom_log_tables.h)"]
        IPC["CMD 0x4000 'OGCP' op=5 (queue 0x90030001)
Atomically syncs profile mode @ 0x01566830 (0=S-Log3, 1=ARRI, 2=RED, 3=V-Log, 4=F-Log2, 5=F-Log2 C)"]
        GAMMA["Hook 1: GetMainGamma (0x003D072A)
Active only in Movie/S&Q Log when hitting Row 31 (S-Log3) across ISO contexts c0..c6
Supplies 572 B 129-point LogC3 / Log3G10 / V-Log / F-Log2 tables (4x7x572 B = 16016 B)"]
        MAT["Hook 2: Color Matrix Builder (0x006A4D4A) + VFX MLUT Guards
Interpolates 5 unit-row-sum Q10 6-param matrices across 13 illuminants (5x13x6 = 780 B)
Zeros YC2RGB +0x00A0 on L1D bypass; keeps hardware EIGAIN at unity for Custom Log 1..5"]
        IPC --> GAMMA
        IPC --> MAT
    end

    subgraph REC["Recording Metadata & Album Playback (libmpr.so + ap_playback_lut.c)"]
        MPR["MP4 / NRT / KLV Metadata Tagging (op 0x4F03 modes 0..5)
ARRI->0x41(user1) / RED->0x42(user2) / V-Log->0x43(user3) / F-Log2->0x44(user4) / F-Log2 C->0x45(user5)
Prevents misidentification as S-Log3 in Album playback"]
        PB["Album Movie Playback 3D-LUT Integration
Recognizes 0x41..0x45 clips and applies embedded or active User viewing .cube LUT"]
        MPR --> PB
    end

    STORE -->|"CMD 0x4000 'OGCP' op=5"| IPC
    GAMMA --> MPR
    MAT --> MPR
```

---

## Key Capabilities & Design

1. **Native ISP Frontend Encoding (5 Profiles)**:
   - [`gen_custom_log_tables.py`](../../native/arri-red-custom-log/gen_custom_log_tables.py) derives the full 7-context (`c0..c6`) 129-point Gamma records (`4 × 7 × 572 B = 16,016 B`) and 13-illuminant (`2000K..20000K`) unit-row-sum Q10 6-parameter matrices (`5 × 13 × 6 × 2 B = 780 B`) for **ARRI LogC3 (EI 800) / AWG3**, **RED Log3G10 (IPP2) / RWG**, **Panasonic V-Log / V-Gamut**, **FUJIFILM F-Log2 / F-Gamut**, and **FUJIFILM F-Log2 C / F-Gamut C** (Modes 4 & 5 share the F-Log2 1D transfer curve) via exact D65 CIE XYZ gamut transforms from Sony's stock S-Gamut3 carrier.
   - CP hooks ([`custom_log_cp.c`](../../native/arri-red-custom-log/custom_log_cp.c), [`custom_log_cp_hooks.S`](../../native/arri-red-custom-log/custom_log_cp_hooks.S)) activate strictly for Movie/S&Q Log shooting when Row 31 (`S-Log3`) and S-Gamut3 carrier (`0x25` / `0x11`) are active, while `vfx_mlut.c` zeroes `YC2RGB +0x00A0` on `L1D_A/B` bypass and holds Cine EI `EIGAIN` at unity whenever Custom Log 1..5 is active. Stills and standard profiles pass through untouched.
2. **Native 8-Row Menu & 16-Slot MR Persistence**:
   - [`log_profile_ap.c`](../../native/arri-red-custom-log/log_profile_ap.c) expands `Color Gamut` (`PRMID 1439`) to 8 rows (`aliases 5654 / 5655 / 5656 / 5657 / 5660`, UXC `0x0204E8FF..0x0204E902` & `0x0204E93B..0x0204E940`) while keeping Sony's underlying model value strictly within `{0, 1, 2}` (using S-Gamut3 as carrier) so stock Backup/MR/Inhibit tables remain clean.
   - Persists all **16 independent slots** (Movie Normal, Body `MR1–3`, Card `M1–4`, plus S&Q Normal, Body `MR1–3`, Card `M1–4`) atomically in `/setting/log_profile.bin` (`32 B` `'OLP1'` checksummed, modes `0..5`).
3. **3D-LUT Monitoring & Playback Isolation**:
   - Automatically grays out S-Log3-only built-in LUTs (`s709` and `709(800%)`) and suppresses erroneous `SL3SG3*.cube` embedding while any Custom Log profile (1..5) is active, while keeping User `.cube` LUTs from [Method 16](../16-native-3d-lut/README.en.md) fully usable for monitoring and embedding.
   - Tags recorded clips with custom NRT (`user1..user5`) and KLV (`0x0401..0x0405`) gamma IDs `0x41..0x45` for seamless Album playback LUT resolution in [Method 21](../21-album-playback-3d-lut/README.en.md).

---

## Usage

1. Switch the camera to **Movie** or **S&Q** mode.
2. Open **`MENU → Exposure/Color → Color/Tone → Log Shooting Setting`**:
   - Set **`Log Shooting`** to **`On (Flexible ISO)`**;
   - Open **`Color Gamut`** and select **`ARRI LogC3 / AWG3`**, **`RED Log3G10 / RWG`**, **`V-Log / V-Gamut`**, **`F-Log2 / F-Gamut`**, or **`F-Log2 C / F-Gamut C`**.
3. (Recommended) Import a matching viewing `.cube` LUT via **`Manage User LUTs`** (from card root `LUT/`), select it in **`Select LUT`**, and turn **`Display LUT`** On for accurate live monitoring while recording clean Log footage.
4. In post-production (DaVinci Resolve, Premiere Pro, etc.), set the matching Color Space Transform / LUT for the selected Log profile.

---

## Source Layout & Validation Scope

- **Native source**: [`native/arri-red-custom-log/`](../../native/arri-red-custom-log/README.md) (`gen_custom_log_tables.py`, `custom_log_tables.h`, `custom_log_cp.c`, `custom_log_cp_hooks.S`, `log_profile_ap.c`, `reference-layout.json`).
- **Validation**:
  - Mathematical self-checks verify stock 7×129 S-Log3 curve agreement (`≤ 1 LSB`), unit-row-sum Q10 quantization error `< 0.001` across all 13 illuminants, and monotonic `[0..131071]` Gamma records.
  - Offline CP ARMv7 Thumb-2 and AP 2× ASLR Unicorn regressions verify the 5-row menu, 16-slot persistence, built-in S-Log3 LUT gray-out/embed suppression, and `0x41`/`0x42` Album playback mapping.
- **Boundaries**:
  - Active only in Movie / S&Q Log Shooting (Flexible ISO); does not alter Stills, `PPLUT1–4`, or Creative Looks.
  - Encodes the IMX710 sensor signal into standard ARRI LogC3 / AWG3 or RED Log3G10 / RWG mathematical spaces; physical dynamic range and highlight roll-off remain governed by the A7 IV sensor.
