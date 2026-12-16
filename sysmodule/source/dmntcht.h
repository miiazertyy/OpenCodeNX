// dmntcht.h: a client for Atmosphere's cheat service, dmnt:cht.
//
// Written for OpenCodeNX from the service's public interface (command ids
// and argument layouts); no Atmosphere code is copied.
#pragma once
#include <switch.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    u64 base;
    u64 size;
} DmntMemoryRegionExtents;

typedef struct {
    u64 process_id;
    u64 program_id;
    DmntMemoryRegionExtents main_nso_extents;
    DmntMemoryRegionExtents heap_extents;
    DmntMemoryRegionExtents alias_extents;
    DmntMemoryRegionExtents address_space_extents;
    u8 main_nso_build_id[0x20];
} DmntCheatProcessMetadata;

typedef struct {
    char readable_name[0x40];
    u32 num_opcodes;
    u32 opcodes[0x100];
} DmntCheatDefinition;

typedef struct {
    bool enabled;
    u32 cheat_id;
    DmntCheatDefinition definition;
} DmntCheatEntry;

typedef struct {
    u64 value;
    u8 width;
} DmntFrozenAddressValue;

typedef struct {
    u64 address;
    DmntFrozenAddressValue value;
} DmntFrozenAddressEntry;

Result dmntchtInitialize(void);
void dmntchtExit(void);

Result dmntchtHasCheatProcess(bool* out);
Result dmntchtGetCheatProcessMetadata(DmntCheatProcessMetadata* out);
Result dmntchtForceOpenCheatProcess(void);
Result dmntchtPauseCheatProcess(void);
Result dmntchtResumeCheatProcess(void);

Result dmntchtGetCheatProcessMappingCount(u64* out);
Result dmntchtGetCheatProcessMappings(MemoryInfo* out, u64 max, u64 offset, u64* out_count);
Result dmntchtReadCheatProcessMemory(u64 address, void* buffer, size_t size);
Result dmntchtWriteCheatProcessMemory(u64 address, const void* buffer, size_t size);

Result dmntchtGetCheatCount(u64* out);
Result dmntchtGetCheats(DmntCheatEntry* out, u64 max, u64 offset, u64* out_count);
Result dmntchtToggleCheat(u32 id);
Result dmntchtAddCheat(const DmntCheatDefinition* def, bool enabled, u32* out_id);
Result dmntchtRemoveCheat(u32 id);
Result dmntchtSetMasterCheat(const DmntCheatDefinition* def);

Result dmntchtGetFrozenAddressCount(u64* out);
Result dmntchtGetFrozenAddresses(DmntFrozenAddressEntry* out, u64 max, u64 offset, u64* out_count);
Result dmntchtEnableFrozenAddress(u64 address, u64 width, u64* out_value);
Result dmntchtDisableFrozenAddress(u64 address);

#ifdef __cplusplus
}
#endif
