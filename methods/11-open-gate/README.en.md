# Method 11: OpenGate (3:2 Full-Sensor Video: 4K / 5.7K, NTSC 24p & PAL 25p)

[中文](README.md) · [Implementation & Four-Core Architecture](IMPLEMENTATION.md) · [Native Source](../../native/open-gate/README.md) · [Modification methods](../../README.en.md#2-modification-methods)

Adds two native **3:2 OpenGate** recording modes directly to the Sony ILCE-7M4 (A7 IV) Movie File Format menu (`MID 34`), using the full 3:2 sensor height without runtime memory injection and coexisting cleanly with stock 16:9 modes and [Uncropped Full-Frame 4K 60P/50P](../12-uncropped-4k60-ff/README.en.md):

| Menu Entry | Output Resolution (3:2) | TV System / Frame Rate | Codec Pipeline | In-Camera Playback |
|---|---|---|---|---|
| `XAVC S 4K 3:2 24/25P` | `3840 × 2560` | NTSC `24p` / PAL `25p` | XAVC S (H.264, e.g. 100M/140M 4:2:2 10-bit) | Supported |
| `XAVC S 5.7K 3:2 24/25P` | `5760 × 3840` | NTSC `24p` / PAL `25p` | XAVC S / HEVC-ready (`M=1`, `elst=0`) | Guarded in-camera to prevent HW decoder deadlock; play/edit on PC |

## Video Pipeline & Cross-Core Control Flow

OpenGate uses a **four-core pure firmware-branch architecture** across `appFw.so`, `libmpr.so`, `cpapp-b.bin` (+ `DmmCfg.bin`), and `av-cam.bin`, with zero `/dev/mem` or runtime code patching and zero mutations to stock ROM/RAM tables:

```mermaid
flowchart TD
    subgraph CTRL["Control Plane: Four-Core Pure Firmware-Branch Sync"]
        U["User selects MID 34 entry
4K 3:2 (5641) / 5.7K 3:2 (5642)"] --> AP_MENU["AP appFw.so
Proxy mutual-exclusion check (PRM 0x5A7)
Lock-free REC guard (cmd 0x43/44/45)
Persist /setting/open_gate.dat"]
        AP_MENU -->|"In-process call 0x4F01/0x4F02 (~20 ns)"| MPR_CTRL["libmpr.so
og_mpr_state (0x650200)
mode = OFF / 4K_32 / 57K_32"]
        AP_MENU -->|"Sync IPC CMD 0x4000 'OGCP' (<1 ms)
Atomic MPR rollback if CP fails"| CP_CTRL["CPAPP-B.BIN
og_cp_state (0x00115F00)
Auto-reconcile via GET_STATE after STR resume"]
    end

    subgraph DATA["Data Plane: End-to-End 3:2 Video Stream"]
        SEN["1. Full-Frame 3:2 Sensor Readout
Based on PAL 0x0880 / NTSC 0x08C0
Shadow CP_DRIVE_RECORD + S0/S2/S4/S5/S7/S9/S10 tables"]
        --> CP_SGC["2. CP / ISP Geometry & SGC Processing
og_cp_select_sgc materializes 3000B L/R SGC deltas
into RW shadow pool (0x114200 / 0x114DC0)
Zero CP .data or reset-stack mutation"]
        CP_SGC --> CP_OUT["3. CP Size-Class 3 Output & Split Control
4K OG: 3840x2560
5.7K OG: split=3 (0x430DA2) + DmmCfg row241 (0x43F/0x5F2) -> 5760x3840"]

        CP_OUT -->|"Live-View Branch"| DISP_AF["4a. Preview & AF Overlay Alignment
og_cp_select_lcdfill maps 3:2 AF rectangles
AP issues zero-blink VdfInputCmdSetYuvLayout (0x200D/0x014B)
Red REC border via PRM[0x643]=0"]
        DISP_AF --> LCD["LCD / EVF 3:2 Zero-Blink Live View"]

        CP_OUT -->|"Encode Branch (DMM 4K:0x486 / 5.7K:0x43F,0x477)"| AV_DISP["4b. AVCAM (av-cam.bin) Stateless (W, H) Dispatch
A3-clip accepts 3840x2560 & 5760x3840
A0-unit static tables (0x486 / 0x477, w23!=0 safe)
58 A1-desc + A2-profile (34 AVC / 24 HEVC)"]
        AV_DISP --> IMOLA["5. Imola Hardware Video Encoder
Compresses 3840x2560 or 5760x3840 bitstream"]
        IMOLA --> MPR_MUX["6. libmpr.so Pure-Branch Muxer
SetEncOpenParam / ClipInfo set 3:2 dimensions
MP4 stsd/size accept 5760 width
5.7K forces elst=0 (M=1) and 1:1 PAR"]
        MPR_MUX --> SD["7. Standard 3:2 MP4 Written to SD Card"]
    end

    subgraph PB["Playback Safety Guard"]
        SD -->|"Album playback reads tkhd"| PB_GUARD["mpr::PbStart width guard
Blocks width > 4096 safely
to avoid 5.7K HW decoder deadlock"]
    end

    CP_CTRL -.->|"Gated: Movie mode & FF==0"| CP_SGC
    MPR_CTRL -.->|"Mode gate"| MPR_MUX
```

## Key Properties & Validation Limits

- **Zero runtime memory injection**: Cold-boot gates reside in permanent `.rodata` padding (`0x00BA33E0..0x00BA35F0`), hot CP code resides in CRC-verified RX (`0x0010A000..0x0010D000`), and neither the ARM cold-reset stack (`0x00108000..0x0010A000`) nor CP `.data` (`0x00F32000..0x01046000`) is modified.
- **Bidirectional Proxy ↔ OpenGate exclusion**: Uses authoritative `PRM 0x5A7` (`0 = ON`, `1 = OFF`). Proxy ON greys out OpenGate menu items and blocks recording; active OpenGate greys out Proxy Recording.
- **Validation boundaries**: Full offline Unicorn AArch64/Thumb-2 verification (`verify_og_mpr`, `verify_og_av`, `verify_og_cp`, dual-ASLR `verify_unified_ap`) and 739,727-frame delivery audits pass. Earlier builds (6.97–7.00) underwent iterative on-camera testing and failure capture; the latest unified revision (7.01–7.03, including the `PRM 0x5A7` polarity fix) has completed offline verification and awaits final on-camera acceptance.
