// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EditApi/NiagaraEditApiEmitters.h"

#include "AssetOperations/NiagaraEmitterAssetOperations.h"
#include "EditApi/NiagaraEditApiUtilities.h"
#include "NiagaraDataInterfaceEmitterBinding.h"
#include "ScopedTransaction.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NiagaraEditApiEmitters)

using UE::Niagara::EditApi::RaiseError;

namespace NiagaraEditApiEmittersPrivate
{
	using FData = FVersionedNiagaraEmitterData;

	bool IsAsset(const UNiagaraEmitter* Emitter)
	{
		return IsValid(Emitter) && Emitter->IsAsset();
	}

	/** Empty when Emitter has Version. An unversioned emitter returns its only data for any guid, so the guid is compared as well. */
	FString ValidateAssetVersion(const UNiagaraEmitter& Emitter, const FGuid& Version)
	{
		const FData* Data = Version.IsValid() ? Emitter.GetEmitterData(Version) : nullptr;
		if (!Data || Data->Version.VersionGuid != Version)
		{
			return FString::Printf(TEXT("Emitter '%s' has no version %s. Pass the id of a record from get_versions."), *Emitter.GetPathName(), *UE::Niagara::EditApi::FormatId(Version));
		}
		return FString();
	}

	FString ValidateEmitterDependencies(const UNiagaraSystem* System, const FData& Proposed)
	{
		// A standalone asset has no sibling emitters to check against; its names resolve once it is added to a system.
		if (System == nullptr)
		{
			return FString();
		}

		for (const FNiagaraDataInterfaceEmitterBinding& Dependency : Proposed.EmitterDependencies)
		{
			if (Dependency.BindingMode != ENiagaraDataInterfaceEmitterBindingMode::Other)
			{
				continue;
			}

			if (!System->GetEmitterHandles().ContainsByPredicate([&Dependency](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetName() == Dependency.EmitterName; }))
			{
				return FString::Printf(TEXT("Emitter dependency '%s' is not an emitter of '%s'."), *Dependency.EmitterName.ToString(), *System->GetPathName());
			}
		}

		return FString();
	}

	/** Why the member of Proposed called Name cannot be written over Current, or empty when it can. */
	FString ValidateSetting(FName Name, const FData& Proposed, const FData& Current, const UNiagaraSystem* System)
	{
		if (Name == GET_MEMBER_NAME_CHECKED(FData, RandomSeed) && Current.DeterminismMode == ENiagaraDeterminismMode::Disabled)
		{
			return TEXT("Select a determinism mode other than disabled before setting the random seed.");
		}

		if (Name == GET_MEMBER_NAME_CHECKED(FData, MaxGPUParticlesSpawnPerFrame))
		{
			if (Current.SimTarget != ENiagaraSimTarget::GPUComputeSim)
			{
				return TEXT("Select GPU simulation before setting its particle spawn limit.");
			}

			return Proposed.MaxGPUParticlesSpawnPerFrame < 0 ? FString(TEXT("Particle counts must be non-negative.")) : FString();
		}

		if (Name == GET_MEMBER_NAME_CHECKED(FData, PreAllocationCount))
		{
			if (Current.AllocationMode == EParticleAllocationMode::AutomaticEstimate)
			{
				return TEXT("Select manual estimate or fixed count before setting pre-allocation.");
			}

			return Proposed.PreAllocationCount < 0 ? FString(TEXT("Particle counts must be non-negative.")) : FString();
		}

		const bool bFixedBounds = Name == GET_MEMBER_NAME_CHECKED(FData, FixedBounds);
		if ((bFixedBounds || Name == GET_MEMBER_NAME_CHECKED(FData, CalculateBoundsMode)) && System && (System->bFixedBounds || System->bAlwaysRender))
		{
			return TEXT("System bounds or always-render settings override emitter bounds.");
		}

		const FBox& Box = Proposed.FixedBounds;
		const bool bOrderedBox = Box.IsValid && !Box.Min.ContainsNaN() && !Box.Max.ContainsNaN() && Box.Min.X <= Box.Max.X && Box.Min.Y <= Box.Max.Y && Box.Min.Z <= Box.Max.Z;
		if (bFixedBounds && (Current.CalculateBoundsMode != ENiagaraEmitterCalculateBoundMode::Fixed || !bOrderedBox))
		{
			return TEXT("Fixed bounds require fixed bounds mode and a valid, finite, ordered box.");
		}

		if (Name == GET_MEMBER_NAME_CHECKED(FData, InterpolatedSpawnMode) && !Current.SpawnScriptProps.Script)
		{
			return TEXT("The selected version has no spawn script to update.");
		}

		if (Name == GET_MEMBER_NAME_CHECKED(FData, EmitterDependencies))
		{
			return ValidateEmitterDependencies(System, Proposed);
		}

		return FString();
	}
}

