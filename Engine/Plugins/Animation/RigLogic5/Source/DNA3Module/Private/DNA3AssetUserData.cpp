// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DNA3AssetUserData.h"

#include "DNA3Asset.h"
#include "DNA3CookCache.h"
#include "DNA3ImageExtension.h"
#include "DNA3LoadArchive.h"
#include "DNA3Module.h"

#include "Engine/SkeletalMesh.h"
#include "Serialization/Archive.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"

#if WITH_EDITOR
#include "Cooker/CookDependency.h"
#include "Cooker/CookEvents.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(DNA3AssetUserData)

namespace UE::DNA3Module::Private
{
	// The first byte of the cooked form UDNA3AssetUserData::Serialize adds to the tagged properties, 0 for no mesh data;
	// stepped on any change of the bytes behind it.
	constexpr uint8 CookedMeshDataLayout = 1;
}

const TSharedPtr<const TArray<uint8>>& UDNA3AssetUserData::GetCookedMeshData() const
{
	return CookedMeshData;
}

void UDNA3AssetUserData::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);
	// Every pass of a cook's save, its reference collectors too, writes the same bytes; as UDNA3Asset's cooked form.
	const bool bCookedForm = (Ar.IsSaving() && Ar.IsCooking()) || Ar.IsLoadingFromCookedPackage();
	if (!bCookedForm)
	{
		return;
	}
	if (Ar.IsLoading())
	{
		CookedMeshData.Reset();
		if (Ar.IsError())
		{
			return;
		}
		const UE::DNA3Module::Private::FLoadArchive Archive(Ar, this);
		uint8 Layout = 0;
		// A package cooked by a build that wrote no such byte ends here.
		if (!Archive.Read(Layout))
		{
			return;
		}
		int32 Num = 0;
		TArray<uint8> Bytes;
		// The byte, and behind CookedMeshDataLayout the record, end the export: another layout, a length the archive does
		// not hold and bytes left behind them are of no form this build wrote, and the export is read past to its end.
		const bool bForm = Layout == 0 || (Layout == UE::DNA3Module::Private::CookedMeshDataLayout && Archive.Read(Num) && Archive.ReadBytes(Num, Bytes));
		if (!bForm || !Archive.IsAtTheEnd())
		{
			Archive.SkipToTheEnd(true);
			return;
		}
		if (Layout != 0 && !Ar.IsError())
		{
			CookedMeshData = MakeShared<TArray<uint8>>(MoveTemp(Bytes));
		}
		return;
	}
	TArray<uint8>* Prepared = nullptr;
#if WITH_EDITOR
	// The shared buffer, written from in place: a saving archive reads the array, never writes it.
	if (const TSharedRef<FPreparedMeshData>* Entry = CookedMeshDataByTarget.Find(Ar.CookingTarget()))
	{
		Prepared = &(*Entry)->Bytes;
	}
#endif
	uint8 Layout = Prepared != nullptr ? UE::DNA3Module::Private::CookedMeshDataLayout : 0;
	Ar << Layout;
	if (Prepared != nullptr)
	{
		Ar << *Prepared;
	}
}

void UDNA3AssetUserData::PreSave(FObjectPreSaveContext SaveContext)
{
	Super::PreSave(SaveContext);
#if WITH_EDITOR
	const ITargetPlatform* const Target = SaveContext.GetTargetPlatform();
	// Asked ahead of the removal: the target's own standing entry is shared like any other of its key.
	const TSharedPtr<FPreparedMeshData> Prepared = SaveContext.IsCooking() ? PrepareCook() : nullptr;
	CookedMeshDataByTarget.Remove(Target);
	if (Prepared.IsValid())
	{
		CookedMeshDataByTarget.Add(Target, Prepared.ToSharedRef());
	}
#endif
}

