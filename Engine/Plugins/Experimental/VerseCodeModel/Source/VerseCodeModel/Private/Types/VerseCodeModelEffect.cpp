// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Types/VerseCodeModelEffect.h"

#include "Misc/AssertionMacros.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseCodeModelEffect)

const TCHAR* LexToString(EVerseCodeModelEffect Effect)
{
	static_assert(static_cast<uint8>(EVerseCodeModelEffect::Count) == 8, "An effect was added or removed: give LexToString its spelling, then update this count.");

	switch (Effect)
	{
	case EVerseCodeModelEffect::Computes:
		return TEXT("computes");
	case EVerseCodeModelEffect::Transacts:
		return TEXT("transacts");
	case EVerseCodeModelEffect::Reads:
		return TEXT("reads");
	case EVerseCodeModelEffect::Writes:
		return TEXT("writes");
	case EVerseCodeModelEffect::Allocates:
		return TEXT("allocates");
	case EVerseCodeModelEffect::Decides:
		return TEXT("decides");
	case EVerseCodeModelEffect::Suspends:
		return TEXT("suspends");
	case EVerseCodeModelEffect::Predicts:
		return TEXT("predicts");
	case EVerseCodeModelEffect::Count:
		break;
	}

	checkf(false, TEXT("EVerseCodeModelEffect %d is not an effect."), static_cast<int32>(Effect));
	return TEXT("");
}

FVerseCodeModelEffectSet::FVerseCodeModelEffectSet(std::initializer_list<EVerseCodeModelEffect> InEffects)
{
	for (const EVerseCodeModelEffect Effect : InEffects)
	{
		Add(Effect);
	}
}

FVerseCodeModelEffectSet::FVerseCodeModelEffectSet(const TArray<EVerseCodeModelEffect>& InEffects)
{
	for (const EVerseCodeModelEffect Effect : InEffects)
	{
		Add(Effect);
	}
}

void FVerseCodeModelEffectSet::Add(EVerseCodeModelEffect Effect)
{
	if (Effect >= EVerseCodeModelEffect::Count || Effects.Contains(Effect))
	{
		return;
	}

	const int32 InsertAt = Effects.IndexOfByPredicate([Effect](EVerseCodeModelEffect Existing) { return Existing > Effect; });
	Effects.Insert(Effect, InsertAt == INDEX_NONE ? Effects.Num() : InsertAt);
}

FString FVerseCodeModelEffectSet::ToText() const
{
	FString Text;
	for (const EVerseCodeModelEffect Effect : Effects)
	{
		Text += FString::Printf(TEXT("<%s>"), LexToString(Effect));
	}
	return Text;
}
