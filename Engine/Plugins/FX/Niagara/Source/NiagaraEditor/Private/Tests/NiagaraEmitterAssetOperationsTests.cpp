// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetOperations/NiagaraEmitterAssetOperations.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "Internationalization/Text.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterFactoryNew.h"
#include "NiagaraSpriteRendererProperties.h"
#include "Templates/UniquePtr.h"
#include "Tests/NiagaraEditorTestUtilities.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

BEGIN_DEFINE_SPEC(FNiagaraEmitterAssetOperationsSpec, "Niagara.Editor.AssetOperations.Emitter",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TStrongObjectPtr<UNiagaraEmitter> Parent;
	TStrongObjectPtr<UNiagaraEmitter> Emitter;

	FVersionedNiagaraEmitter Exposed(UNiagaraEmitter* InEmitter) const
	{
		return FVersionedNiagaraEmitter(InEmitter, InEmitter->GetExposedVersion().VersionGuid);
	}
	TUniquePtr<FNiagaraEditorTestUtilities::FScopedTestTransactionBuffer> Transactions;
END_DEFINE_SPEC(FNiagaraEmitterAssetOperationsSpec)

void FNiagaraEmitterAssetOperationsSpec::Define()
{
	using namespace UE::Niagara::AssetOperations;

	BeforeEach([this]()
	{
		UPackage* Package = CreatePackage(*FString::Printf(TEXT("/Temp/NiagaraEmitterParentTest_%s"), *FGuid::NewGuid().ToString()));
		Parent.Reset(NewObject<UNiagaraEmitter>(Package, FName("Parent"), RF_Public | RF_Standalone | RF_Transactional));
		UNiagaraEmitterFactoryNew::InitializeEmitter(Parent.Get(), false);
		Emitter.Reset(NewObject<UNiagaraEmitter>(Package, FName("Emitter"), RF_Public | RF_Standalone | RF_Transactional));
		UNiagaraEmitterFactoryNew::InitializeEmitter(Emitter.Get(), false);
		Transactions = MakeUnique<FNiagaraEditorTestUtilities::FScopedTestTransactionBuffer>();
	});

	AfterEach([this]()
	{
		for (UNiagaraEmitter* Asset : { Parent.Get(), Emitter.Get() })
		{
			Asset->ClearFlags(RF_Public | RF_Standalone);
		}
		Parent.Reset();
		Emitter.Reset();
		Transactions.Reset();
	});

	It("Enables, adds, exposes and deletes versions, each in one undo step", [this]()
	{
		const FGuid First = Emitter->GetExposedVersion().VersionGuid;
		const int32 QueueLength = GEditor->Trans->GetQueueLength();
		TestTrue(TEXT("Versioning is enabled"), EnableEmitterVersioning(*Emitter));
		const FGuid Added = AddEmitterVersion(*Emitter, 1, 1);
		TestTrue(TEXT("1.1 is added"), Added.IsValid() && Emitter->GetAllAvailableVersions().Num() == 2);
		TestEqual(TEXT("Without being exposed"), Emitter->GetExposedVersion().VersionGuid, First);
		TestTrue(TEXT("1.1 is exposed"), ExposeEmitterVersion(*Emitter, Added));
		FText Reason;
		TestFalse(TEXT("1.0 cannot be deleted"), CanDeleteEmitterVersion(*Emitter, First, Reason));
		TestTrue(TEXT("Exposing 1.0 again"), ExposeEmitterVersion(*Emitter, First));
		TestTrue(TEXT("1.1 is deleted"), DeleteEmitterVersion(*Emitter, Added));
		TestEqual(TEXT("Leaving 1.0"), Emitter->GetAllAvailableVersions().Num(), 1);
		TestEqual(TEXT("Each is one undo step"), GEditor->Trans->GetQueueLength(), QueueLength + 5);
		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo restores the deleted version"), Emitter->GetAllAvailableVersions().Num(), 2);
	});

	It("Refuses what the version panel would, saying why and changing nothing", [this]()
	{
		FText Reason;
		TestFalse(TEXT("Adding without versioning"), CanAddEmitterVersion(*Emitter, 1, 1, FGuid(), Reason));
		TestTrue(TEXT("Saying so"), Reason.ToString().Contains(TEXT("does not have versioning")));
		EnableEmitterVersioning(*Emitter, nullptr, false);
		TestFalse(TEXT("Enabling it twice"), CanEnableEmitterVersioning(*Emitter, Reason));
		TestFalse(TEXT("Adding 1.0"), CanAddEmitterVersion(*Emitter, 1, 0, FGuid(), Reason));
		TestFalse(TEXT("Adding major version 0"), CanAddEmitterVersion(*Emitter, 0, 5, FGuid(), Reason));
		TestFalse(TEXT("Adding a negative minor version"), CanAddEmitterVersion(*Emitter, 2, -1, FGuid(), Reason));
		const FGuid Added = AddEmitterVersion(*Emitter, 2, 0, FGuid(), nullptr, false);
		TestFalse(TEXT("Adding a version it has"), CanAddEmitterVersion(*Emitter, 2, 0, FGuid(), Reason));
		TestTrue(TEXT("Saying so"), Reason.ToString().Contains(TEXT("already has version 2.0")));
		TestFalse(TEXT("Exposing an unknown version"), CanExposeEmitterVersion(*Emitter, FGuid::NewGuid(), Reason));
		TestFalse(TEXT("Exposing the exposed one"), CanExposeEmitterVersion(*Emitter, Emitter->GetExposedVersion().VersionGuid, Reason));
		TestFalse(TEXT("Deleting an unknown version"), CanDeleteEmitterVersion(*Emitter, FGuid::NewGuid(), Reason));
		TestTrue(TEXT("Deleting another one is allowed"), CanDeleteEmitterVersion(*Emitter, Added, Reason));

		const int32 QueueLength = GEditor->Trans->GetQueueLength();
		FText AddReason;
		TestFalse(TEXT("A refused add"), AddEmitterVersion(*Emitter, 1, 0, FGuid(), &AddReason).IsValid());
		TestTrue(TEXT("Saying why"), AddReason.ToString().Contains(TEXT("not a version to add")));
		FText DeleteReason;
		TestFalse(TEXT("A refused delete"), DeleteEmitterVersion(*Emitter, Emitter->GetExposedVersion().VersionGuid, &DeleteReason));
		TestTrue(TEXT("Saying why"), DeleteReason.ToString().Contains(TEXT("cannot be deleted")));
		TestEqual(TEXT("Records nothing"), GEditor->Trans->GetQueueLength(), QueueLength);
		TestEqual(TEXT("And changes nothing"), Emitter->GetAllAvailableVersions().Num(), 2);
	});

	It("Adds a version with the id it is given, owning its copied renderers by that id, and refuses an id it has", [this]()
	{
		EnableEmitterVersioning(*Emitter, nullptr, false);
		const FGuid First = Emitter->GetExposedVersion().VersionGuid;
		Emitter->AddRenderer(NewObject<UNiagaraSpriteRendererProperties>(Emitter.Get(), NAME_None, RF_Transactional), First);
		const FGuid Wanted = FGuid::NewGuid();
		TestEqual(TEXT("2.0 takes the given id"), AddEmitterVersion(*Emitter, 2, 0, Wanted, nullptr, false), Wanted);
		const FVersionedNiagaraEmitterData* Added = Emitter->GetEmitterData(Wanted);
		TestTrue(TEXT("Its copied renderer is owned by that id"), Added != nullptr && Added->GetRenderers().Num() == 1 && Added->GetRenderers()[0]->OuterEmitterVersion == Wanted);

		const FGuid Third = FGuid::NewGuid();
		const int32 QueueBeforeThird = GEditor->Trans->GetQueueLength();
		TestEqual(TEXT("3.0 takes its given id"), AddEmitterVersion(*Emitter, 3, 0, Third), Third);
		TestEqual(TEXT("As one undo step"), GEditor->Trans->GetQueueLength(), QueueBeforeThird + 1);
		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestNull(TEXT("Undo removes the version with that id"), Emitter->GetEmitterData(Third));
		TestTrue(TEXT("Redo"), GEditor->RedoTransaction());
		const FVersionedNiagaraEmitterData* Redone = Emitter->GetEmitterData(Third);
		TestTrue(TEXT("Redo restores it with that id, owning its renderer"), Redone != nullptr && Redone->GetRenderers().Num() == 1 && Redone->GetRenderers()[0]->OuterEmitterVersion == Third);

		const int32 QueueLength = GEditor->Trans->GetQueueLength();
		FText Reason;
		TestFalse(TEXT("An id the emitter has is refused"), CanAddEmitterVersion(*Emitter, 4, 0, First, Reason));
		TestTrue(TEXT("Saying so"), Reason.ToString().Contains(TEXT("already has a version with id")));
		TestFalse(TEXT("A refused add"), AddEmitterVersion(*Emitter, 4, 0, Wanted).IsValid());
		TestEqual(TEXT("Records nothing"), GEditor->Trans->GetQueueLength(), QueueLength);
		TestEqual(TEXT("And changes nothing"), Emitter->GetAllAvailableVersions().Num(), 3);
	});

	It("Sets a parent and merges from it, then removes it, each in one undo step", [this]()
	{
		const int32 QueueLength = GEditor->Trans->GetQueueLength();
		TArray<INiagaraMergeManager::FMergeEmitterResults> Results;
		TestTrue(TEXT("The parent is set and merged"), SetEmitterParent(Exposed(Emitter.Get()), Exposed(Parent.Get()), nullptr, nullptr, &Results));
		TestTrue(TEXT("With the merge results"), Results.Num() > 0);
		TestTrue(TEXT("The emitter inherits from the parent"), Emitter->GetLatestEmitterData()->GetParent().Emitter.Get() == Parent.Get());
		TestTrue(TEXT("The parent is removed"), RemoveEmitterParent(Exposed(Emitter.Get())));
		TestNull(TEXT("The emitter no longer inherits"), Emitter->GetLatestEmitterData()->GetParent().Emitter.Get());
		TestEqual(TEXT("Each is one undo step"), GEditor->Trans->GetQueueLength(), QueueLength + 2);
		TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo restores the parent"), Emitter->GetLatestEmitterData()->GetParent().Emitter.Get() == Parent.Get());
	});

	It("Reports success for one version while another version has no parent", [this]()
	{
		Emitter->EnableVersioning();
		const FGuid Unparented = Emitter->GetExposedVersion().VersionGuid;
		const FGuid Second = Emitter->AddNewVersion(2, 0);
		TestTrue(TEXT("Setting the parent of 2.0 succeeds"), SetEmitterParent(FVersionedNiagaraEmitter(Emitter.Get(), Second), Exposed(Parent.Get()), nullptr, nullptr, nullptr, false));
		TestTrue(TEXT("2.0 inherits from the parent"), Emitter->GetEmitterData(Second)->GetParent().Emitter.Get() == Parent.Get());
		TestNull(TEXT("1.0 still has no parent"), Emitter->GetEmitterData(Unparented)->GetParent().Emitter.Get());
	});

	It("Refuses a parent that inherits from the asset an editor copy is saved over", [this]()
	{
		SetEmitterParent(Exposed(Parent.Get()), Exposed(Emitter.Get()), nullptr, nullptr, nullptr, false);
		TStrongObjectPtr<UNiagaraEmitter> Copy(CastChecked<UNiagaraEmitter>(StaticDuplicateObject(Emitter.Get(), GetTransientPackage())));
		FText Reason;
		TestTrue(TEXT("Without the asset the copy is not seen as an ancestor"), CanSetEmitterParent(Exposed(Copy.Get()), Exposed(Parent.Get()), Reason));
		TestFalse(TEXT("With the asset it is"), SetEmitterParent(Exposed(Copy.Get()), Exposed(Parent.Get()), Emitter.Get(), &Reason));
		TestTrue(TEXT("Saying why"), Reason.ToString().Contains(TEXT("cannot inherit from itself")));
		TestNull(TEXT("And changes nothing"), Copy->GetLatestEmitterData()->GetParent().Emitter.Get());
	});

	It("Refuses a parent that is not an asset or inherits from the emitter, changing nothing", [this]()
	{
		SetEmitterParent(Exposed(Emitter.Get()), Exposed(Parent.Get()), nullptr, nullptr, nullptr, false);
		FText Reason;
		TestFalse(TEXT("The emitter as its own parent"), CanSetEmitterParent(Exposed(Emitter.Get()), Exposed(Emitter.Get()), Reason));
		TestFalse(TEXT("A parent that inherits from the emitter"), CanSetEmitterParent(Exposed(Parent.Get()), Exposed(Emitter.Get()), Reason));
		TestTrue(TEXT("Saying so"), Reason.ToString().Contains(TEXT("cannot inherit from itself")));
		Parent->EnableVersioning();
		TestFalse(TEXT("A version the parent does not have"), CanSetEmitterParent(Exposed(Emitter.Get()), FVersionedNiagaraEmitter(Parent.Get(), FGuid::NewGuid()), Reason));

		TStrongObjectPtr<UNiagaraEmitter> NotAsset(NewObject<UNiagaraEmitter>(GetTransientPackage(), NAME_None, RF_Transactional));
		UNiagaraEmitterFactoryNew::InitializeEmitter(NotAsset.Get(), false);
		TestFalse(TEXT("An emitter that is not an asset"), CanSetEmitterParent(Exposed(Emitter.Get()), Exposed(NotAsset.Get()), Reason));
		TestTrue(TEXT("Saying so"), Reason.ToString().Contains(TEXT("not an emitter asset")));

		const int32 QueueLength = GEditor->Trans->GetQueueLength();
		FText SetReason;
		TestFalse(TEXT("A refused set"), SetEmitterParent(Exposed(Parent.Get()), Exposed(Emitter.Get()), nullptr, &SetReason));
		TestTrue(TEXT("Saying why"), SetReason.ToString().Contains(TEXT("cannot inherit from itself")));
		FText RemoveReason;
		TestFalse(TEXT("Removing a parent the emitter does not have"), RemoveEmitterParent(Exposed(Parent.Get()), &RemoveReason));
		TestTrue(TEXT("Saying why"), RemoveReason.ToString().Contains(TEXT("does not inherit")));
		TestEqual(TEXT("Records nothing"), GEditor->Trans->GetQueueLength(), QueueLength);
		TestNull(TEXT("And changes nothing"), Parent->GetLatestEmitterData()->GetParent().Emitter.Get());
	});
}

#endif