#if WITH_EDITOR
TSharedPtr<UDNA3AssetUserData::FPreparedMeshData> UDNA3AssetUserData::PrepareCook() const
{
	const USkeletalMesh* const Mesh = Cast<USkeletalMesh>(GetOuter());
	const IDNA3ImageExtension* const ImageExtension = FDNA3Module::Get().GetImageExtension();
	if (Mesh == nullptr || DNA3Asset == nullptr || ImageExtension == nullptr)
	{
		return nullptr;
	}
	const TUniquePtr<const IDNA3MeshDataInputs> Inputs = ImageExtension->ReadMeshDataInputs(*Mesh, *DNA3Asset);
	if (!Inputs.IsValid())
	{
		return nullptr;
	}
	const FString MeshDataKey = ImageExtension->GetMeshDataCookKey(*Inputs);
	if (MeshDataKey.IsEmpty())
	{
		return nullptr;
	}
	// One bucket with the cooked image's: no input of the image's key begins "MeshData=".
	const FString CacheKey = UE::DNA3Module::Private::CookKeyOf({TEXT("MeshData=") + MeshDataKey});
	for (const TPair<const ITargetPlatform*, TSharedRef<FPreparedMeshData>>& Each : CookedMeshDataByTarget)
	{
		if (Each.Value->CacheKey == CacheKey)
		{
			return Each.Value;
		}
	}
	const UDNA3Asset& Asset = *DNA3Asset;
	const TSharedRef<FPreparedMeshData> Prepared = MakeShared<FPreparedMeshData>();
	Prepared->CacheKey = CacheKey;
	const IDNA3MeshDataInputs& MeshInputs = *Inputs;
	const auto Gate = [ImageExtension, &MeshInputs, &Prepared](TArray<uint8>&& Bytes) -> FString
	{
		FString Refusal = ImageExtension->ValidateCookedMeshData(Bytes, MeshInputs);
		if (Refusal.IsEmpty())
		{
			Prepared->Bytes = MoveTemp(Bytes);
		}
		return Refusal;
	};
	const auto Build = [ImageExtension, &MeshInputs]() -> TArray<uint8>
	{
		return ImageExtension->CookMeshData(MeshInputs);
	};
	using namespace UE::DNA3Module::Private;
	const FCookCacheResult Cooked = TakeOrBuildCooked(GetPathName(), TEXT("cooked mesh data"), CacheKey, Gate, Build);
	if (Cooked.Outcome == ECookCacheOutcome::BuiltRefused)
	{
		UE_LOGF(LogDNA3, Warning, "%ls: no cooked mesh data is written for %ls: the built one is refused: %ls", *Mesh->GetPathName(), *Asset.GetPathName(), *Cooked.Refusal);
	}
	return Cooked.Outcome == ECookCacheOutcome::Cached || Cooked.Outcome == ECookCacheOutcome::Built ? Prepared.ToSharedPtr() : nullptr;
}

void UDNA3AssetUserData::OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext)
{
	Super::OnCookEvent(CookEvent, CookContext);
	if (CookEvent != UE::Cook::ECookEvent::PlatformCookDependencies || !CookContext.IsCooking() || Cast<USkeletalMesh>(GetOuter()) == nullptr || DNA3Asset == nullptr)
	{
		return;
	}
	const IDNA3ImageExtension* const ImageExtension = FDNA3Module::Get().GetImageExtension();
	if (ImageExtension == nullptr)
	{
		return;
	}
	ImageExtension->OnCookEvent(CookEvent, CookContext, EDNA3CookOutput::MeshData);
	CookContext.AddSaveBuildDependency(UE::Cook::FCookDependency::Package(DNA3Asset->GetPackage()->GetFName()));
}

void UDNA3AssetUserData::ClearAllCachedCookedPlatformData()
{
	Super::ClearAllCachedCookedPlatformData();
	CookedMeshDataByTarget.Reset();
}
#endif

#if WITH_EDITORONLY_DATA
void UDNA3AssetUserData::AppendToClassSchema(FAppendToClassSchemaContext& Context)
{
	Super::AppendToClassSchema(Context);
	const uint8 Layout = UE::DNA3Module::Private::CookedMeshDataLayout;
	Context.Update(&Layout, sizeof(Layout));
}
#endif
