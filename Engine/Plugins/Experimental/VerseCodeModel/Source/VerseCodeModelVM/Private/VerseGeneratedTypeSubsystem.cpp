// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseGeneratedTypeSubsystem.h"

#include "Containers/StringConv.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "Engine/Engine.h"
#include "Misc/StringBuilder.h"
#include "UObject/Class.h"
#include "UObject/UObjectIterator.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseStruct.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseGeneratedTypeSubsystem)

namespace UE::VerseCodeModelVM::Private
{

/** The path a generated struct was compiled for, from the "(/Scope:)name" it records. */
static UE::Core::FVersePath GetVerseStructPath(const UVerseStruct& Struct)
{
	const FUtf8StringView QualifiedName(Struct.QualifiedName);
	const FUtf8StringView Scope = ::Verse::Names::GetScopePath(QualifiedName);
	if (Scope.IsEmpty())
	{
		return UE::Core::FVersePath();
	}

	TUtf8StringBuilder<256> PathText;
	PathText << Scope << UTF8TEXT('/') << ::Verse::Names::RemoveQualifier(QualifiedName);

	UE::Core::FVersePath Path;
	return UE::Core::FVersePath::TryMake(Path, FString(UTF8_TO_TCHAR(*PathText))) ? Path : UE::Core::FVersePath();
}

} // namespace UE::VerseCodeModelVM::Private

UVerseGeneratedTypeSubsystem* UVerseGeneratedTypeSubsystem::Get()
{
	return GEngine != nullptr ? GEngine->GetEngineSubsystem<UVerseGeneratedTypeSubsystem>() : nullptr;
}

const UStruct* UVerseGeneratedTypeSubsystem::Find(const UE::Core::FVersePath& Path)
{
	if (!bBuilt)
	{
		Rebuild();
	}

	const TWeakObjectPtr<UStruct>* Found = Types.Find(Path);
	if (Found == nullptr)
	{
		return nullptr;
	}

	if (const UStruct* Type = Found->Get(); Type != nullptr && !::Verse::Names::HasVerseDeadPrefix(Type->GetName()))
	{
		return Type;
	}

	Rebuild();
	Found = Types.Find(Path);
	return Found != nullptr ? Found->Get() : nullptr;
}

void UVerseGeneratedTypeSubsystem::Forget()
{
	bBuilt = false;
}

void UVerseGeneratedTypeSubsystem::Deinitialize()
{
	Types.Reset();
	bBuilt = false;

	Super::Deinitialize();
}

void UVerseGeneratedTypeSubsystem::Rebuild()
{
	Types.Reset();

	for (TObjectIterator<UVerseClass> It; It; ++It)
	{
		Add(*It, It->GetVersePath());
	}

	for (TObjectIterator<UVerseStruct> It; It; ++It)
	{
		Add(*It, UE::VerseCodeModelVM::Private::GetVerseStructPath(**It));
	}

	bBuilt = true;
}

void UVerseGeneratedTypeSubsystem::Add(UStruct* Type, const UE::Core::FVersePath& Path)
{
	if (Path.IsValid() && !::Verse::Names::HasVerseDeadPrefix(Type->GetName()))
	{
		Types.Add(Path, Type);
	}
}