TArray<FNiagaraApiEmitterVersion> UNiagaraEditApiEmitters::GetVersions(UNiagaraEmitter* Emitter) const
{
	if (!NiagaraEditApiEmittersPrivate::IsAsset(Emitter))
	{
		return RaiseError<TArray<FNiagaraApiEmitterVersion>>(TEXT("Supply a standalone Niagara emitter asset."));
	}

	const FGuid Exposed = Emitter->GetExposedVersion().VersionGuid;
	TArray<FNiagaraApiEmitterVersion> Result;
	for (const FNiagaraAssetVersion& Version : Emitter->GetAllAvailableVersions())
	{
		FNiagaraApiEmitterVersion& Record = Result.AddDefaulted_GetRef();
		Record.Id = FNiagaraApiEmitterVersionId(Version.VersionGuid);
		Record.MajorVersion = Version.MajorVersion;
		Record.MinorVersion = Version.MinorVersion;
		Record.bExposed = Version.VersionGuid == Exposed;
	}

	return Result;
}

UNiagaraEmitterVersionSettings* UNiagaraEditApiEmitters::GetAssetVersionSettings(UNiagaraEmitter* Emitter, const FNiagaraApiEmitterVersionId& VersionId) const
{
	if (!NiagaraEditApiEmittersPrivate::IsAsset(Emitter))
	{
		return RaiseError<UNiagaraEmitterVersionSettings*>(TEXT("Supply a standalone Niagara emitter asset. For a system instance use get_version_settings."));
	}

	// An unversioned emitter returns its only data for any guid, so the guid is compared as well.
	const FGuid& Version = VersionId.GetGuid();
	const FVersionedNiagaraEmitterData* Data = Version.IsValid() ? Emitter->GetEmitterData(Version) : nullptr;
	if (!Data || Data->Version.VersionGuid != Version)
	{
		return RaiseError<UNiagaraEmitterVersionSettings*>(FString::Printf(TEXT("Emitter '%s' has no version %s. Pass the id of a record from get_versions."), *Emitter->GetPathName(), *UE::Niagara::EditApi::FormatId(Version)));
	}

	UNiagaraEmitterVersionSettings* Settings = NewObject<UNiagaraEmitterVersionSettings>();
	Settings->Emitter = Emitter;
	Settings->VersionId = VersionId;
	return Settings;
}

void UNiagaraEditApiEmitters::EnableVersioning(UNiagaraEmitter* Emitter, bool bShouldTransact)
{
	FText Reason;
	if (!NiagaraEditApiEmittersPrivate::IsAsset(Emitter))
	{
		return RaiseError<void>(TEXT("Supply a standalone Niagara emitter asset."));
	}
	if (!UE::Niagara::AssetOperations::EnableEmitterVersioning(*Emitter, &Reason, bShouldTransact))
	{
		return RaiseError<void>(Reason.ToString());
	}
}

FNiagaraApiEmitterVersionId UNiagaraEditApiEmitters::AddVersion(UNiagaraEmitter* Emitter, int32 MajorVersion, int32 MinorVersion, bool bShouldTransact)
{
	FText Reason;
	if (!NiagaraEditApiEmittersPrivate::IsAsset(Emitter))
	{
		return RaiseError<FNiagaraApiEmitterVersionId>(TEXT("Supply a standalone Niagara emitter asset."));
	}
	const FGuid Added = UE::Niagara::AssetOperations::AddEmitterVersion(*Emitter, MajorVersion, MinorVersion, FGuid(), &Reason, bShouldTransact);
	if (!Added.IsValid())
	{
		return RaiseError<FNiagaraApiEmitterVersionId>(Reason.ToString());
	}
	return FNiagaraApiEmitterVersionId(Added);
}

