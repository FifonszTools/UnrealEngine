// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Types/VerseCodeModelPath.h"

#include "Internationalization/Text.h"
#include "Nodes/VerseCodeModelValue.h"
#include "VerseCodeModelLog.h"

UE::Core::FVersePath MakeVersePath(const FString& PathText)
{
	UE::Core::FVersePath Path;
	FText ErrorMessage;
	if (!UE::Core::FVersePath::TryMake(Path, PathText, &ErrorMessage))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not a Verse path: %ls", *PathText, *ErrorMessage.ToString());
		return {};
	}

	return Path;
}

UE::Core::FVersePath MakeChildVersePath(const UE::Core::FVersePath& Parent, const FString& Name)
{
	if (!Parent.IsValid())
	{
		return {};
	}

	return MakeVersePath(Parent.ToString() + TEXT("/") + Name);
}

UE::Core::FVersePath MakeChildVersePath(const UE::Core::FVersePath& Parent, FName Name)
{
	return MakeChildVersePath(Parent, Name.ToString());
}

UE::Core::FVersePath MakeChildVersePath(const UE::Core::FVersePath& Parent, const TCHAR* Name)
{
	return MakeChildVersePath(Parent, FString(Name));
}

FString GetVersePathLeaf(const UE::Core::FVersePath& VersePath)
{
	const FString& PathText = VersePath.ToString();

	int32 LastSeparator = INDEX_NONE;
	return PathText.FindLastChar(TEXT('/'), LastSeparator)
		? PathText.RightChop(LastSeparator + 1)
		: PathText;
}

UE::Core::FVersePath GetVersePathParent(const UE::Core::FVersePath& VersePath)
{
	const FString& PathText = VersePath.ToString();

	int32 LastSeparator = INDEX_NONE;
	if (!PathText.FindLastChar(TEXT('/'), LastSeparator) || LastSeparator == 0)
	{
		return {};
	}

	return MakeVersePath(PathText.Left(LastSeparator));
}
