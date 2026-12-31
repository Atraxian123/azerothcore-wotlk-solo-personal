//ATRAXIAN Redirect Spell Logic
#include "ALESpellRedirect.h"
#include "MiscScript.h"
#include "Opcodes.h"
#include "Player.h"
#include "SharedDefines.h"
//ATRAXIAN Redirect Spell Logic
#include "SpellInfo.h"
#include "SpellMgr.h"
#include <algorithm>
#include "WorldPacket.h"
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

namespace
{
    struct Entry
    {
        uint32 replacement;
        uint32 aura;
    };

    // Casts are handled on map threads while Lua may be reloading
    std::shared_mutex redirectLock;
    std::unordered_map<uint32, std::vector<Entry>> redirects;
}

void ALESpellRedirect::Add(uint32 original, uint32 replacement, uint32 auraId)
{
    std::unique_lock<std::shared_mutex> guard(redirectLock);
    redirects[original].push_back({ replacement, auraId });
}

void ALESpellRedirect::Clear()
{
    std::unique_lock<std::shared_mutex> guard(redirectLock);
    redirects.clear();
}

class ALESpellRedirectScript : public MiscScript
{
public:
    ALESpellRedirectScript() : MiscScript("ALESpellRedirectScript", { MISCHOOK_VALIDATE_SPELL_AT_CAST_SPELL }) { }

    // Runs after the core has checked that the player knows the original spell
    void ValidateSpellAtCastSpell(Player* player, uint32& /*oldSpellId*/, uint32& spellId, uint8& castCount, uint8& /*castFlags*/) override
    {
        std::shared_lock<std::shared_mutex> guard(redirectLock);

        auto itr = redirects.find(spellId);
        if (itr == redirects.end())
            return;

        for (Entry const& entry : itr->second)
        {
            if (!player->HasAura(entry.aura))
                continue;

            //ATRAXIAN Redirect Spell Logic
            // Already casting: leave the request unswapped so the core rejects it as usual.
            // With castCount 0 the core would skip that check and restart the cast.
            if (player->IsNonMeleeSpellCast(false, true, true))
                return;

            // Silently close the client's pending request for the original spell
            WorldPacket data(SMSG_CAST_FAILED, 1 + 4 + 1);
            data << uint8(castCount);
            data << uint32(spellId);
            data << uint8(SPELL_FAILED_DONT_REPORT);
            player->SendDirectMessage(&data);

            //ATRAXIAN Redirect Spell Logic
            // The reply above also cancels the client's global cooldown. Show it again on both
            // spells, with an explicit duration so it does not depend on the client's spell data.
            if (SpellInfo const* info = sSpellMgr->GetSpellInfo(entry.replacement))
            {
                uint32 duration = info->StartRecoveryTime;

                // Haste shortens the 1.5s caster global cooldown, down to 1s
                if (info->StartRecoveryCategory == 133 && duration == 1500 && info->DmgClass == SPELL_DAMAGE_CLASS_MAGIC)
                    duration = std::max<uint32>(1000, uint32(duration * player->GetFloatValue(UNIT_MOD_CAST_SPEED)));

                WorldPacket gcd(SMSG_SPELL_COOLDOWN, 8 + 1 + (4 + 4) * 2);
                gcd << player->GetGUID();
                gcd << uint8(0x1); // include GCD
                gcd << uint32(spellId) << duration;
                gcd << uint32(entry.replacement) << duration;
                player->SendDirectMessage(&gcd);
            }

            spellId = entry.replacement;
            castCount = 0;
            return;
        }
    }
};

void AddSC_ALESpellRedirect()
{
    new ALESpellRedirectScript();
}
