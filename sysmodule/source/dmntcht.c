// dmntcht.c: see dmntcht.h.
#include "dmntcht.h"

_Static_assert(sizeof(DmntCheatProcessMetadata) == 0x70, "metadata layout");
_Static_assert(sizeof(DmntCheatEntry) == 0x44C, "cheat entry layout");
_Static_assert(sizeof(DmntFrozenAddressEntry) == 0x18, "frozen entry layout");

static Service g_cht;

Result dmntchtInitialize(void) {
    if (serviceIsActive(&g_cht)) return 0;
    return smGetService(&g_cht, "dmnt:cht");
}

void dmntchtExit(void) { serviceClose(&g_cht); }

Result dmntchtHasCheatProcess(bool* out) {
    u8 v = 0;
    Result rc = serviceDispatchOut(&g_cht, 65000, v);
    if (R_SUCCEEDED(rc)) *out = v & 1;
    return rc;
}

Result dmntchtGetCheatProcessMetadata(DmntCheatProcessMetadata* out) {
    return serviceDispatchOut(&g_cht, 65002, *out);
}

Result dmntchtForceOpenCheatProcess(void) { return serviceDispatch(&g_cht, 65003); }
Result dmntchtPauseCheatProcess(void) { return serviceDispatch(&g_cht, 65004); }
Result dmntchtResumeCheatProcess(void) { return serviceDispatch(&g_cht, 65005); }

Result dmntchtGetCheatProcessMappingCount(u64* out) { return serviceDispatchOut(&g_cht, 65100, *out); }

Result dmntchtGetCheatProcessMappings(MemoryInfo* out, u64 max, u64 offset, u64* out_count) {
    return serviceDispatchInOut(&g_cht, 65101, offset, *out_count,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
        .buffers = { { out, max * sizeof(MemoryInfo) } });
}

Result dmntchtReadCheatProcessMemory(u64 address, void* buffer, size_t size) {
    const struct { u64 address; u64 size; } in = { address, size };
    return serviceDispatchIn(&g_cht, 65102, in,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
        .buffers = { { buffer, size } });
}

Result dmntchtWriteCheatProcessMemory(u64 address, const void* buffer, size_t size) {
    const struct { u64 address; u64 size; } in = { address, size };
    return serviceDispatchIn(&g_cht, 65103, in,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
        .buffers = { { buffer, size } });
}

Result dmntchtGetCheatCount(u64* out) { return serviceDispatchOut(&g_cht, 65200, *out); }

Result dmntchtGetCheats(DmntCheatEntry* out, u64 max, u64 offset, u64* out_count) {
    return serviceDispatchInOut(&g_cht, 65201, offset, *out_count,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
        .buffers = { { out, max * sizeof(DmntCheatEntry) } });
}

Result dmntchtToggleCheat(u32 id) { return serviceDispatchIn(&g_cht, 65203, id); }

Result dmntchtAddCheat(const DmntCheatDefinition* def, bool enabled, u32* out_id) {
    const u8 in = enabled != 0;
    return serviceDispatchInOut(&g_cht, 65204, in, *out_id,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In | SfBufferAttr_FixedSize },
        .buffers = { { def, sizeof(*def) } });
}

Result dmntchtRemoveCheat(u32 id) { return serviceDispatchIn(&g_cht, 65205, id); }

Result dmntchtSetMasterCheat(const DmntCheatDefinition* def) {
    return serviceDispatch(&g_cht, 65209,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In | SfBufferAttr_FixedSize },
        .buffers = { { def, sizeof(*def) } });
}

Result dmntchtGetFrozenAddressCount(u64* out) { return serviceDispatchOut(&g_cht, 65300, *out); }

Result dmntchtGetFrozenAddresses(DmntFrozenAddressEntry* out, u64 max, u64 offset, u64* out_count) {
    return serviceDispatchInOut(&g_cht, 65301, offset, *out_count,
        .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_Out },
        .buffers = { { out, max * sizeof(DmntFrozenAddressEntry) } });
}

Result dmntchtEnableFrozenAddress(u64 address, u64 width, u64* out_value) {
    const struct { u64 address; u64 width; } in = { address, width };
    return serviceDispatchInOut(&g_cht, 65303, in, *out_value);
}

Result dmntchtDisableFrozenAddress(u64 address) { return serviceDispatchIn(&g_cht, 65304, address); }
