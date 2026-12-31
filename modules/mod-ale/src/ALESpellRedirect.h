//ATRAXIAN Redirect Spell Logic
#ifndef ALE_SPELL_REDIRECT_H
#define ALE_SPELL_REDIRECT_H

#include "Define.h"

// Spell redirects filled from Lua: while a player has auraId, casting original casts replacement
namespace ALESpellRedirect
{
    void Add(uint32 original, uint32 replacement, uint32 auraId);
    void Clear();
}

void AddSC_ALESpellRedirect();

#endif
