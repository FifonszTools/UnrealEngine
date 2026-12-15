// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SolarisCoreDelegates.h"

#include "Misc/AssertionMacros.h"
#include "VerseVM/VVMContentScope.h"

namespace Verse
{
TDelegate<void(UStruct*)> FBPVerseRuntimeDelegates::InstallEntryThunks;
TDelegate<UScriptStruct*()> FBPVerseRuntimeDelegates::GetLatentActionInfoStruct;
TDelegate<void(const FProperty&, UFunction*&, UFunction*&, UFunction*&)> FBPVerseRuntimeDelegates::PopulateReplicatedPropertyPlan;
TDelegate<const TSharedRef<verse::FContentScope>&()> FBPVerseRuntimeDelegates::ResolveFallbackScope;
TDelegate<UClass*()> FBPVerseRuntimeDelegates::GetLatentCallTaskClass;
TDelegate<void(UObject*, UFunction&, FName)> FBPVerseRuntimeDelegates::InitializeLatentCallTask;
TDelegate<void(UObject*, UObject*)> FBPVerseRuntimeDelegates::SetLatentCallTaskReceiver;
TDelegate<void*(const UObject*, FName, const FProperty**)> FBPVerseRuntimeDelegates::FindLatentCallTaskParameter;

const TSharedRef<verse::FContentScope>& FallbackContentScope::GetActiveOrFallbackScope()
{
	if (verse::FContentScopeGuard::IsActive())
	{
		return verse::FContentScopeGuard::GetActiveScope();
	}
	checkf(FBPVerseRuntimeDelegates::ResolveFallbackScope.IsBound(), TEXT("FBPVerseRuntimeDelegates::ResolveFallbackScope is not bound."));
	return FBPVerseRuntimeDelegates::ResolveFallbackScope.Execute();
}

#if WITH_VERSE_COMPILER
TDelegate<UObject*(const uLang::CDefinition&)> FBPVerseCompilerDelegates::FindReflectedObject;
TDelegate<TOptional<BPVerseInterop::EDelegateOperation>(const uLang::CFunction&)> FBPVerseCompilerDelegates::FindDelegateOperation;
TDelegate<const uLang::CTypeBase*(const FProperty&)> FBPVerseCompilerDelegates::GetVerseType;
#endif

#if WITH_EDITOR
TDelegate<void(const FInitOrValidateUField&, bool, bool)> FClassGeneratorDelegates::ApplyDevelopmentStatusMetaData;
#endif
} // namespace Verse
