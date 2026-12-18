// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/VerseCodeModelNamedNativePackages.h"

#include "CoreTypes.h"

namespace UE::VerseCodeModel::Private
{

namespace NamedNativePackages
{
	// The character classes of the Verse grammar's Path rule (VerseGrammar.h): ASCII only.
	static bool IsAlpha(TCHAR Character)
	{
		return (Character >= TEXT('A') && Character <= TEXT('Z')) || (Character >= TEXT('a') && Character <= TEXT('z')) || Character == TEXT('_');
	}

	static bool IsAlnum(TCHAR Character)
	{
		return IsAlpha(Character) || (Character >= TEXT('0') && Character <= TEXT('9'));
	}

	/** Whether a slash after Character divides what Character ends, rather than starting a path. */
	static bool EndsOperand(TCHAR Character)
	{
		return IsAlnum(Character) || Character == TEXT(')') || Character == TEXT(']') || Character == TEXT('}')
			|| Character == TEXT('\'') || Character == TEXT('"') || Character == TEXT('.') || Character == TEXT('/');
	}

	static bool IsAlnumAt(FStringView Text, int32 Index)
	{
		return Index < Text.Len() && IsAlnum(Text[Index]);
	}

	/** Past a `Label := Alnum {Alnum|'-'|'.'}` that starts at Index. */
	static int32 SkipLabel(FStringView Text, int32 Index)
	{
		while (Index < Text.Len() && (IsAlnum(Text[Index]) || Text[Index] == TEXT('-') || Text[Index] == TEXT('.')))
		{
			++Index;
		}
		return Index;
	}

	static FStringView WithoutTrailingSlash(FStringView VersePath)
	{
		while (VersePath.Len() > 1 && VersePath.EndsWith(TEXT('/')))
		{
			VersePath.LeftChopInline(1);
		}
		return VersePath;
	}

	/** Whether VersePath is Root or a path under it. */
	static bool IsAtOrUnder(FStringView VersePath, FStringView Root)
	{
		return VersePath.StartsWith(Root, ESearchCase::CaseSensitive)
			&& (VersePath.Len() == Root.Len() || VersePath[Root.Len()] == TEXT('/'));
	}

	static bool IsNamedBy(FStringView PackageVersePath, FStringView NamedVersePath)
	{
		const FStringView Named = WithoutTrailingSlash(NamedVersePath);
		return IsAtOrUnder(Named, PackageVersePath) || IsAtOrUnder(PackageVersePath, Named);
	}
}

void GatherNamedVersePaths(FStringView Text, TArray<FString>& InOutVersePaths)
{
	using namespace NamedNativePackages;

	int32 Index = 0;
	while (Index < Text.Len())
	{
		// Path := '/' Label ['@' Label] {'/' ['(' Path ':)'] Ident}
		const bool bStartsPath = Text[Index] == TEXT('/') && IsAlnumAt(Text, Index + 1) && (Index == 0 || !EndsOperand(Text[Index - 1]));
		if (!bStartsPath)
		{
			++Index;
			continue;
		}

		const int32 Start = Index;
		Index = SkipLabel(Text, Index + 1);
		if (Index < Text.Len() && Text[Index] == TEXT('@') && IsAlnumAt(Text, Index + 1))
		{
			Index = SkipLabel(Text, Index + 1);
		}
		while (Index + 1 < Text.Len() && Text[Index] == TEXT('/') && IsAlpha(Text[Index + 1]))
		{
			++Index;
			while (IsAlnumAt(Text, Index))
			{
				++Index;
			}
		}

		const FStringView VersePath = Text.Mid(Start, Index - Start);
		const bool bGathered = InOutVersePaths.ContainsByPredicate(
			[VersePath](const FString& Gathered)
			{
				return VersePath.Equals(Gathered, ESearchCase::CaseSensitive);
			});
		if (!bGathered)
		{
			InOutVersePaths.Emplace(VersePath);
		}
	}
}

bool IsNativePackageNamed(FStringView PackageVersePath, TConstArrayView<FString> NamedVersePaths)
{
	using namespace NamedNativePackages;

	const FStringView Root = WithoutTrailingSlash(PackageVersePath);
	if (Root.IsEmpty())
	{
		return true;
	}

	for (const FString& NamedVersePath : NamedVersePaths)
	{
		if (IsNamedBy(Root, NamedVersePath))
		{
			return true;
		}
	}
	return false;
}

} // namespace UE::VerseCodeModel::Private