void UNiagaraEditApiEmitters::ExposeVersion(UNiagaraEmitter* Emitter, const FNiagaraApiEmitterVersionId& VersionId, bool bShouldTransact)
{
	FText Reason;
	if (!NiagaraEditApiEmittersPrivate::IsAsset(Emitter))
	{
		return RaiseError<void>(TEXT("Supply a standalone Niagara emitter asset."));
	}
	if (!UE::Niagara::AssetOperations::ExposeEmitterVersion(*Emitter, VersionId.GetGuid(), &Reason, bShouldTransact))
	{
		return RaiseError<void>(Reason.ToString());
	}
}

void UNiagaraEditApiEmitters::DeleteVersion(UNiagaraEmitter* Emitter, const FNiagaraApiEmitterVersionId& VersionId, bool bShouldTransact)
{
	FText Reason;
	if (!NiagaraEditApiEmittersPrivate::IsAsset(Emitter))
	{
		return RaiseError<void>(TEXT("Supply a standalone Niagara emitter asset."));
	}
	if (!UE::Niagara::AssetOperations::DeleteEmitterVersion(*Emitter, VersionId.GetGuid(), &Reason, bShouldTransact))
	{
		return RaiseError<void>(Reason.ToString());
	}
}

void UNiagaraEditApiEmitters::SetParent(UNiagaraEmitter* Emitter, const FNiagaraApiEmitterVersionId& VersionId, UNiagaraEmitter* Parent, const FNiagaraApiEmitterVersionId& ParentVersionId, bool bShouldTransact)
{
	if (!NiagaraEditApiEmittersPrivate::IsAsset(Emitter))
	{
		return RaiseError<void>(TEXT("Supply a standalone Niagara emitter asset."));
	}
	FString Error = NiagaraEditApiEmittersPrivate::ValidateAssetVersion(*Emitter, VersionId.GetGuid());
	if (!Error.IsEmpty())
	{
		return RaiseError<void>(Error);
	}
	if (!IsValid(Parent))
	{
		return RaiseError<void>(TEXT("Supply the emitter asset to inherit from."));
	}
	const FGuid ParentVersion = ParentVersionId.GetGuid().IsValid() ? ParentVersionId.GetGuid() : Parent->GetExposedVersion().VersionGuid;
	Error = NiagaraEditApiEmittersPrivate::ValidateAssetVersion(*Parent, ParentVersion);
	if (!Error.IsEmpty())
	{
		return RaiseError<void>(Error);
	}

	FText Reason;
	if (!UE::Niagara::AssetOperations::SetEmitterParent(FVersionedNiagaraEmitter(Emitter, VersionId.GetGuid()), FVersionedNiagaraEmitter(Parent, ParentVersion), nullptr, &Reason, nullptr, bShouldTransact))
	{
		return RaiseError<void>(Reason.ToString());
	}
}

void UNiagaraEditApiEmitters::RemoveParent(UNiagaraEmitter* Emitter, const FNiagaraApiEmitterVersionId& VersionId, bool bShouldTransact)
{
	if (!NiagaraEditApiEmittersPrivate::IsAsset(Emitter))
	{
		return RaiseError<void>(TEXT("Supply a standalone Niagara emitter asset."));
	}
	const FString Error = NiagaraEditApiEmittersPrivate::ValidateAssetVersion(*Emitter, VersionId.GetGuid());
	if (!Error.IsEmpty())
	{
		return RaiseError<void>(Error);
	}
	FText Reason;
	if (!UE::Niagara::AssetOperations::RemoveEmitterParent(FVersionedNiagaraEmitter(Emitter, VersionId.GetGuid()), &Reason, bShouldTransact))
	{
		return RaiseError<void>(Reason.ToString());
	}
}

