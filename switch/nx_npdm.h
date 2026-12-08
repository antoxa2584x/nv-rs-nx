// The four-core NPDM for nv-rs's forwarder (nx_cores.c): the forwarder NSP's own exefs/main.npdm
// (nv-rs-*-forwarder-019aebcde7c20000.nsp, 1016 bytes: hbloader's NPDM, every service and system
// call, cores 0-2) with three changes:
// - the highest CPU core 3, not 2, in both kernel capability lists (ACID and ACI0): the process is
//   granted all four cores (svcGetInfo(InfoType_CoreMask) 0xF);
// - the ACID's program id range is the program's own id (the forwarder's names another);
// - no ACID signature or key (the forwarder's was made by its packer): Atmosphère loads it, as it
//   loads FNV-NX's (CypherNoodle/FNV-NX, tools/forwarder/main.npdm, GPL-3.0) and NetherSX2_nx's
//   four-core NPDMs, written to the same place the same way.
// Pure C without libnx, so a test on a PC can compare it with the forwarder's file.
#pragma once

#include <stdint.h>
#include <string.h>

#define NX_NPDM_SIZE 0x3F8

static inline void nx_npdm_u32(uint8_t *at, uint32_t v) {
    for (int i = 0; i < 4; ++i)
        at[i] = (uint8_t)(v >> (8 * i));
}

static inline void nx_npdm_u64(uint8_t *at, uint64_t v) {
    for (int i = 0; i < 8; ++i)
        at[i] = (uint8_t)(v >> (8 * i));
}

// The kernel capabilities (switchbrew "NPDM", Kernel Access Control), the forwarder's but the first.
static const uint32_t nx_npdm_kernel_caps[14] = {
    // Thread info (0b0111): priorities 59 (0x3B) to 28 (0x1C), cores 0 to 3 (the forwarder's: to 2).
    0x030073B7,
    // Enabled system calls (0b1111), eight words of 24: every one but 0x00.
    0x1FFFFFEF, 0x3FFFFFEF, 0x5FFFFFEF, 0x7FFFFFEF, 0x9FFFFFEF, 0xBFFFFFEF, 0xDFFFFFEF, 0xFFFFFFEF,
    // Program type: application.
    0x00005FFF,
    // Lowest kernel version: 3.0.
    0x00183FFF,
    // Handle table size: 512.
    0x02007FFF,
    // Debug flags: force_debug_prod.
    0x0004FFFF,
    // Map region: read-only region 1.
    0x00020BFF,
};

// Writes the NPDM for `program` into out[NX_NPDM_SIZE].
static inline void nx_four_core_npdm(uint64_t program, uint8_t *out) {
    memset(out, 0, NX_NPDM_SIZE);
    // META: 64-bit with the 36-bit address space (the forwarder's), main thread priority 44 on
    // core 0 with a 1 MiB stack, named as the forwarder's; the ACI0 at 0x340, the ACID at 0x80.
    memcpy(out, "META", 4);
    out[0x0C] = 0x03;
    out[0x0E] = 0x2C;
    out[0x0F] = 0;
    nx_npdm_u32(out + 0x1C, 0x100000);
    memcpy(out + 0x20, "Forwarder", 9);
    nx_npdm_u32(out + 0x70, 0x340);
    nx_npdm_u32(out + 0x74, 0xB8);
    nx_npdm_u32(out + 0x78, 0x80);
    nx_npdm_u32(out + 0x7C, 0x2B8);

    // ACID (its signature and key left 0): production, the application pool; its file system
    // access (every permission), services (any, as client and server) and kernel capabilities.
    uint8_t *acid = out + 0x80;
    memcpy(acid + 0x200, "ACID", 4);
    nx_npdm_u32(acid + 0x204, 0x1B8);
    nx_npdm_u32(acid + 0x20C, 1);
    nx_npdm_u64(acid + 0x210, program);
    nx_npdm_u64(acid + 0x218, program);
    nx_npdm_u32(acid + 0x220, 0x240);
    nx_npdm_u32(acid + 0x224, 0x2C);
    nx_npdm_u32(acid + 0x228, 0x270);
    nx_npdm_u32(acid + 0x22C, 4);
    nx_npdm_u32(acid + 0x230, 0x280);
    nx_npdm_u32(acid + 0x234, sizeof nx_npdm_kernel_caps);
    acid[0x240] = 1;
    nx_npdm_u64(acid + 0x244, UINT64_MAX);
    memcpy(acid + 0x270, "\x80*\x00*", 4);
    for (int i = 0; i < 14; ++i)
        nx_npdm_u32(acid + 0x280 + 4 * i, nx_npdm_kernel_caps[i]);

    // ACI0: the program id; every file system permission with one content owner (0x0100000000001000,
    // the forwarder's), the same services and kernel capabilities.
    uint8_t *aci0 = out + 0x340;
    memcpy(aci0, "ACI0", 4);
    nx_npdm_u64(aci0 + 0x10, program);
    nx_npdm_u32(aci0 + 0x20, 0x40);
    nx_npdm_u32(aci0 + 0x24, 0x28);
    nx_npdm_u32(aci0 + 0x28, 0x70);
    nx_npdm_u32(aci0 + 0x2C, 4);
    nx_npdm_u32(aci0 + 0x30, 0x80);
    nx_npdm_u32(aci0 + 0x34, sizeof nx_npdm_kernel_caps);
    aci0[0x40] = 1;
    nx_npdm_u64(aci0 + 0x44, UINT64_MAX);
    nx_npdm_u32(aci0 + 0x4C, 0x1C);
    nx_npdm_u32(aci0 + 0x50, 0x0C);
    nx_npdm_u32(aci0 + 0x54, 0x28);
    nx_npdm_u32(aci0 + 0x5C, 1);
    nx_npdm_u64(aci0 + 0x60, 0x0100000000001000ull);
    memcpy(aci0 + 0x70, "\x80*\x00*", 4);
    for (int i = 0; i < 14; ++i)
        nx_npdm_u32(aci0 + 0x80 + 4 * i, nx_npdm_kernel_caps[i]);
}
