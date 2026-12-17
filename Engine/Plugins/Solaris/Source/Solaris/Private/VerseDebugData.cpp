// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Must include its own header first
#include "VerseDebugData.h"

#include "ISolarisModule.h"
#include "ISolarisRuntime.h"
#include "Misc/CoreMisc.h"
#include "SolarisDebugDatabase.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMVerse.h"
#include "VerseVM/VVMVerseFunction.h"

#if WITH_EDITOR
#include "Containers/Set.h"
#include "Interfaces/ITargetPlatform.h"
#include "UObject/UObjectHash.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseDebugData)

DEFINE_LOG_CATEGORY_STATIC(LogVerseDebugData, Log, All);

namespace
{
enum class EVerseDebugDataPayload : int32
{
	None = 0,
	Package = 1,
	Compact = 2,
};

static bool ShouldLoadCompactDebugData()
{
	return IsRunningClientOnly();
}

}	 // namespace

void UVerseDebugData::PostLoad()
{
	Super::PostLoad();

#if !WITH_EDITORONLY_DATA
	FName UPackageName = GetPackage()->GetFName();
	FName VersePackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(UPackageName);
	ISolarisModule::Get().GetRuntime()->DebugDataLoaded(VersePackageName, this);
#endif
}

void UVerseDebugData::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

	if (Ar.IsLoading())
	{
		int32 PayloadValue = 0;
		Ar << PayloadValue;

		switch (static_cast<EVerseDebugDataPayload>(PayloadValue))
		{
			case EVerseDebugDataPayload::None:
				return;

			case EVerseDebugDataPayload::Compact:
				ClientDebugData = MakeShared<FSolarisClientDebugData>();
				Ar << *ClientDebugData;
				return;

			case EVerseDebugDataPayload::Package:
				if (ShouldLoadCompactDebugData())
				{
					ClientDebugData = MakeShared<FSolarisClientDebugData>();
					ClientDebugData->SerializeFromPackageDebugDataArchive(Ar, *GetPathName());
				}
				else
				{
					if (!DebugData.IsValid())
					{
						DebugData = MakeShared<FSolarisPackageDebugData>();
					}
					Ar << *DebugData;
				}
				return;

			default:
				UE_LOGF(LogVerseDebugData, Error, "Unknown Verse debug data type: %d in package: %ls!", PayloadValue, *GetPathName());
				Ar.SetError();
				return;
		}
	}

	// NOTE: (yiliang.siew) Only servers need the full debug data payload today, and clients/editors can just use
	// the compact represenation for generating callstacks.
	bool bShouldWriteCompactData = false;
#if WITH_EDITOR
	const ITargetPlatform* CookTarget = Ar.CookingTarget();
	bShouldWriteCompactData = CookTarget && !CookTarget->IsServerOnly();
#endif	  // WITH_EDITOR

	EVerseDebugDataPayload Payload = EVerseDebugDataPayload::None;
	if (DebugData.IsValid())
	{
		Payload = bShouldWriteCompactData ? EVerseDebugDataPayload::Compact : EVerseDebugDataPayload::Package;
	}

	int32 PayloadValue = static_cast<int32>(Payload);
	Ar << PayloadValue;

	if (Payload == EVerseDebugDataPayload::Package)
	{
		Ar << *DebugData;
	}
#if WITH_EDITOR
	else if (Payload == EVerseDebugDataPayload::Compact)
	{
		// Matched by path: a payload loaded from disk has no resolved functions, and FindObject is illegal while saving.
		TSet<FString> FunctionsWithoutScript;
		ForEachObjectWithPackage(GetPackage(), [CookTarget, &FunctionsWithoutScript](UObject* Object)
		{
			const UVerseFunction* VerseFunction = Cast<UVerseFunction>(Object);
			if (VerseFunction && !VerseFunction->HasScriptInCook(CookTarget))
			{
				FunctionsWithoutScript.Add(VerseFunction->GetPathName());
			}
			return true;
		});

		FSolarisClientDebugData ClientDebugDataToWrite;
		ClientDebugDataToWrite.SerializeFromPackageDebugData(*DebugData, *GetPathName(), [&FunctionsWithoutScript](const FString& FunctionPathName)
		{
			return !FunctionsWithoutScript.Contains(FunctionPathName);
		});
		Ar << ClientDebugDataToWrite;
	}
#endif	  // WITH_EDITOR
}

void UVerseDebugData::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	Super::GetAssetRegistryTags(Context);

#if WITH_EDITOR
	Context.AddTag(FAssetRegistryTag(Verse::InternalCodegenAssetRegistryTagName, TEXT("True"), FAssetRegistryTag::TT_Hidden));
#endif
}