UNiagaraEmitterVersionSettings* UNiagaraEditApiEmitters::GetVersionSettings(UNiagaraSystem* System, const FNiagaraEmitterHandle& EmitterHandle) const
{
	if (!IsValid(System))
	{
		return RaiseError<UNiagaraEmitterVersionSettings*>(TEXT("Supply the Niagara system that owns the emitter handle."));
	}

	FString Error;
	const FNiagaraEmitterHandle* Handle = UE::Niagara::EditApi::FindEmitterHandle(*System, EmitterHandle, Error);
	if (!Handle)
	{
		return RaiseError<UNiagaraEmitterVersionSettings*>(Error);
	}

	if (Handle->GetEmitterMode() != ENiagaraEmitterMode::Standard)
	{
		return RaiseError<UNiagaraEmitterVersionSettings*>(FString::Printf(TEXT("Emitter '%s' is a lightweight emitter, which has no versions. Version settings apply to standard emitters."), *Handle->GetName().ToString()));
	}

	const FVersionedNiagaraEmitterData* Data = Handle->GetEmitterData();
	if (!Data)
	{
		return RaiseError<UNiagaraEmitterVersionSettings*>(FString::Printf(TEXT("Emitter '%s' has no data for the version its handle selects."), *Handle->GetName().ToString()));
	}

	UNiagaraEmitterVersionSettings* Settings = NewObject<UNiagaraEmitterVersionSettings>();
	Settings->System = System;
	Settings->Emitter = Handle->GetInstance().Emitter;
	Settings->HandleId = Handle->GetId();
	Settings->VersionId = FNiagaraApiEmitterVersionId(Data->Version.VersionGuid);
	return Settings;
}

FVersionedNiagaraEmitterData* UNiagaraEmitterVersionSettings::FindData() const
{
	UNiagaraEmitter* Owner = Emitter.Get();
	const FGuid& Version = VersionId.GetGuid();
	FVersionedNiagaraEmitterData* Data = Owner && Version.IsValid() ? Owner->GetEmitterData(Version) : nullptr;
	if (!Data || Data->Version.VersionGuid != Version)
	{
		return nullptr;
	}

	if (!HandleId.IsValid())
	{
		return Data;
	}

	// A handle keeps its id when it is bound to another emitter or version, so those are compared as well.
	const UNiagaraSystem* OwnerSystem = System.Get();
	const FNiagaraEmitterHandle* Handle = OwnerSystem ? OwnerSystem->GetEmitterHandles().FindByPredicate([this](const FNiagaraEmitterHandle& Candidate) { return Candidate.GetId() == HandleId; }) : nullptr;
	return Handle && Handle->GetEmitterBase() == Owner && Handle->GetEmitterData() == Data ? Data : nullptr;
}

FVersionedNiagaraEmitterData* UNiagaraEmitterVersionSettings::Resolve() const
{
	if (FVersionedNiagaraEmitterData* Data = FindData())
	{
		return Data;
	}

	return RaiseError<FVersionedNiagaraEmitterData*>(FString::Printf(TEXT("Emitter settings for version %s are stale. Acquire the settings again from the current asset or system handle."), *UE::Niagara::EditApi::FormatId(VersionId.GetGuid())));
}

