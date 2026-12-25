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

	SPELL_MAGE_INCANTERS_ABSORBTION_CUSTOM		 		= 90034,
	SPELL_MAGE_INCANTERS_ABSORBTION_TRIGGERED_CUSTOM 	= 90035,
	SPELL_MAGE_IGNITE_CUSTOM					 		= 90037,
	SPELL_MAGE_IGNITE_SPELL_CUSTOM				 		= 90036
};




//   Ignite Custom
class spell_mage_ignite_Custom : public AuraScript
{
    PrepareAuraScript(spell_mage_ignite_Custom);

    bool Validate(SpellInfo const* /*spellInfo*/) override
    {
        return ValidateSpellInfo({ SPELL_MAGE_IGNITE_CUSTOM });
    }

    bool CheckProc(ProcEventInfo& eventInfo)
    {
        if (!eventInfo.GetActor() || !eventInfo.GetProcTarget())
            return false;

        DamageInfo* damageInfo = eventInfo.GetDamageInfo();

        if (!damageInfo || !damageInfo->GetSpellInfo())
        {
            return false;
        }

        // Molten Armor
        if (SpellInfo const* spellInfo = eventInfo.GetSpellInfo())
        {
            if (spellInfo->SpellFamilyFlags[1] & 0x8)
            {
                return false;
            }
        }

        return true;
    }

    void HandleProc(AuraEffect const*  /*aurEff*/, ProcEventInfo& eventInfo)
    {
        PreventDefaultAction();
		Unit* target = eventInfo.GetProcTarget();
		

        SpellInfo const* igniteDot = sSpellMgr->AssertSpellInfo(SPELL_MAGE_IGNITE_CUSTOM);
		SpellInfo const* ignPassive = sSpellMgr->AssertSpellInfo(SPELL_MAGE_IGNITE_SPELL_CUSTOM);
		int32 pct = ignPassive->Effects[EFFECT_0].BasePoints;
		int32 amount = int32(CalculatePct(eventInfo.GetDamageInfo()->GetDamage(), pct) / igniteDot->GetMaxTicks());
		
		if (amount <= 0 ) amount = 1;
		
		if (AuraEffect* currentAura = target->GetAuraEffect(SPELL_AURA_PERIODIC_DAMAGE, SPELLFAMILY_MAGE, 937, EFFECT_0))
		{
			amount += int32(((currentAura->GetAmount())*(currentAura->GetTickNumber()))/(igniteDot->GetMaxTicks()));

		}

        eventInfo.GetProcTarget()->CastDelayedSpellWithPeriodicAmount(eventInfo.GetActor(), SPELL_MAGE_IGNITE_CUSTOM, SPELL_AURA_PERIODIC_DAMAGE, amount);

    }

    void Register() override
    {
        DoCheckProc += AuraCheckProcFn(spell_mage_ignite_Custom::CheckProc);
        OnEffectProc += AuraEffectProcFn(spell_mage_ignite_Custom::HandleProc, EFFECT_0, SPELL_AURA_DUMMY);
    }
};


// Incanter's Absorbtion Custom
class spell_mage_incanters_absorbtion_base_AuraScript_Custom : public AuraScript
{
public:
    bool Validate(SpellInfo const* /*spellInfo*/) override
    {
        return ValidateSpellInfo({ SPELL_MAGE_INCANTERS_ABSORBTION_TRIGGERED_CUSTOM, SPELL_MAGE_INCANTERS_ABSORBTION_CUSTOM });
    }

    void Trigger(AuraEffect* aurEff, DamageInfo& /*dmgInfo*/, uint32& absorbAmount)
    {
        Unit* target = GetTarget();

        if (AuraEffect* talentAurEff = target->GetAuraEffectOfRankedSpell(SPELL_MAGE_INCANTERS_ABSORBTION_CUSTOM, EFFECT_0))
        {
            int32 bp = CalculatePct(absorbAmount, talentAurEff->GetAmount());
            if (AuraEffect* currentAura = target->GetAuraEffect(SPELL_AURA_MOD_DAMAGE_DONE, SPELLFAMILY_MAGE, 2941, EFFECT_0))
            {
                bp += int32(currentAura->GetAmount());
                currentAura->ChangeAmount(bp);
                currentAura->GetBase()->RefreshDuration();
            }
            else
                target->CastCustomSpell(target, SPELL_MAGE_INCANTERS_ABSORBTION_TRIGGERED_CUSTOM, &bp, nullptr, nullptr, true, nullptr, aurEff);
        }
    }
};

