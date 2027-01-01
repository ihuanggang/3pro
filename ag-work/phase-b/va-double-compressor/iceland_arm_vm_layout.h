/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Phase B1 — OPD2513 39-bit 4 KiB Kernel Bottom-VA Layout & Compressor KVA Policy
 * Adapted from onepluspad-2pro-macos commit e670c272 (osfmk/arm64/arm_vm_layout.h +
 * osfmk/vm/vm_compressor_kva_policy.h) for OnePlus Pad 3 Pro (SM8850P, 12 GB RAM, 4 KiB pages).
 *
 * Moves ARM64_PLKSEG_ADDR (0xffffffe004004000) and ARM64_LINK_ADDR (0xffffffe007004000)
 * into the previously unused 64 GiB below LOW_GLOBAL_BASE_ADDRESS (0xfffffff000000000),
 * leaving the entire 48 GiB heap intact for zones, kmem, and the VM compressor (~257k segments
 * instead of ~136k-160k segments).
 *
 * Freestanding inline C/C++: zero heap, host-testable and directly usable in XNU osfmk.
 */
#ifndef ICELAND_ARM_VM_LAYOUT_H
#define ICELAND_ARM_VM_LAYOUT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* XNU 4 KiB 39-bit kernel VA constants (!ARM_LARGE_MEMORY, !KTRR). */
#define ICELAND_VM_MIN_KERNEL_ADDRESS    0xffffffe000000000ULL
#define ICELAND_ARM64_PLKSEG_ADDR        0xffffffe004004000ULL
#define ICELAND_ARM64_LINK_ADDR          0xffffffe007004000ULL
#define ICELAND_LOW_GLOBAL_BASE_ADDRESS  0xfffffff000000000ULL
#define ICELAND_VM_MAX_KERNEL_ADDRESS    0xfffffffbffffffffULL
#define ICELAND_VREGION1_START           ((ICELAND_VM_MAX_KERNEL_ADDRESS & 0xffffffffffd00000ULL) - (16ULL << 10))

#define ICELAND_ARM_TT_L1_SIZE           (1ULL << 30)   /* 1 GiB */
#define ICELAND_ARM_TT_L2_SIZE           (2ULL << 20)   /* 2 MiB */
#define ICELAND_PHYSMAP_SLIDE_MAX        (1ULL << 30)   /* ARM64_PHYSMAP_SLIDE_RANGE */
#define ICELAND_PHYSMAP_SLACK            (8ULL * ICELAND_ARM_TT_L2_SIZE)
#define ICELAND_OUTSIDE_MAX              (4ULL << 30)   /* arm_vm_outside_init() cap */
#define ICELAND_C_SLOT_S_CSEG_LIMIT      ((1u << 21) - 1u) /* c_slot_mapping.s_cseg 21-bit index */

/*
 * End of the early-boot mappings that get L3 tables pre-allocated before kernel_map exists:
 * 2 MiB + framebuffer + 10 MiB per 256 MiB memory segment, rounded up to an 8 MiB boundary.
 */
static inline uint64_t
iceland_arm_vm_boot_end(uint64_t start, uint64_t memory, uint64_t framebuffer)
{
	const uint64_t segments = (memory + 0x0FFFFFFFULL) >> 28;
	return (start + ((2ULL + segments * 10ULL) << 20) + framebuffer + 0x7FFFFFULL) & ~0x7FFFFFULL;
}

/*
 * Start of the physical aperture for DRAM outside the managed span (darwinboot-memory-outside):
 * occupies whole L1 entries immediately below LOW_GLOBAL_BASE_ADDRESS.
 */
static inline uint64_t
iceland_arm_vm_outside_start(uint64_t low_globals, uint64_t length, uint64_t l1_size)
{
	if (length == 0ULL || l1_size == 0ULL) {
		return low_globals;
	}
	const uint64_t aligned = (length + l1_size - 1ULL) & ~(l1_size - 1ULL);
	if (aligned > low_globals) {
		return 0ULL;
	}
	return low_globals - aligned;
}

/*
 * Validates that the bottom-linked kernel collection, physmap + KASLR slide, and boot L3 mappings
 * fit strictly below the outside-DRAM aperture without colliding with LOW_GLOBAL_BASE_ADDRESS.
 */
static inline bool
iceland_arm_vm_layout_fits(
	uint64_t link_addr,
	uint64_t kernel_data_bytes,
	uint64_t managed_span_bytes,
	uint64_t framebuffer_bytes,
	uint64_t outside_bytes,
	uint64_t *out_headroom_bytes)
{
	const uint64_t outside_va = iceland_arm_vm_outside_start(
	    ICELAND_LOW_GLOBAL_BASE_ADDRESS, outside_bytes, ICELAND_ARM_TT_L1_SIZE);
	if (outside_va <= link_addr) {
		if (out_headroom_bytes) *out_headroom_bytes = 0ULL;
		return false;
	}
	const uint64_t top_of_kernel_data = link_addr + kernel_data_bytes;
	const uint64_t static_end = top_of_kernel_data + ICELAND_PHYSMAP_SLIDE_MAX +
	                            managed_span_bytes + ICELAND_PHYSMAP_SLACK;
	const uint64_t boot_end = iceland_arm_vm_boot_end(static_end, managed_span_bytes, framebuffer_bytes);
	if (boot_end >= outside_va || boot_end < static_end) {
		if (out_headroom_bytes) *out_headroom_bytes = 0ULL;
		return false;
	}
	if (out_headroom_bytes) {
		*out_headroom_bytes = outside_va - boot_end;
	}
	return true;
}

/*
 * Caps the VM compressor's segment count to half of remaining kernel_map KVA (after zones, kmem_io,
 * pageable maps, and fixed compressor overhead) so c_segments + segment VA slots can never exhaust
 * kernel_map and panic or kill large processes early.
 */
static inline uint32_t
iceland_vm_compressor_kva_cap_segments(
	uint64_t available_kva,
	uint32_t wanted_segments,
	uint64_t seg_va_bytes,
	uint64_t table_entry_bytes,
	uint64_t fixed_overhead_bytes,
	uint64_t page_size)
{
	if (wanted_segments == 0u || seg_va_bytes == 0ULL || page_size == 0ULL) {
		return 0u;
	}
	/* Budget: 50% of remaining kernel_map KVA belongs to the compressor submap + metadata. */
	const uint64_t budget = available_kva / 2ULL;
	if (budget <= fixed_overhead_bytes) {
		return 0u;
	}
	const uint64_t usable = budget - fixed_overhead_bytes;
	const uint64_t per_seg = seg_va_bytes + table_entry_bytes;
	if (per_seg < seg_va_bytes || per_seg == 0ULL) {
		return 0u;
	}
	uint64_t capped = usable / per_seg;
	if (capped > (uint64_t)wanted_segments) {
		capped = (uint64_t)wanted_segments;
	}
	if (capped > (uint64_t)ICELAND_C_SLOT_S_CSEG_LIMIT) {
		capped = (uint64_t)ICELAND_C_SLOT_S_CSEG_LIMIT;
	}
	return (uint32_t)capped;
}

#ifdef __cplusplus
}
#endif

#endif /* ICELAND_ARM_VM_LAYOUT_H */
