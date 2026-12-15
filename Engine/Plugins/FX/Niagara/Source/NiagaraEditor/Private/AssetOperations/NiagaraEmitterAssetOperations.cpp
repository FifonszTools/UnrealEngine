// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetOperations/NiagaraEmitterAssetOperations.h"

#include "AssetOperations/NiagaraVersionAssetOperations.h"
#include "Internationalization/Text.h"
#include "ScopedTransaction.h"

#define LOCTEXT_NAMESPACE "NiagaraEmitterAssetOperations"

namespace UE::Niagara::AssetOperations
{

bool CanSetEmitterParent(const FVersionedNiagaraEmitter& Emitter, const FVersionedNiagaraEmitter& NewParent, FText& OutReason, const UNiagaraEmitter* EditedAsset)
{
	if (Emitter.GetEmitterData() == nullptr)
	{
		OutReason = LOCTEXT("NoEmitterVersion", "The emitter has no such version.");
		return false;
	}
	if (NewParent.Emitter == nullptr || NewParent.GetEmitterData() == nullptr)
	{
		OutReason = LOCTEXT("NoParentVersion", "The new parent has no such version.");
		return false;
	}
	if (!NewParent.Emitter->IsAsset())
	{
		OutReason = FText::Format(LOCTEXT("ParentNotAsset", "'{0}' is not an emitter asset; an emitter inherits only from one."), FText::FromString(NewParent.Emitter->GetPathName()));
		return false;
	}
	// Walks the new parent's own parents, so the emitter is never its own ancestor. Visited stops at a loop older assets can already have.
	TSet<const UNiagaraEmitter*> Visited;
	for (FVersionedNiagaraEmitter Ancestor = NewParent; Ancestor.Emitter != nullptr; Ancestor = Ancestor.GetEmitterData() != nullptr ? Ancestor.GetEmitterData()->GetParent() : FVersionedNiagaraEmitter())
	{
		bool bAlreadyVisited = false;
		Visited.Add(Ancestor.Emitter, &bAlreadyVisited);
		if (Ancestor.Emitter == Emitter.Emitter || (EditedAsset != nullptr && Ancestor.Emitter == EditedAsset) || bAlreadyVisited)
		{
			OutReason = FText::Format(LOCTEXT("ParentCycle", "'{0}' is or inherits from the emitter, which cannot inherit from itself."), FText::FromString(NewParent.Emitter->GetName()));
			return false;
		}
	}
	return true;
}

bool SetEmitterParent(const FVersionedNiagaraEmitter& Emitter, const FVersionedNiagaraEmitter& NewParent, const UNiagaraEmitter* EditedAsset, FText* OutReason, TArray<INiagaraMergeManager::FMergeEmitterResults>* OutMergeResults, bool bShouldTransact)
{
	FText Reason;
	if (!CanSetEmitterParent(Emitter, NewParent, Reason, EditedAsset))
	{
		if (OutReason != nullptr)
		{
			*OutReason = MoveTemp(Reason);
		}
		return false;
	}
	const FScopedTransaction Transaction(LOCTEXT("SetEmitterParent", "Set Parent Emitter"), bShouldTransact);
	Emitter.Emitter->PreEditChange(nullptr);
	Emitter.Emitter->Modify();
	FVersionedNiagaraEmitterData* Data = Emitter.GetEmitterData();
	Data->Reparent(NewParent);
	// The merge returns one result per version, in version order, and a sibling version without a parent reports a failure of its own.
	const int32 ResultIndex = Emitter.Emitter->GetAllAvailableVersions().IndexOfByPredicate([Data](const FNiagaraAssetVersion& Version) { return Version.VersionGuid == Data->Version.VersionGuid; });
	TArray<INiagaraMergeManager::FMergeEmitterResults> Results = Emitter.Emitter->MergeChangesFromParent();
	Emitter.Emitter->PostEditChange();
	const bool bSucceeded = Results.IsValidIndex(ResultIndex) && Results[ResultIndex].MergeResult != INiagaraMergeManager::EMergeEmitterResult::FailedToDiff && Results[ResultIndex].MergeResult != INiagaraMergeManager::EMergeEmitterResult::FailedToMerge;
	if (!bSucceeded && OutReason != nullptr)
	{
		*OutReason = FText::Format(LOCTEXT("MergeFailed", "'{0}' now inherits from '{1}', but merging the parent's changes failed; check the emitter's stack for errors."), FText::FromString(Emitter.Emitter->GetName()), FText::FromString(NewParent.Emitter->GetName()));
	}
	if (OutMergeResults != nullptr)
	{
		*OutMergeResults = MoveTemp(Results);
	}
	return bSucceeded;
}

bool RemoveEmitterParent(const FVersionedNiagaraEmitter& Emitter, FText* OutReason, bool bShouldTransact)
{
	FVersionedNiagaraEmitterData* Data = Emitter.GetEmitterData();
	if (Data == nullptr || Data->GetParent().Emitter == nullptr)
	{
		if (OutReason != nullptr)
		{
			*OutReason = Data == nullptr ? LOCTEXT("RemoveNoEmitterVersion", "The emitter has no such version.") : FText::Format(LOCTEXT("NoParent", "'{0}' does not inherit from another emitter."), FText::FromString(Emitter.Emitter->GetName()));
		}
		return false;
	}
	const FScopedTransaction Transaction(LOCTEXT("RemoveEmitterParent", "Remove Parent Emitter"), bShouldTransact);
	Emitter.Emitter->Modify();
	Data->RemoveParent();
	return true;
}


bool CanEnableEmitterVersioning(const UNiagaraEmitter& Emitter, FText& OutReason)
{
	return VersionAssetOperationsPrivate::CanEnableVersioning(Emitter, Emitter, OutReason);
}

bool EnableEmitterVersioning(UNiagaraEmitter& Emitter, FText* OutReason, bool bShouldTransact)
{
	return VersionAssetOperationsPrivate::EnableVersioning(Emitter, Emitter, OutReason, bShouldTransact);
}

bool CanAddEmitterVersion(const UNiagaraEmitter& Emitter, int32 Major, int32 Minor, const FGuid& VersionId, FText& OutReason)
{
	return VersionAssetOperationsPrivate::CanAddVersion(Emitter, Emitter, Major, Minor, VersionId, OutReason);
}

FGuid AddEmitterVersion(UNiagaraEmitter& Emitter, int32 Major, int32 Minor, const FGuid& VersionId, FText* OutReason, bool bShouldTransact)
{
	return VersionAssetOperationsPrivate::AddVersion(Emitter, Emitter, Major, Minor, VersionId, OutReason, bShouldTransact);
}

bool CanExposeEmitterVersion(const UNiagaraEmitter& Emitter, const FGuid& Version, FText& OutReason)
{
	return VersionAssetOperationsPrivate::CanExposeVersion(Emitter, Emitter, Version, OutReason);
}

bool ExposeEmitterVersion(UNiagaraEmitter& Emitter, const FGuid& Version, FText* OutReason, bool bShouldTransact)
{
	return VersionAssetOperationsPrivate::ExposeVersion(Emitter, Emitter, Version, OutReason, bShouldTransact);
}

bool CanDeleteEmitterVersion(const UNiagaraEmitter& Emitter, const FGuid& Version, FText& OutReason)
{
	return VersionAssetOperationsPrivate::CanDeleteVersion(Emitter, Emitter, Version, OutReason);
}

bool DeleteEmitterVersion(UNiagaraEmitter& Emitter, const FGuid& Version, FText* OutReason, bool bShouldTransact)
{
	return VersionAssetOperationsPrivate::DeleteVersion(Emitter, Emitter, Version, OutReason, bShouldTransact);
}

}

#undef LOCTEXT_NAMESPACE