// -90033 Mana Shield
class spell_mage_mana_shield_Custom : public spell_mage_incanters_absorbtion_base_AuraScript_Custom
{
    PrepareAuraScript(spell_mage_mana_shield_Custom);

    void CalculateAmount(AuraEffect const* /*aurEff*/, int32& amount, bool& canBeRecalculated)
    {
        canBeRecalculated = false;
        if (Unit* caster = GetCaster())
        {
			SpellInfo const* spellInfo = GetSpellInfo();
			if (!spellInfo)
				return;

            // bonus amount dipende dallo spellpower preso da EFFECT_1
            float bonus = static_cast<float>(spellInfo->Effects[EFFECT_1].BasePoints) * 0.01f;

            bonus *= caster->SpellBaseDamageBonusDone(GetSpellInfo()->GetSchoolMask());

            amount += int32(bonus);
        }
    }

    void Register() override
    {
        DoEffectCalcAmount += AuraEffectCalcAmountFn(spell_mage_mana_shield_Custom::CalculateAmount, EFFECT_0, SPELL_AURA_MANA_SHIELD);
        AfterEffectManaShield += AuraEffectManaShieldFn(spell_mage_mana_shield_Custom::Trigger, EFFECT_0);
    }
};

// 90041 - Cauterize
class spell_mage_cauterize_Custom : public AuraScript
{
    PrepareAuraScript(spell_mage_cauterize_Custom);

public:
    spell_mage_cauterize_Custom()
    {
        absorbPct = 0;
        healPct = 0;
    }

private:
    uint32 absorbPct, healPct;

    enum Spell
    {
        MAG_SPELL_CAUTERIZE_DEBUFF = 90042,
        MAG_SPELL_CAUTERIZE_HEAL   = 90043,
		MAG_SPELL_CAUTERIZE_DOT	   = 90044
    };

    bool Validate(SpellInfo const* /*spellInfo*/) override
    {
        return ValidateSpellInfo({ MAG_SPELL_CAUTERIZE_HEAL });
    }

    bool Load() override
    {
        healPct = GetSpellInfo()->Effects[EFFECT_1].CalcValue();
        absorbPct = GetSpellInfo()->Effects[EFFECT_0].CalcValue();
        return GetUnitOwner()->IsPlayer();
    }

    void CalculateAmount(AuraEffect const* /*aurEff*/, int32& amount, bool& /*canBeRecalculated*/)
    {
        // Set absorbtion amount to unlimited
        amount = -1;
    }

    void Absorb(AuraEffect* aurEff, DamageInfo& dmgInfo, uint32& absorbAmount)
    {
        Unit* victim = GetTarget();
        int32 remainingHealth = victim->GetHealth() - dmgInfo.GetDamage();
        uint32 allowedHealth = victim->CountPctFromMaxHealth(35);
        // If damage kills us
        if (remainingHealth <= 0 && !victim->ToPlayer()->HasAura(MAG_SPELL_CAUTERIZE_DEBUFF))
        {
            // Cast healing spell, completely avoid damage
            absorbAmount = dmgInfo.GetDamage();

            int32 healAmount = int32(victim->CountPctFromMaxHealth(healPct));
            victim->CastCustomSpell(MAG_SPELL_CAUTERIZE_HEAL, SPELLVALUE_BASE_POINT0, healAmount, victim, true, nullptr, aurEff);
//			victim->CastSpell(victim, MAG_SPELL_CAUTERIZE_DOT, true);
			victim->CastSpell(victim, MAG_SPELL_CAUTERIZE_DEBUFF, true);
        }
        else if (remainingHealth < int32(allowedHealth))
        {
            // Reduce damage that brings us under 35% (or full damage if we are already under 35%) by x%
            uint32 damageToReduce = (victim->GetHealth() < allowedHealth)
                                    ? dmgInfo.GetDamage()
                                    : allowedHealth - remainingHealth;
            absorbAmount = CalculatePct(damageToReduce, absorbPct);
        }
    }

    void Register() override
    {
        DoEffectCalcAmount += AuraEffectCalcAmountFn(spell_mage_cauterize_Custom::CalculateAmount, EFFECT_0, SPELL_AURA_SCHOOL_ABSORB);
        OnEffectAbsorb += AuraEffectAbsorbFn(spell_mage_cauterize_Custom::Absorb, EFFECT_0);
    }
};

void AddSC_custom_mage_spell_scripts()
{
    RegisterSpellScript(spell_mage_mana_shield_Custom);	
    RegisterSpellScript(spell_mage_ignite_Custom);	
	RegisterSpellScript(spell_mage_cauterize_Custom);
}