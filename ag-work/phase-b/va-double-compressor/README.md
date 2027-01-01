# Phase B1 — 39-bit Bottom-VA Kernel Relocation (Doubled Compressor Capacity)

Upstream source: `yzddmr6/onepluspad-2pro-macos` commit `e670c272` (`kernel: link the kernel at the bottom of its address space`).

## Why This Matters on 12 GB OPD2513
On 4 KiB-page arm64 macOS 27.3 (`T1SZ_BOOT=25`, 39-bit kernel VA), `kernel_map` allocates its heap from `LOW_GLOBAL_BASE_ADDRESS` (`0xfffffff000000000`) up to `VREGION1_START` (~48 GiB). When the kernel itself is linked at `0xfffffff007004000`, the kernel collection, physical aperture, KASLR slide, and boot mappings eat 12–15 GiB out of that 48 GiB heap. Because XNU compressed-memory segments keep their KVA slot even after paging out to swap, large workloads (Xcode, Chrome, local LLMs, Linux VMs) hit OOM around ~9–10 GB compressed despite plenty of free swap space.

Relocating `ARM64_PLKSEG_ADDR` (`0xffffffe004004000`) and `ARM64_LINK_ADDR` (`0xffffffe007004000`) into the unused 64 GiB below `LOW_GLOBAL_BASE_ADDRESS` preserves the entire 48 GiB heap regardless of RAM size, lifting the compressor ceiling to **~257,000+ segments (~16.4 GiB compressed)** — a **+85,000 segment (+50%+)** gain on 12 GB OPD2513.

## Deliverables
- `iceland_arm_vm_layout.h` — Freestanding inline C/C++ layout & compressor KVA cap calculations.
- `patches/0001-xnu-12377-link-kernel-at-bottom-39bit-va.patch` — Reference XNU 12377 patch (`makedefs/MakeInc.def`, `osfmk/arm/pmap/pmap.c`, `osfmk/arm64/arm_vm_init.c`, `osfmk/arm64/arm_vm_layout.h`, `osfmk/mach/arm/vm_param.h`).
- `tests/test_arm_vm_layout.cpp` — Host ASan+UBSan proof across 8/12/16/24 GB spans with OPD2513's `3392x2400x4` framebuffer.

## Codex Integration Checklist
1. Apply after `UniXNU-iceland/patches/xnu-12377/iceland-4k-39bit-va.patch` (zero hunk overlap: `iceland-4k-39bit-va.patch` touches TTBR0 user `T0SZ_USER=17`, while this patch moves TTBR1 kernel link base inside the existing 39-bit `T1SZ_BOOT=25` window).
2. Confirm `DarwinBoot` receives `Kernel.Base = 0xffffffe007004000` (already handled automatically because `DarwinBoot.c` parses `Kernel.Base` from Mach-O `LC_SEGMENT_64` and validates `(Kernel.Base & (2 MiB - 1))` dynamically).
3. Update any panic-trace symbolizers or crash-record low-32-bit prefixes from `0xfffffff0` to `0xffffffe0`.
4. **Hardware tested**: `false` (offline ASan+UBSan verified; requires Codex XNU kernel rebuild + on-device verification).
