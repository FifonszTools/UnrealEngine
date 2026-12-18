// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseNamedColors.h"

#include "Api/VerseCodeModelText.h"
#include "Containers/Array.h"
#include "Interfaces/IPluginManager.h"
#include "Logging/LogMacros.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseNamedColors, Log, All);

namespace UE::VerseNamedColors::Private
{
	static const TCHAR* const NamedColorsVersePathText = TEXT("/Verse.org/Colors/NamedColors");

	/** `Name<public> : color = MakeColorFromHex("RRGGBB")`, the name sometimes qualified: `(NamedColors:)Tan<public>`. */
	static bool ReadDeclaration(const FString& Line, FVerseNamedColor& OutColor)
	{
		static const FString Call(TEXT("MakeColorFromHex(\""));

		const int32 CallAt = Line.Find(Call, ESearchCase::CaseSensitive);
		const int32 HexEnd = CallAt != INDEX_NONE ? Line.Find(TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromStart, CallAt + Call.Len()) : INDEX_NONE;
		int32 NameEnd = INDEX_NONE;
		if (HexEnd == INDEX_NONE || !Line.FindChar(TEXT('<'), NameEnd) || NameEnd > CallAt)
		{
			return false;
		}

		FString Name = Line.Left(NameEnd).TrimStartAndEnd();
		int32 QualifierEnd = INDEX_NONE;
		if (Name.StartsWith(TEXT("(")) && Name.FindChar(TEXT(')'), QualifierEnd))
		{
			Name.RightChopInline(QualifierEnd + 1);
		}
		if (Name.IsEmpty())
		{
			return false;
		}

		OutColor.Name = MoveTemp(Name);
		OutColor.Hex = FColor::FromHex(Line.Mid(CallAt + Call.Len(), HexEnd - CallAt - Call.Len()));
		return true;
	}

	static TArray<FVerseNamedColor> ReadNamedColors()
	{
		TArray<FVerseNamedColor> Colors;

		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("VerseColors"));
		const FString SourcePath = Plugin ? Plugin->GetBaseDir() / TEXT("Source/VerseColors/Verse/Colors/Colors.native.verse") : FString();
		TArray<FString> Lines;
		if (SourcePath.IsEmpty() || !FFileHelper::LoadFileToStringArray(Lines, *SourcePath))
		{
			UE_LOGF(LogVerseNamedColors, Warning, "The named colours are not read: no Verse source at '%ls'.", *SourcePath);
			return Colors;
		}

		bool bInModule = false;
		for (const FString& Line : Lines)
		{
			if (!bInModule)
			{
				bInModule = Line.StartsWith(TEXT("NamedColors"), ESearchCase::CaseSensitive) && Line.Contains(TEXT("module"), ESearchCase::CaseSensitive);
				continue;
			}
			// The module's definitions are indented under it, and the first line that is not ends it.
			if (!Line.TrimStartAndEnd().IsEmpty() && !FChar::IsWhitespace(Line[0]))
			{
				break;
			}

			FVerseNamedColor Color;
			if (ReadDeclaration(Line, Color))
			{
				Colors.Add(MoveTemp(Color));
			}
		}

		UE_LOGF(LogVerseNamedColors, Log, "Read %d named colours from '%ls'.", Colors.Num(), *SourcePath);
		return Colors;
	}
}

TConstArrayView<FVerseNamedColor> FVerseNamedColors::List()
{
	static const TArray<FVerseNamedColor> Colors = UE::VerseNamedColors::Private::ReadNamedColors();
	return Colors;
}

const FVerseNamedColor* FVerseNamedColors::Find(FStringView Name)
{
	return List().FindByPredicate([Name](const FVerseNamedColor& Candidate)
		{
			return FStringView(Candidate.Name).Equals(Name, ESearchCase::CaseSensitive);
		});
}

TArray<const FVerseNamedColor*> FVerseNamedColors::Filter(TConstArrayView<FVerseNamedColor> Colors, FStringView FilterText)
{
	const FString Wanted = FString(FilterText).TrimStartAndEnd();

	TArray<const FVerseNamedColor*> Exact;
	TArray<const FVerseNamedColor*> Starting;
	TArray<const FVerseNamedColor*> Holding;
	for (const FVerseNamedColor& Color : Colors)
	{
		if (Wanted.IsEmpty() || Color.Name.StartsWith(Wanted, ESearchCase::IgnoreCase))
		{
			(Color.Name.Equals(Wanted, ESearchCase::IgnoreCase) ? Exact : Starting).Add(&Color);
		}
		else if (Color.Name.Contains(Wanted, ESearchCase::IgnoreCase))
		{
			Holding.Add(&Color);
		}
	}

	TArray<const FVerseNamedColor*> Filtered = MoveTemp(Exact);
	Filtered.Append(Starting);
	Filtered.Append(Holding);
	return Filtered;
}

FString FVerseNamedColors::Spell(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath, FStringView Name)
{
	using namespace UE::VerseNamedColors::Private;

	const UE::Core::FVersePath ModuleVersePath = MakeVersePath(NamedColorsVersePathText);
	const TOptional<FString> Spelling = CodeModel.Text().SpellReference(MakeChildVersePath(ModuleVersePath, FString(Name)), ClassVersePath);
	return Spelling.IsSet() ? *Spelling : FString(TEXT("(")) + NamedColorsVersePathText + TEXT(":)") + FString(Name);
}
