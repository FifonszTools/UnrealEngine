// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FProperty;
class UClass;
class UFunction;
class UObject;
class UScriptStruct;
class UStruct;

namespace verse
{
class FContentScope;
}

namespace uLang
{
class CDefinition;
class CFunction;
class CTypeBase;
}

namespace Verse::BPVerseInterop
{
enum class EDelegateOperation : uint8;
}

namespace Verse
{
struct FInitOrValidateUField;

/** BPVerse dialect services that need Engine or the Solaris plugin. Bound by Solaris at startup. */
struct FBPVerseRuntimeDelegates
{
	static SOLARISCORE_API TDelegate<void(UStruct*)> InstallEntryThunks;
	static SOLARISCORE_API TDelegate<UScriptStruct*()> GetLatentActionInfoStruct;
	static SOLARISCORE_API TDelegate<void(const FProperty&, UFunction*& OutFlushNetDormancy, UFunction*& OutMarkPropertyDirty, UFunction*& OutRepNotify)> PopulateReplicatedPropertyPlan;
	static SOLARISCORE_API TDelegate<const TSharedRef<verse::FContentScope>&()> ResolveFallbackScope;
	static SOLARISCORE_API TDelegate<UClass*()> GetLatentCallTaskClass;
	static SOLARISCORE_API TDelegate<void(UObject* Task, UFunction&, FName WorldContextParameterName)> InitializeLatentCallTask;
	static SOLARISCORE_API TDelegate<void(UObject* Task, UObject* Receiver)> SetLatentCallTaskReceiver;
	static SOLARISCORE_API TDelegate<void*(const UObject* Task, FName, const FProperty** OutParameter)> FindLatentCallTaskParameter;
};

// BPVM Verse called through a function without the BPVerse entry thunk runs with no scope guard pushed.
namespace FallbackContentScope
{
SOLARISCORE_API const TSharedRef<verse::FContentScope>& GetActiveOrFallbackScope();
}

#if WITH_VERSE_COMPILER
/** BPVerse script reflection lookups for the BPVM code generator. */
struct FBPVerseCompilerDelegates
{
	static SOLARISCORE_API TDelegate<UObject*(const uLang::CDefinition&)> FindReflectedObject;
	static SOLARISCORE_API TDelegate<TOptional<BPVerseInterop::EDelegateOperation>(const uLang::CFunction&)> FindDelegateOperation;
	static SOLARISCORE_API TDelegate<const uLang::CTypeBase*(const FProperty&)> GetVerseType;
};
#endif

#if WITH_EDITOR
struct FClassGeneratorDelegates
{
	/** Sets the development status metadata on a generated class. The keys come from UValkyrieMetaData, in Engine. */
	static SOLARISCORE_API TDelegate<void(const FInitOrValidateUField&, bool bIsExperimental, bool bIsDeprecated)> ApplyDevelopmentStatusMetaData;
};
#endif
} // namespace Verse
