// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TypeDumpText.h"

#include "Containers/StringConv.h"
#include "Misc/Char.h"
#include "Templates/Function.h"
#include "Templates/Tuple.h"

static bool IsNameChar(TCHAR Char)
{
	return FChar::IsAlnum(Char) || Char == TEXT('_');
}

static bool IsOpen(TCHAR Char)
{
	return Char == TEXT('(') || Char == TEXT('[') || Char == TEXT('{');
}

static bool IsClose(TCHAR Char)
{
	return Char == TEXT(')') || Char == TEXT(']') || Char == TEXT('}');
}

// Where the term that starts at Start ends in Text
static int32 FindTermEnd(const FString& Text, int32 Start)
{
	int32 End = Start;
	while (End < Text.Len() && IsNameChar(Text[End]))
	{
		++End;
	}
	if (End == Start || End >= Text.Len() || Text[End] != TEXT('('))
	{
		return End;
	}
	for (int32 Depth = 0; End < Text.Len(); ++End)
	{
		Depth += IsOpen(Text[End]) ? 1 : IsClose(Text[End]) ? -1 : 0;
		if (Depth == 0)
		{
			return End + 1;
		}
	}
	return End;
}

// Where the term around Start starts in Text: the name before the nearest "(" that is open there and has one. INDEX_NONE
// with none.
static int32 FindEnclosingTerm(const FString& Text, int32 Start)
{
	int32 Depth = 0;
	for (int32 Open = Start - 1; Open > 0; --Open)
	{
		const TCHAR Char = Text[Open];
		if (IsClose(Char))
		{
			++Depth;
		}
		else if (IsOpen(Char) && Depth > 0)
		{
			--Depth;
		}
		else if (Char == TEXT('(') && IsNameChar(Text[Open - 1]))
		{
			int32 Name = Open;
			while (Name > 0 && IsNameChar(Text[Name - 1]))
			{
				--Name;
			}
			return Name;
		}
	}
	return INDEX_NONE;
}

bool IsSameButForTypes(const FString& Legacy, const FString& Queries, TFunctionRef<bool(const FString& LegacyType, const FString& QueriesType, int32 QueriesStart)> IsExpected)
{
	int32 LegacyIndex = 0;
	int32 QueriesIndex = 0;
	while (LegacyIndex < Legacy.Len() || QueriesIndex < Queries.Len())
	{
		if (LegacyIndex < Legacy.Len() && QueriesIndex < Queries.Len() && Legacy[LegacyIndex] == Queries[QueriesIndex])
		{
			++LegacyIndex;
			++QueriesIndex;
			continue;
		}

		// The term the difference is in, on each side, and then the terms around it
		int32 LegacyStart = LegacyIndex;
		while (LegacyStart > 0 && IsNameChar(Legacy[LegacyStart - 1]))
		{
			--LegacyStart;
		}
		int32 QueriesStart = QueriesIndex;
		while (QueriesStart > 0 && IsNameChar(Queries[QueriesStart - 1]))
		{
			--QueriesStart;
		}
		bool bExpected = false;
		while (LegacyStart != INDEX_NONE && QueriesStart != INDEX_NONE && !bExpected)
		{
			const int32 LegacyEnd = FindTermEnd(Legacy, LegacyStart);
			const int32 QueriesEnd = FindTermEnd(Queries, QueriesStart);
			if (LegacyEnd > LegacyStart && QueriesEnd > QueriesStart && LegacyEnd >= LegacyIndex && QueriesEnd >= QueriesIndex && (LegacyEnd > LegacyIndex || QueriesEnd > QueriesIndex)
				&& IsExpected(Legacy.Mid(LegacyStart, LegacyEnd - LegacyStart), Queries.Mid(QueriesStart, QueriesEnd - QueriesStart), QueriesStart))
			{
				LegacyIndex = LegacyEnd;
				QueriesIndex = QueriesEnd;
				bExpected = true;
			}
			else
			{
				LegacyStart = FindEnclosingTerm(Legacy, LegacyStart);
				QueriesStart = FindEnclosingTerm(Queries, QueriesStart);
			}
		}
		if (!bExpected)
		{
			return false;
		}
	}
	return true;
}

