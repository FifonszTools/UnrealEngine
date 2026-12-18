// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Types/VerseCodeModelAccess.h"

#include "Templates/UnrealTemplate.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseCodeModelAccess)

const TCHAR* LexToString(EVerseCodeModelAccess Access)
{
	static_assert(static_cast<uint8>(EVerseCodeModelAccess::Count) == 6, "An access level was added or removed: give LexToString its spelling, then update this count.");

	switch (Access)
	{
	case EVerseCodeModelAccess::Public:
		return TEXT("public");
	case EVerseCodeModelAccess::Protected:
		return TEXT("protected");
	case EVerseCodeModelAccess::Private:
		return TEXT("private");
	case EVerseCodeModelAccess::Scoped:
		return TEXT("scoped");
	case EVerseCodeModelAccess::EpicInternal:
		return TEXT("epic_internal");
	default:
		return TEXT("internal");
	}
}

TOptional<FVerseCodeModelModulePath> FVerseCodeModelModulePath::Make(const FString& InSpelling)
{
	UE::Core::FVersePath Path;
	if (!UE::Core::FVersePath::TryMake(Path, InSpelling))
	{
		return TOptional<FVerseCodeModelModulePath>();
	}

	FVerseCodeModelModulePath ModulePath;
	ModulePath.Spelling = InSpelling;
	return ModulePath;
}

bool FVerseCodeModelModulePath::MakeEach(const TArray<FString>& Spellings, TArray<FVerseCodeModelModulePath>& OutModulePaths)
{
	OutModulePaths.Reset();
	for (const FString& Spelling : Spellings)
	{
		const TOptional<FVerseCodeModelModulePath> ModulePath = Make(Spelling);
		if (!ModulePath.IsSet())
		{
			OutModulePaths.Reset();
			return false;
		}
		OutModulePaths.Add(ModulePath.GetValue());
	}
	return true;
}

UE::Core::FVersePath FVerseCodeModelModulePath::ToVersePath() const
{
	UE::Core::FVersePath Path;
	UE::Core::FVersePath::TryMake(Path, Spelling);
	return Path;
}

FVerseCodeModelAccessSpecifier::FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess KeywordLevel)
	: Level(KeywordLevel)
{
	checkf(KeywordLevel != EVerseCodeModelAccess::Scoped && KeywordLevel < EVerseCodeModelAccess::Count,
		TEXT("'%s' is no keyword level: a scoped level is built from the modules it names."), LexToString(KeywordLevel));
}

FVerseCodeModelAccessSpecifier::FVerseCodeModelAccessSpecifier(TArray<FVerseCodeModelModulePath> InScopes)
	: Level(EVerseCodeModelAccess::Scoped)
	, Scopes(MoveTemp(InScopes))
{
	checkf(!Scopes.IsEmpty(), TEXT("A scoped level names at least one module."));
}

FString FVerseCodeModelAccessSpecifier::ToText() const
{
	if (Level == EVerseCodeModelAccess::Scoped)
	{
		TArray<FString> Spellings;
		for (const FVerseCodeModelModulePath& Scope : Scopes)
		{
			Spellings.Add(Scope.GetSpelling());
		}
		return FString::Printf(TEXT("%s{%s}"), LexToString(Level), *FString::Join(Spellings, TEXT(", ")));
	}

	return LexToString(Level);
}

void FVerseCodeModelAccess::Reset(FVerseCodeModelAccessSpecifier InSpecifier, bool bInExplicit)
{
	Specifier = InSpecifier;
	SourceSpecifier = MoveTemp(InSpecifier);
	bExplicit = bInExplicit;
	bSourceExplicit = bInExplicit;
}

bool FVerseCodeModelAccess::CanRewrite(EVerseCodeModelAccess InLevel)
{
	return InLevel != EVerseCodeModelAccess::EpicInternal;
}

