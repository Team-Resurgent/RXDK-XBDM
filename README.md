# RXDK-XBDM

<p align="center"><b>An open, rebuildable Xbox debug monitor (xbdm.dll) for the original Xbox — built from source with the RXDK LLVM toolchain (clang/lld)</b></p>

<p align="center">
  <a href="https://github.com/Team-Resurgent/RXDK-XBDM/blob/main/LICENSE.md"><img src="https://img.shields.io/badge/License-GPLv3-blue.svg" alt="License: GPL v3"></a>
  <a href="https://discord.gg/VcdSfajQGK"><img src="https://img.shields.io/badge/chat-on%20discord-7289da.svg?logo=discord" alt="Discord"></a>
</p>

<p align="center">
  <a href="https://ko-fi.com/J3J7L5UMN"><img src="https://img.shields.io/badge/ko--fi-Support-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white" alt="ko-fi"></a>
  <a href="https://www.patreon.com/teamresurgent"><img src="https://img.shields.io/badge/Patreon-F96854?style=for-the-badge&logo=patreon&logoColor=white" alt="Patreon"></a>
</p>

RXDK-XBDM recompiles the Xbox debug monitor without Visual Studio, `cl.exe` or the MS Xbox linker. It is built to behave the same as the retail XDK `xbdm.dll` (1.00.5849.4), so it can replace it on a devkit or debug kit.

> **Status: working.** Tested on a real kit and in xemu: launching titles, crash reports, performance counters and warm reboots. See [Known gaps](#known-gaps) for what is not covered yet.

## Origins & attribution

The debug monitor is **derived from Microsoft's original Xbox Development Kit source** (the leaked 4400-era `ntos\dm\xbdm` tree), recompiled against the RXDK clang/lld toolchain and adapted to build under it. The embedded network stack comes from the in-tree libxnet sources in [RXDK-Libs](https://github.com/Team-Resurgent/RXDK-Libs), built in its `XNET_BUILD_LIBM` (xbdm) configuration.

Where the 4400 source is older than the shipped 5849 DLL, missing functionality is recovered by decompiling and disassembling the retail binary.

"Xbox" and all related names are trademarks of Microsoft Corporation. RXDK is an independent, non-commercial preservation and homebrew project; it is **not affiliated with, authorised by, or endorsed by Microsoft**. It is distributed under the GNU GPL v3 on a best-effort basis with no warranty.

## Prerequisites

- The **RXDK LLVM toolchain**: `rxdk install-llvm`, or `xbox-windows-x64.zip` from the [llvm-project releases](https://github.com/Team-Resurgent/llvm-project/releases/latest).
- **[RXDK-Libs](https://github.com/Team-Resurgent/RXDK-Libs)**, included as a submodule. It supplies the network stack sources, the kernel-side headers and, through its `sdk` submodule, the libraries to link against.
- Git Bash and Python 3.

## Build

```bash
git submodule update --init external/RXDK-Libs
git -C external/RXDK-Libs submodule update --init sdk vendor/picolibc
./build.sh
```

This writes `out/xbdm.dll`, ready to install, and `out/xbdm.map`. The build ends with a check of the image header, the export ordinals and the rule that no title-side FPU code is linked in.

Paths can be overridden with environment variables:

| Variable | Default |
|----------|---------|
| `RXDK_LLVM` | `C:\ProgramData\RXDK\llvm\xbox-windows-x64` |
| `RXDK_LIBS_ROOT` | `external/RXDK-Libs`, then `../rxdk-libs` |
| `RXDK_LIB_DIR` | `dist/lib` in RXDK-Libs if built there, otherwise its `sdk/lib` |

GitHub Actions runs the same build on every push; `xbdm.dll` is attached to each run as an artifact.

## Install

Keep a copy of the kit's original `xbdm.dll` first. Replace the file in the location your kit loads it from while the monitor is not running (for example over FTP from a dashboard), then cold boot. To go back, restore the original the same way.

## Layout

```
src/xbdm/          Debug monitor sources (C) and i386/xbdm_asm.S (GAS Intel-syntax port of the MASM files)
src/xbdm/dmseh.c   DmpProtectedCall: replaces MSVC __try/__except, which the toolchain has no runtime for
src/rtl/           Image helpers (ldrreloc, imagedir)
src/compat/        Clang shims, C runtime declarations and the few kernel headers RXDK-Libs does not carry
tools/             Version resource, post-link fix-ups and the image check
external/RXDK-Libs Network stack sources, headers and SDK libraries (submodule)
env.sh             Toolchain and library paths
cc.sh / ccx.sh     Compile helpers for the monitor and the embedded net stack
link.sh            lld link step
build.sh           Full build
```

## Known gaps

- `CPU: Interrupts` deliberately reports a correct rate; the retail monitor's figure is wrong.
- The movie-capture commands and the x86 mnemonic tables are not ported.
- The report for a double fault (kernel stack overflow) is ported but has not been exercised on a kit.
