# Phase C — SM8850P Gunyah 1.0 Hypervisor & Native Linux VM / Docker Foundation

Ports the Gunyah EL1 virtualization stack from `yzddmr6/onepluspad-2pro-macos` v1.2.0 (`d291f86f`, `5c56a774`, `717971ba`, `a54d7fa5`) and adapts it to **OnePlus Pad 3 Pro (OPD2513 / SM8850P, 12 GB RAM, 4 KiB pages)**.

## OPD2513 Hardware Facts (Verified from `inputs/live.dts` L44166–44186)
- Hypervisor node: `/hypervisor` (`compatible = "qcom,gunyah-hypervisor-1.0", "qcom,gunyah-hypervisor"`)
- Host VMID: `qcom,vmid = <0x03>`
- Resource Manager RPC: `/hypervisor/qcom,resource-manager-rpc@...`
  - `reg = <tx_cap_hi tx_cap_lo rx_cap_hi rx_cap_lo>` (runtime per-boot 64-bit capabilities, e.g. `0xcc3ad25c760f958c` / `0xcc3ad25c760f41b5`)
  - `interrupts = <0x00 0x3c0 0x01  0x00 0x3c1 0x01>` (SPI 960/961 -> GIC INTID 992/993, edge rising)
  - `qcom,free-irq-start = <0x3c0>`, `qcom,tx/rx-message-size = <0xf0>` (240 B), `qcom,tx/rx-queue-depth = <8>`, `qcom,is-full-duplex`

## Deliverables
- `IcelandGunyahAbi.h` — Freestanding Gunyah 1.0 SMCCC HVC + 240 B RM RPC Fragmenter/Assembler + MEM_LEND/SHARE/APPEND wire encoders + 40-byte `/chosen/gunyah-resource-manager` decoder.
- `IcelandGunyahVmPolicy.h` — 2 MiB -> 64 KiB contiguous parcel planner, `vm.global_user_wire_limit` protection for 12 GB OPD2513, SPI IRQ pool (`>= 0x3c0`), s2idle IRQ masking, KVM-style 200 us halt-poll gate, and conservative teardown/reclaim state machine.
- `tests/test_gunyah_virt.cpp` — Host ASan+UBSan verification suite.
- `iceland-virt-probe.m` + `build_virt_probe_wsl.sh` — Signed `arm64e` 4 KiB CLI binary (`/usr/local/bin/iceland-virt-probe`, `org.unixnu.iceland.virt-probe`) probing `/chosen/gunyah-resource-manager`, live IORegistry service, and safe VM RAM budget (`--json`).
- `patches/`:
  - `0001-darwinboot-gunyah-rm-fdt-to-adt.patch` — Clean `git apply --check`-verified patch for `UniXNU/drivers/DarwinBoot/DarwinBootPkg/Driver/{LoaderInputs.h,DarwinBoot.c}` forwarding `/hypervisor/qcom,resource-manager-rpc` (and `gunyah-resource-manager`) into `/chosen/gunyah-resource-manager`.
  - `0002-xnu-12377-cpm-contiguous-memory-entry.patch` — XNU 12377 `mach_memory_entry_populate_contiguous()` (`5c56a774`).
  - `0003-xnu-12377-sched-runnable-cpu.patch` — XNU 12377 `sched_every_thread_has_a_cpu()` (`717971ba`).

## Codex Integration Order (for Native Linux VM / `krunkit` / Docker)
1. Reserve an empty 40-byte `gunyah-resource-manager` property in OPD2513's ADT `/chosen` node and apply `patches/0001-darwinboot-gunyah-rm-fdt-to-adt.patch` to `UniXNU/drivers/DarwinBoot`.
2. Apply `patches/0002-xnu-12377-cpm-contiguous-memory-entry.patch` and `patches/0003-xnu-12377-sched-runnable-cpu.patch` to XNU 12377.
3. Build `IcelandGunyah` IOKit driver (`com.apple.security.hypervisor` gated) using `IcelandGunyahAbi.h` + `IcelandGunyahVmPolicy.h` (matching `Sm8750Gunyah` user-client methods & external traps).
4. Run `iceland-virt-probe --json` on device to confirm `status == "ready"`, then attach `krunkit` / `lima` / Docker VMM with `com.apple.security.hypervisor`.
5. **Hardware tested**: `false` (offline ASan+UBSan + `arm64e` 4 KiB signature + `26C5035r` shared cache + read-only `git apply --check` verified).