void UNiagaraEmitterVersionSettings::Write(FName PropertyName, const FVersionedNiagaraEmitterData& Properties)
{
	FVersionedNiagaraEmitterData* Data = Resolve();
	FProperty* Property = FindFieldChecked<FProperty>(FVersionedNiagaraEmitterData::StaticStruct(), PropertyName);
	if (!Data || Property->Identical_InContainer(&Properties, Data))
	{
		return;
	}

	FString Error = NiagaraEditApiEmittersPrivate::ValidateSetting(PropertyName, Properties, *Data, System.Get());
	if (!Error.IsEmpty())
	{
		RaiseError<void>(Error);
		return;
	}

	UNiagaraEmitter* Owner = Emitter.Get();
	const FScopedTransaction Transaction(NSLOCTEXT("NiagaraEditApiEmitters", "SetEmitterSetting", "Set emitter setting"));
	// Modify listeners can remove the version or change the settings this value depends on, so both are checked again
	// before PreEditChange. A refusal here leaves the listener's own edit in the transaction and notifies nothing.
	Owner->Modify();
	Data = Resolve();
	if (!Data)
	{
		return;
	}

	Error = NiagaraEditApiEmittersPrivate::ValidateSetting(PropertyName, Properties, *Data, System.Get());
	if (!Error.IsEmpty())
	{
		RaiseError<void>(Error);
		return;
	}

	Owner->PreEditChange(Property);
	Property->CopyCompleteValue_InContainer(Data, &Properties);
	FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
	Owner->PostEditChangeVersionedProperty(Event, VersionId.GetGuid());
}

#define NIAGARA_VERSION_SETTING(Type, ParamType, Name, Member) \
	Type UNiagaraEmitterVersionSettings::Get##Name() const \
	{ \
		const FVersionedNiagaraEmitterData* Data = Resolve(); \
		return Data ? Data->Member : Type{}; \
	} \
	void UNiagaraEmitterVersionSettings::Set##Name(ParamType Value) \
	{ \
		FVersionedNiagaraEmitterData Properties; \
		Properties.Member = Value; \
		Write(GET_MEMBER_NAME_CHECKED(FVersionedNiagaraEmitterData, Member), Properties); \
	}

NIAGARA_VERSION_SETTING(bool, bool, LocalSpace, bLocalSpace)
NIAGARA_VERSION_SETTING(ENiagaraDeterminismMode, ENiagaraDeterminismMode, DeterminismMode, DeterminismMode)
NIAGARA_VERSION_SETTING(int32, int32, RandomSeed, RandomSeed)
NIAGARA_VERSION_SETTING(ENiagaraInterpolatedSpawnMode, ENiagaraInterpolatedSpawnMode, InterpolatedSpawnMode, InterpolatedSpawnMode)
NIAGARA_VERSION_SETTING(ENiagaraSimTarget, ENiagaraSimTarget, SimTarget, SimTarget)
NIAGARA_VERSION_SETTING(ENiagaraEmitterImportance, ENiagaraEmitterImportance, Importance, Importance)
NIAGARA_VERSION_SETTING(ENiagaraEmitterCalculateBoundMode, ENiagaraEmitterCalculateBoundMode, CalculateBoundsMode, CalculateBoundsMode)
NIAGARA_VERSION_SETTING(FBox, const FBox&, FixedBounds, FixedBounds)
NIAGARA_VERSION_SETTING(bool, bool, RequiresPersistentIDs, bRequiresPersistentIDs)
NIAGARA_VERSION_SETTING(FNiagaraPlatformSet, const FNiagaraPlatformSet&, Platforms, Platforms)
NIAGARA_VERSION_SETTING(FNiagaraEmitterScalabilityOverrides, const FNiagaraEmitterScalabilityOverrides&, ScalabilityOverrides, ScalabilityOverrides)
NIAGARA_VERSION_SETTING(int32, int32, MaxGPUParticlesSpawnPerFrame, MaxGPUParticlesSpawnPerFrame)
NIAGARA_VERSION_SETTING(EParticleAllocationMode, EParticleAllocationMode, AllocationMode, AllocationMode)
NIAGARA_VERSION_SETTING(int32, int32, PreAllocationCount, PreAllocationCount)
NIAGARA_VERSION_SETTING(TArray<FNiagaraDataInterfaceEmitterBinding>, const TArray<FNiagaraDataInterfaceEmitterBinding>&, EmitterDependencies, EmitterDependencies)
NIAGARA_VERSION_SETTING(TArray<FString>, const TArray<FString>&, AttributesToPreserve, AttributesToPreserve)
NIAGARA_VERSION_SETTING(ENiagaraEmitterDefaultSummaryState, ENiagaraEmitterDefaultSummaryState, AddEmitterDefaultViewState, AddEmitterDefaultViewState)

#undef NIAGARA_VERSION_SETTING
