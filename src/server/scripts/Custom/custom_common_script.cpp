/*
Dichiarazioni ed enumeratori
*/
#include "CreatureScript.h"
#include "Pet.h"
#include "Player.h"
#include "SpellAuraEffects.h"
#include "SpellMgr.h"
#include "SpellScript.h"
#include "SpellScriptLoader.h"
#include "TemporarySummon.h"
/*
 * Scripts for spells with SPELLFAMILY_MAGE and SPELLFAMILY_GENERIC spells used by mage players.
 * Ordered alphabetically using scriptname.
 * Scriptnames of files in this file should be prefixed with "spell_mage_".
 */

enum CustomSpells
{

	SPELL_COMMON_LEECH_AURA		 						= 90039,
	SPELL_COMMON_LEECH_HEAL							 	= 90040

};


//Custom Scripts

// 90039 - Leech Effect
class spell_common_leech : public AuraScript
{
    PrepareAuraScript(spell_common_leech);

    bool Validate(SpellInfo const* /*spellInfo*/) override
    {
        return ValidateSpellInfo({ SPELL_COMMON_LEECH_HEAL });
    }

	bool CheckProc(ProcEventInfo& eventInfo)
	{
		if (!eventInfo.GetActor() || !eventInfo.GetProcTarget())
			return false;
		
		if (eventInfo.GetSpellInfo() && eventInfo.GetSpellInfo()->Id == SPELL_COMMON_LEECH_HEAL)
        return false;
	
		DamageInfo* damageInfo = eventInfo.GetDamageInfo();
		if (damageInfo && damageInfo->GetDamage() > 0)
			return true;

		HealInfo* healInfo = eventInfo.GetHealInfo();
		if (healInfo && healInfo->GetHeal() > 0)
			return true;

		return false;
	}

	void HandleProc(AuraEffect const* /*aurEff*/, ProcEventInfo& eventInfo)
	{
		PreventDefaultAction();

		Unit* caster = GetCaster();
		if (!caster) return;

		float pct = caster->m_modSpellHitChance;
		if (caster->m_modRangedHitChance > pct) pct = caster->m_modRangedHitChance;
		if (caster->m_modMeleeHitChance  > pct) pct = caster->m_modMeleeHitChance;

		uint32 rawAmount = 0;
		if (DamageInfo* damageInfo = eventInfo.GetDamageInfo())
			rawAmount = damageInfo->GetDamage();
		else if (HealInfo* healInfo = eventInfo.GetHealInfo())
			rawAmount = healInfo->GetHeal();

		int32 amount = int32(CalculatePct(rawAmount, pct));
		if (amount < 0) amount = 0;

		caster->CastCustomSpell(caster, SPELL_COMMON_LEECH_HEAL, &amount, nullptr, nullptr, true);
	}

    void Register() override
    {
        DoCheckProc += AuraCheckProcFn(spell_common_leech::CheckProc);
        OnEffectProc += AuraEffectProcFn(spell_common_leech::HandleProc, EFFECT_0, SPELL_AURA_DUMMY);
    }
};

void AddSC_custom_common_spell_scripts()
{
    RegisterSpellScript(spell_common_leech);	
}