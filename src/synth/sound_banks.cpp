#include "synth/sound_banks.h"

#include "addresses.h"
#include "guest.h"
#include "hook.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "synth/spu.h"

namespace gh2::synth
{
    namespace
    {
        const Addresses *s_addresses = nullptr;

        // SPUAlloc's free blocks: an STL list, each its first byte and the
        // one past its last. One block at the first call, up to the reverb's
        // work area at the top of 2 MB, which ours has none of (reverb.h).
        constexpr uint32_t kBlockEnd = 0xcu;
        PS2Runtime::RecompiledFunction s_spuAlloc = nullptr;
        void spuAlloc(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            callOriginal(rdram, ctx, runtime, s_addresses->spuAlloc, s_spuAlloc);
            const uint32_t end = load<uint32_t>(rdram, s_addresses->spuHeapEnd);
            if (end == 0u || end >= Spu::kRamBytes)
                return;
            const uint32_t block = load<uint32_t>(rdram, s_addresses->spuFreeBlocks);
            if (load<uint32_t>(rdram, block + kBlockEnd) != end)
                return;
            store<uint32_t>(rdram, block + kBlockEnd, Spu::kRamBytes);
            store<uint32_t>(rdram, s_addresses->spuHeapEnd, Spu::kRamBytes);
            store<uint32_t>(rdram, s_addresses->spuHeapFree,
                            load<uint32_t>(rdram, s_addresses->spuHeapFree) + Spu::kRamBytes - end);
        }

        // Synth's bank slots: a vector of {its ObjectDir, its loader}.
        constexpr uint32_t kSlots = 0x50u, kSlotsEnd = 0x54u, kSlotBytes = 8u;
        // A song's banks take slots from 0 up (BankLoader), the menus' their
        // own last one, where MetaPanel loads and asks after it as slot 0.
        void ownSlot(uint8_t *rdram, R5900Context *ctx, uint32_t from)
        {
            if (GPR_U32(ctx, 31) != from)
                return;
            const uint32_t synth = GPR_U32(ctx, 4);
            const uint32_t slots = (load<uint32_t>(rdram, synth + kSlotsEnd) - load<uint32_t>(rdram, synth + kSlots)) / kSlotBytes;
            if (slots > 1u)
                SET_GPR_U32(ctx, 5, slots - 1u);
        }
        struct LoadBankTag;
        void onLoadBank(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            ownSlot(rdram, ctx, s_addresses->metaPanelLoadsBank);
        }
        struct BankLoadedTag;
        void onBankLoaded(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            ownSlot(rdram, ctx, s_addresses->metaPanelAsksBank);
        }
    }

    void installSoundBanks(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        replaceKeeping(runtime, addresses.spuAlloc, spuAlloc, s_spuAlloc);
        EntryHook<LoadBankTag>::install(runtime, addresses.synthLoadMiloBank, onLoadBank);
        EntryHook<BankLoadedTag>::install(runtime, addresses.synthIsBankLoaded, onBankLoaded);
    }
}