// The name and the type of Term, if it is "Alias(<name>, <type>)" of a type alias of the source
static bool SplitSourceAlias(const FString& Term, FString& OutName, FString& OutType)
{
	static const TCHAR AliasCall[] = TEXT("Alias(");
	const int32 NameStart = FCString::Strlen(AliasCall);
	if (!Term.StartsWith(AliasCall, ESearchCase::CaseSensitive) || !Term.EndsWith(TEXT(")"), ESearchCase::CaseSensitive))
	{
		return false;
	}
	int32 NameEnd = NameStart;
	for (int32 Depth = 0; NameEnd < Term.Len() && (Term[NameEnd] != TEXT(',') || Depth > 0); ++NameEnd)
	{
		Depth += IsOpen(Term[NameEnd]) ? 1 : IsClose(Term[NameEnd]) ? -1 : 0;
	}
	if (NameEnd + 2 >= Term.Len())
	{
		return false;
	}
	OutName = Term.Mid(NameStart, NameEnd - NameStart);
	OutType = Term.Mid(NameEnd + 2, Term.Len() - NameEnd - 3);
	return !OutName.StartsWith(TEXT("(/Verse.org/Verse:)"), ESearchCase::CaseSensitive);
}

// Where each weak map of Text starts and ends, "Map(.., weak)"
static void FindWeakMaps(const FString& Text, TArray<TPair<int32, int32>>& OutWeakMaps)
{
	static const TCHAR MapCall[] = TEXT("Map(");
	static const TCHAR WeakEnd[] = TEXT(", weak)");
	for (int32 Start = Text.Find(MapCall, ESearchCase::CaseSensitive); Start != INDEX_NONE; Start = Text.Find(MapCall, ESearchCase::CaseSensitive, ESearchDir::FromStart, Start + 1))
	{
		const int32 End = FindTermEnd(Text, Start);
		if ((Start == 0 || !IsNameChar(Text[Start - 1])) && Text.Mid(Start, End - Start).EndsWith(WeakEnd, ESearchCase::CaseSensitive))
		{
			OutWeakMaps.Add(TPair<int32, int32>(Start, End));
		}
	}
}

void AddWeakMapAliases(const uLang::CUTF8String& Text, TArray<FString>& OutAliases)
{
	static const TCHAR AliasCall[] = TEXT("Alias(");
	const FString String(UTF8_TO_TCHAR(Text.AsCString()));
	TArray<TPair<int32, int32>> WeakMaps;
	FindWeakMaps(String, WeakMaps);
	for (const TPair<int32, int32>& WeakMap : WeakMaps)
	{
		for (int32 Start = String.Find(AliasCall, ESearchCase::CaseSensitive, ESearchDir::FromStart, WeakMap.Key); Start != INDEX_NONE && Start < WeakMap.Value;
			Start = String.Find(AliasCall, ESearchCase::CaseSensitive, ESearchDir::FromStart, Start + 1))
		{
			FString Name;
			FString Type;
			if (SplitSourceAlias(String.Mid(Start, FindTermEnd(String, Start) - Start), Name, Type))
			{
				OutAliases.AddUnique(Name);
			}
		}
	}
}

bool IsSameButForWeakMapAliases(const uLang::CUTF8String& Legacy, const uLang::CUTF8String& Queries, const TArray<FString>& Aliases)
{
	if (Legacy == Queries)
	{
		return false;
	}
	const FString QueriesString(UTF8_TO_TCHAR(Queries.AsCString()));
	TArray<TPair<int32, int32>> WeakMaps;
	FindWeakMaps(QueriesString, WeakMaps);
	return IsSameButForTypes(FString(UTF8_TO_TCHAR(Legacy.AsCString())), QueriesString, [&Aliases, &WeakMaps](const FString& LegacyType, const FString& QueriesType, int32 QueriesStart)
	{
		FString Name;
		FString Type;
		return SplitSourceAlias(QueriesType, Name, Type) && Type == LegacyType
			&& (Aliases.Contains(Name) || WeakMaps.ContainsByPredicate([QueriesStart](const TPair<int32, int32>& WeakMap) { return WeakMap.Key <= QueriesStart && QueriesStart < WeakMap.Value; }));
	});
}

bool IsSameButForInstances(const uLang::CUTF8String& First, const uLang::CUTF8String& Second)
{
	// "Class(<definition> [t := .. / ..])", and "Class(negative <definition> [..])"
	const auto GetDefinition = [](const FString& Type)
	{
		const int32 Arguments = Type.Find(TEXT(" ["), ESearchCase::CaseSensitive);
		return Arguments != INDEX_NONE && Type.EndsWith(TEXT("])"), ESearchCase::CaseSensitive) ? Type.Left(Arguments) : FString();
	};
	return First != Second && IsSameButForTypes(FString(UTF8_TO_TCHAR(First.AsCString())), FString(UTF8_TO_TCHAR(Second.AsCString())), [&GetDefinition](const FString& FirstType, const FString& SecondType, int32)
	{
		const FString Definition = GetDefinition(FirstType);
		return !Definition.IsEmpty() && Definition == GetDefinition(SecondType);
	});
}
