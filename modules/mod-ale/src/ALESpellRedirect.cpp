//ATRAXIAN Redirect Spell Logic
#include "ALESpellRedirect.h"
#include "MiscScript.h"
#include "Opcodes.h"
#include "Player.h"
#include "SharedDefines.h"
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

            // Silently close the client's pending request for the original spell
            WorldPacket data(SMSG_CAST_FAILED, 1 + 4 + 1);
            data << uint8(castCount);
            data << uint32(spellId);
            data << uint8(SPELL_FAILED_DONT_REPORT);
            player->SendDirectMessage(&data);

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
