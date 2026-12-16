// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetOperations/NiagaraRendererAssetOperations.h"
#include "AssetOperations/NiagaraSystemAssetOperations.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "HAL/FileManager.h"
#include "Materials/MaterialInterface.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "NiagaraClipboard.h"
#include "NiagaraComponentRendererProperties.h"
#include "NiagaraEditorModule.h"
#include "NiagaraEditorSettings.h"
#include "NiagaraEditorTestUtilities.h"
#include "NiagaraEmitterFactoryNew.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterEditorData.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraMessages.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraStackEditorData.h"
#include "NiagaraSystem.h"
#include "ScopedTransaction.h"
#include "Stateless/NiagaraStatelessEmitter.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"
#include "UObject/PropertyAccessUtil.h"
#include "UObject/SavePackage.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectHash.h"
#include "ViewModels/NiagaraEmitterHandleViewModel.h"
#include "ViewModels/NiagaraSystemViewModel.h"
#include "ViewModels/Stack/INiagaraStackItemGroupAddUtilities.h"
#include "ViewModels/Stack/NiagaraStackEntry.h"
#include "ViewModels/Stack/NiagaraStackGraphUtilities.h"
#include "ViewModels/Stack/NiagaraStackRendererItem.h"
#include "ViewModels/Stack/NiagaraStackRenderersOwner.h"
#include "ViewModels/Stack/NiagaraStackRenderItemGroup.h"
#include "ViewModels/Stack/NiagaraStackViewModel.h"

BEGIN_DEFINE_SPEC(FNiagaraRendererAssetOperationsSpec, "System.Plugins.Niagara.Editor.AssetOperations.RendererReorder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TStrongObjectPtr<UNiagaraEmitter> Standard;
	TStrongObjectPtr<UNiagaraStatelessEmitter> Stateless;
	TStrongObjectPtr<UNiagaraSystem> System;
	TStrongObjectPtr<UTransactor> OriginalTransactor;
	TStrongObjectPtr<UTransBuffer> Transactions;
	TSharedPtr<FNiagaraSystemViewModel> Model;
	FVersionedNiagaraEmitter Versioned;
	TArray<UNiagaraRendererProperties*> OriginalOrder;
	FDelegateHandle StandardObserver;
	FDelegateHandle StatelessObserver;
	int32 Notifications = 0;
	bool bUseStateless = false;

	FNiagaraEmitterHandle& GetEmitterHandle() const
	{
		return System->GetEmitterHandle(bUseStateless ? 1 : 0);
	}
	UObject* Owner() const
	{
		return bUseStateless ? static_cast<UObject*>(Stateless.Get()) : Standard.Get();
	}
	const TArray<UNiagaraRendererProperties*>& Renderers() const
	{
		return bUseStateless ? Stateless->GetRenderers() : Versioned.GetEmitterData()->GetRenderers();
	}
	bool Move(UNiagaraRendererProperties* Renderer, int32 Index, bool bShouldTransact = true)
	{
		return UE::Niagara::AssetOperations::MoveRenderer(GetEmitterHandle(), Renderer, Index, bShouldTransact);
	}
	bool CanMove(UNiagaraRendererProperties* Renderer, int32 Index)
	{
		return UE::Niagara::AssetOperations::CanMoveRenderer(GetEmitterHandle(), Renderer, Index);
	}
	void AddRenderer()
	{
		UNiagaraRendererProperties* Renderer = NewObject<UNiagaraSpriteRendererProperties>(Owner(), NAME_None, RF_Transactional);
		if (bUseStateless)
		{
			Stateless->AddRenderer(Renderer, FGuid());
		}
		else
		{
			Standard->AddRenderer(Renderer, Versioned.Version);
		}
	}
	void Observe()
	{
		Notifications = 0;
		if (bUseStateless)
		{
			StatelessObserver = Stateless->OnRenderersChanged().AddLambda([this]() { ++Notifications; });
		}
		else
		{
			StandardObserver = Standard->OnRenderersChanged().AddLambda([this]() { ++Notifications; });
		}
	}
	UNiagaraStackEditorData* HandleStackEditorData() const
	{
		const FVersionedNiagaraEmitter Instance = GetEmitterHandle().GetInstance();
		const FVersionedNiagaraEmitterData* EmitterData = Instance.Emitter != nullptr ? Instance.GetEmitterData() : nullptr;
		UNiagaraEmitterEditorData* EditorData = EmitterData != nullptr ? Cast<UNiagaraEmitterEditorData>(EmitterData->GetEditorData()) : nullptr;
		return EditorData != nullptr ? &EditorData->GetStackEditorData() : nullptr;
	}
	void CreateView(bool bProcessingOnly = false, bool bInherit = false);
	UNiagaraStackRenderItemGroup* RendererGroup();
	TArray<UNiagaraStackRendererItem*> RendererItems();
END_DEFINE_SPEC(FNiagaraRendererAssetOperationsSpec)

void FNiagaraRendererAssetOperationsSpec::CreateView(bool bProcessingOnly, bool bInherit)
{
	using namespace UE::Niagara::AssetOperations;
	Standard->OnRenderersChanged().Remove(StandardObserver);
	Stateless->OnRenderersChanged().Remove(StatelessObserver);
	if (bInherit)
	{
		Standard->bIsInheritable = true;
		System->KillAllActiveCompilations();
		System.Reset(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Standard.Get()));
		Standard.Reset(System->GetEmitterHandle(0).GetInstance().Emitter);
		Versioned = System->GetEmitterHandle(0).GetInstance();
	}
	FNiagaraSystemViewModelOptions Options;
	Options.bCanAutoCompile = false;
	Options.bCanSimulate = false;
	Options.bCompileForEdit = false;
	Options.bIsForDataProcessingOnly = bProcessingOnly;
	Model = MakeShared<FNiagaraSystemViewModel>();
	Model->Initialize(*System, Options);
	OriginalOrder = Renderers();
	Transactions->Reset(NSLOCTEXT("RendererReorderTests", "Ready", "Renderer fixture ready"));
	Observe();
}

UNiagaraStackRenderItemGroup* FNiagaraRendererAssetOperationsSpec::RendererGroup()
{
	const int32 HandleIndex = bUseStateless ? 1 : 0;
	UNiagaraStackEntry* Root = Model->GetEmitterHandleViewModels()[HandleIndex]->GetEmitterStackViewModel()->GetRootEntry();
	TArray<UNiagaraStackRenderItemGroup*> Groups;
	Root->GetUnfilteredChildrenOfType(Groups, true);
	return Groups.Num() == 1 ? Groups[0] : nullptr;
}

TArray<UNiagaraStackRendererItem*> FNiagaraRendererAssetOperationsSpec::RendererItems()
{
	TArray<UNiagaraStackRendererItem*> Items;
	if (UNiagaraStackRenderItemGroup* Group = RendererGroup())
	{
		Group->GetUnfilteredChildrenOfType(Items, false);
	}
	return Items;
}

void FNiagaraRendererAssetOperationsSpec::Define()
{
	using namespace UE::Niagara::AssetOperations;

	BeforeEach([this]()
	{
		OriginalTransactor.Reset(GEditor->Trans.Get());
		Transactions.Reset(CastChecked<UTransBuffer>(GEditor->CreateTrans()));
		GEditor->Trans = Transactions.Get();
		Standard.Reset(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
		Standard->bIsInheritable = false;
		System.Reset(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Standard.Get()));
		Standard.Reset(System->GetEmitterHandle(0).GetInstance().Emitter);
		Versioned = System->GetEmitterHandle(0).GetInstance();
		AddStatelessEmitter(*System, TEXT("ReorderTest"), false);
		Stateless.Reset(System->GetEmitterHandle(1).GetStatelessEmitter());
		const TArray<UNiagaraRendererProperties*> DefaultRenderers = Stateless->GetRenderers();
		for (UNiagaraRendererProperties* Renderer : DefaultRenderers)
		{
			Stateless->RemoveRenderer(Renderer, FGuid());
		}
		Transactions->Reset(NSLOCTEXT("RendererReorderTests", "SystemReady", "Renderer system ready"));
	});

	AfterEach([this]()
	{
		Standard->OnRenderersChanged().Remove(StandardObserver);
		Stateless->OnRenderersChanged().Remove(StatelessObserver);
		StandardObserver.Reset();
		StatelessObserver.Reset();
		if (Model)
		{
			Model->GetSystem().KillAllActiveCompilations();
			Model->Cleanup();
			Model.Reset();
		}
		if (System)
		{
			System->KillAllActiveCompilations();
		}
		System.Reset();
		Standard.Reset();
		Stateless.Reset();
		OriginalOrder.Empty();
		Versioned = FVersionedNiagaraEmitter();
		GEditor->Trans = OriginalTransactor.Get();
		Transactions.Reset();
		OriginalTransactor.Reset();
	});

	for (bool bStateless : {false, true})
	{
		Describe(bStateless ? TEXT("Stateless") : TEXT("Standard"), [this, bStateless]()
		{
			BeforeEach([this, bStateless]()
			{
				bUseStateless = bStateless;
				for (int32 Index = 0; Index < 3; ++Index)
				{
					AddRenderer();
				}
				OriginalOrder = Renderers();
				Observe();
			});

			It("Native final-index moves without views preserve identity and undo", [this]()
			{
				const FGuid HandleId = GetEmitterHandle().GetId();
				System->GetEmitterHandles().Reserve(System->GetEmitterHandles().Max() + 1);
				TestEqual(TEXT("System handle survives array relocation"), GetEmitterHandle().GetId(), HandleId);
				TestFalse(TEXT("Native fixture has no view model"), Model.IsValid());
				TestTrue(TEXT("Move middle to end"), Move(OriginalOrder[1], 2));
				TestEqual(TEXT("Final index is not an insertion offset"), Renderers(),
					TArray<UNiagaraRendererProperties*>({OriginalOrder[0], OriginalOrder[2], OriginalOrder[1]}));
				TestEqual(TEXT("One move event"), Notifications, 1);
				TestEqual(TEXT("One undo entry"), Transactions->GetQueueLength(), 1);
				TestTrue(TEXT("Undo succeeds"), GEditor->UndoTransaction());
				TestEqual(TEXT("Undo restores exact order"), Renderers(), OriginalOrder);
				TestTrue(TEXT("Redo succeeds"), GEditor->RedoTransaction());
				TestEqual(TEXT("Redo restores final position"), Renderers()[2], OriginalOrder[1]);
				TestTrue(TEXT("Move back to first"), Move(OriginalOrder[1], 0));
				TestEqual(TEXT("Backward move retains remaining order"), Renderers(),
					TArray<UNiagaraRendererProperties*>({OriginalOrder[1], OriginalOrder[0], OriginalOrder[2]}));
			});

			It("Queries and rejected moves have no edit effects", [this]()
			{
				UNiagaraRendererProperties* NonMember = NewObject<UNiagaraSpriteRendererProperties>(Owner());
				UNiagaraRendererProperties* WrongOwner = NewObject<UNiagaraSpriteRendererProperties>();
				const FGuid ChangeId = Standard->GetChangeId();
				const bool bDirty = Owner()->GetOutermost()->IsDirty();
				TestTrue(TEXT("Valid query"), CanMove(OriginalOrder[1], 0));
				GetEmitterHandle().ClearEmitter();
				GetEmitterHandle().SetStatelessEmitter(nullptr);
				TestFalse(TEXT("Missing owner query rejected"), CanMoveRenderer(GetEmitterHandle(), OriginalOrder[1], 0));
				TestFalse(TEXT("Missing owner move rejected"), MoveRenderer(GetEmitterHandle(), OriginalOrder[1], 0));
				if (bUseStateless)
				{
					GetEmitterHandle().SetStatelessEmitter(Stateless.Get());
				}
				else
				{
					GetEmitterHandle().SetInstance(Versioned);
				}
				for (int32 Index : TArray<int32>({INDEX_NONE, 3, 1}))
				{
					TestFalse(FString::Printf(TEXT("Index %d ineligible"), Index), CanMove(OriginalOrder[1], Index));
					TestFalse(FString::Printf(TEXT("Index %d unchanged"), Index), Move(OriginalOrder[1], Index));
				}
				for (UNiagaraRendererProperties* Invalid : TArray<UNiagaraRendererProperties*>({nullptr, NonMember, WrongOwner}))
				{
					TestFalse(TEXT("Nonmember query rejected"), CanMove(Invalid, 0));
					TestFalse(TEXT("Nonmember move rejected"), Move(Invalid, 0));
				}
				TestEqual(TEXT("Order unchanged"), Renderers(), OriginalOrder);
				TestEqual(TEXT("No notification"), Notifications, 0);
				TestEqual(TEXT("No undo entry"), Transactions->GetQueueLength(), 0);
				TestEqual(TEXT("Change ID unchanged"), Standard->GetChangeId(), ChangeId);
				TestEqual(TEXT("Dirty state unchanged"), Owner()->GetOutermost()->IsDirty(), bDirty);
			});

			It("Suppressed transactions retain effects and compose into one undo", [this]()
			{
				{
					FScopedTransaction Outer(NSLOCTEXT("RendererReorderTests", "Batch", "Reorder renderers together"));
					TestTrue(TEXT("First composed move"), Move(OriginalOrder[0], 2, false));
					TestTrue(TEXT("Second composed move"), Move(OriginalOrder[1], 1, false));
				}
				TestEqual(TEXT("Each move notifies"), Notifications, 2);
				TestEqual(TEXT("One composed undo"), Transactions->GetQueueLength(), 1);
				TestTrue(TEXT("Undo composed moves"), GEditor->UndoTransaction());
				TestEqual(TEXT("Modify retained for both moves"), Renderers(), OriginalOrder);
				Transactions->Reset(NSLOCTEXT("RendererReorderTests", "Reset", "Reset renderer undo"));
				Notifications = 0;
				TestTrue(TEXT("No outer transaction required"), Move(OriginalOrder[0], 2, false));
				TestEqual(TEXT("Suppression creates no undo entry"), Transactions->GetQueueLength(), 0);
				TestEqual(TEXT("Suppression still notifies"), Notifications, 1);
			});

			It("Copies are owned by the emitter at the index with a new identity, and undo", [this]()
			{
				UNiagaraRendererProperties* Source = OriginalOrder[1];
				UNiagaraRendererProperties* Copy = AddRendererCopy(GetEmitterHandle(), *Source, 0);
				if (!TestNotNull(TEXT("The copy is added"), Copy))
				{
					return;
				}
				TestTrue(TEXT("The copy is a distinct object"), Copy != Source);
				TestEqual(TEXT("The emitter owns the copy"), Copy->GetOuter(), Owner());
				TestNotEqual(TEXT("The copy has a new merge id"), Copy->GetMergeId(), Source->GetMergeId());
				TestEqual(TEXT("The copy is placed at the index"), Renderers(), TArray<UNiagaraRendererProperties*>({Copy, OriginalOrder[0], OriginalOrder[1], OriginalOrder[2]}));
				TestEqual(TEXT("The copy is one undo entry"), Transactions->GetQueueLength(), 1);
				TestTrue(TEXT("The copy is titled by the operation"), Transactions->GetUndoContext().Title.ToString().Contains(TEXT("Copy renderer")));
				TestTrue(TEXT("Undo succeeds"), GEditor->UndoTransaction());
				TestEqual(TEXT("Undo restores the original renderers"), Renderers(), OriginalOrder);
				TestTrue(TEXT("Redo succeeds"), GEditor->RedoTransaction());
				TestEqual(TEXT("Redo restores the copy"), Renderers()[0], Copy);

				UNiagaraRendererProperties* Detached = NewObject<UNiagaraSpriteRendererProperties>(GetTransientPackage());
				UNiagaraRendererProperties* DetachedCopy = AddRendererCopy(GetEmitterHandle(), *Detached);
				TestTrue(TEXT("A renderer outside any emitter is copied to the end"), DetachedCopy != nullptr && Renderers().Last() == DetachedCopy && DetachedCopy->GetOuter() == Owner());
			});

			It("Copies and pastes carry the stack note and display name, and undo removes them", [this]()
			{
				UNiagaraStackEditorData* StackEditorData = HandleStackEditorData();
				if (!TestNotNull(TEXT("The handle has stack editor data"), StackEditorData))
				{
					return;
				}
				FNiagaraStackNoteData Note;
				Note.MessageHeader = INVTEXT("Header");
				Note.Message = INVTEXT("Note");
				const FText DisplayName = INVTEXT("Named renderer");
				UNiagaraRendererProperties* Source = OriginalOrder[1];
				const FString SourceKey = FNiagaraStackGraphUtilities::StackKeys::GenerateStackRendererEditorDataKey(*Source);
				StackEditorData->AddOrReplaceStackNote(SourceKey, Note);
				StackEditorData->SetStackEntryDisplayName(SourceKey, DisplayName);
				Transactions->Reset(NSLOCTEXT("RendererReorderTests", "NotesReady", "Renderer notes ready"));

				UNiagaraRendererProperties* Copy = AddRendererCopy(GetEmitterHandle(), *Source);
				if (!TestNotNull(TEXT("The copy is added"), Copy))
				{
					return;
				}
				const FString CopyKey = FNiagaraStackGraphUtilities::StackKeys::GenerateStackRendererEditorDataKey(*Copy);
				TestTrue(TEXT("The copy takes the source's note"), StackEditorData->GetStackNote(CopyKey) == TOptional<FNiagaraStackNoteData>(Note));
				const FText* CopyName = StackEditorData->GetStackEntryDisplayName(CopyKey);
				TestTrue(TEXT("The copy takes the source's display name"), CopyName != nullptr && CopyName->EqualTo(DisplayName));
				TestTrue(TEXT("Undo succeeds"), GEditor->UndoTransaction());
				TestFalse(TEXT("Undo removes the copy's note"), StackEditorData->GetStackNote(CopyKey).IsSet());
				TestNull(TEXT("Undo removes the copy's display name"), StackEditorData->GetStackEntryDisplayName(CopyKey));

				FNiagaraStackNoteData PastedNote;
				PastedNote.Message = INVTEXT("Pasted note");
				const UNiagaraClipboardRenderer* Clipboard = UNiagaraClipboardRenderer::CreateRenderer(GetTransientPackage(), Source, PastedNote, INVTEXT("Pasted renderer"));
				UNiagaraRendererProperties* Pasted = PasteRenderer(GetEmitterHandle(), *Clipboard);
				if (!TestNotNull(TEXT("The paste adds a renderer"), Pasted))
				{
					return;
				}
				const FString PastedKey = FNiagaraStackGraphUtilities::StackKeys::GenerateStackRendererEditorDataKey(*Pasted);
				TestTrue(TEXT("The paste is appended"), Renderers().Last() == Pasted && Pasted->GetOuter() == Owner());
				TestTrue(TEXT("The paste takes the clipboard's note"), StackEditorData->GetStackNote(PastedKey) == TOptional<FNiagaraStackNoteData>(PastedNote));
				const FText* PastedName = StackEditorData->GetStackEntryDisplayName(PastedKey);
				TestTrue(TEXT("The paste takes the clipboard's display name"), PastedName != nullptr && PastedName->EqualTo(INVTEXT("Pasted renderer")));
				TestTrue(TEXT("The paste is titled by the operation"), Transactions->GetUndoContext().Title.ToString().Contains(TEXT("Paste renderer")));
			});

			It("Copies refuse unsupported classes and indices outside the list with no edit effects", [this]()
			{
				UNiagaraRendererProperties* Source = OriginalOrder[0];
				for (int32 Index : TArray<int32>({-2, 4}))
				{
					TestNull(FString::Printf(TEXT("Index %d is refused"), Index), AddRendererCopy(GetEmitterHandle(), *Source, Index));
				}
				TestEqual(TEXT("Renderers unchanged"), Renderers(), OriginalOrder);
				TestEqual(TEXT("No notification"), Notifications, 0);
				TestEqual(TEXT("No undo entry"), Transactions->GetQueueLength(), 0);

				UNiagaraRendererProperties* Component = NewObject<UNiagaraComponentRendererProperties>(GetTransientPackage());
				TestEqual(TEXT("Only a standard emitter takes a class stateless emitters cannot run"), AddRendererCopy(GetEmitterHandle(), *Component) != nullptr, !bUseStateless);
				TestEqual(TEXT("Only an accepted copy leaves an undo entry"), Transactions->GetQueueLength(), bUseStateless ? 0 : 1);
			});

			It("Copies without their own transaction compose into the caller's", [this]()
			{
				{
					FScopedTransaction Outer(NSLOCTEXT("RendererReorderTests", "CopyBatch", "Copy renderers together"));
					TestNotNull(TEXT("First composed copy"), AddRendererCopy(GetEmitterHandle(), *OriginalOrder[0], INDEX_NONE, false));
					TestNotNull(TEXT("Second composed copy"), AddRendererCopy(GetEmitterHandle(), *OriginalOrder[1], 1, false));
				}
				TestEqual(TEXT("Both copies land"), Renderers().Num(), 5);
				TestEqual(TEXT("One composed undo"), Transactions->GetQueueLength(), 1);
				TestTrue(TEXT("Undo composed copies"), GEditor->UndoTransaction());
				TestEqual(TEXT("Undo removes both copies"), Renderers(), OriginalOrder);
			});

			It("Copies placed by options take the given index and merge id, and undo", [this]()
			{
				FAddRendererCopyOptions Options;
				Options.Index = 1;
				Options.MergeId = FGuid::NewGuid();
				UNiagaraRendererProperties* Copy = AddRendererCopy(GetEmitterHandle(), *OriginalOrder[2], Options);
				if (!TestNotNull(TEXT("The copy is added"), Copy))
				{
					return;
				}
				TestEqual(TEXT("The copy takes the given merge id"), Copy->GetMergeId(), Options.MergeId);
				TestEqual(TEXT("The copy is placed at the given index"), Renderers(), TArray<UNiagaraRendererProperties*>({OriginalOrder[0], Copy, OriginalOrder[1], OriginalOrder[2]}));
				TestEqual(TEXT("The copy is one undo entry"), Transactions->GetQueueLength(), 1);
				TestTrue(TEXT("Undo succeeds"), GEditor->UndoTransaction());
				TestEqual(TEXT("Undo restores the original renderers"), Renderers(), OriginalOrder);
			});

			It("Copies placed by options refuse a merge id another renderer holds with no edit effects", [this]()
			{
				FAddRendererCopyOptions Options;
				Options.MergeId = OriginalOrder[0]->GetMergeId();
				TestNull(TEXT("A held merge id is refused"), AddRendererCopy(GetEmitterHandle(), *OriginalOrder[1], Options));
				TestEqual(TEXT("Renderers unchanged"), Renderers(), OriginalOrder);
				TestEqual(TEXT("No notification"), Notifications, 0);
				TestEqual(TEXT("No undo entry"), Transactions->GetQueueLength(), 0);
			});

			It("Copies placed by options refuse a merge id a graph node of the emitter holds with no edit effects", [this]()
			{
				const FVersionedNiagaraEmitterData* EmitterData = bUseStateless ? nullptr : GetEmitterHandle().GetEmitterData();
				const UNiagaraScriptSource* Source = EmitterData != nullptr ? Cast<UNiagaraScriptSource>(EmitterData->GraphSource) : nullptr;
				if (bUseStateless)
				{
					return;
				}
				if (Source == nullptr || Source->NodeGraph == nullptr || Source->NodeGraph->Nodes.IsEmpty())
				{
					AddError(TEXT("The emitter has no graph nodes"));
					return;
				}
				FAddRendererCopyOptions Options;
				Options.MergeId = Source->NodeGraph->Nodes[0]->NodeGuid;
				TestNull(TEXT("A graph node's id is refused"), AddRendererCopy(GetEmitterHandle(), *OriginalOrder[1], Options));
				TestEqual(TEXT("Renderers unchanged"), Renderers(), OriginalOrder);
				TestEqual(TEXT("No notification"), Notifications, 0);
				TestEqual(TEXT("No undo entry"), Transactions->GetQueueLength(), 0);
			});

			It("Stack owners resolve reinitialized handle view models and reject reset or expired views", [this]()
			{
				CreateView(true);
				const int32 HandleIndex = bUseStateless ? 1 : 0;
				TSharedPtr<FNiagaraEmitterHandleViewModel> HandleViewModel = MakeShared<FNiagaraEmitterHandleViewModel>(true);
				HandleViewModel->Initialize(Model.ToSharedRef(), HandleIndex, nullptr);
				TSharedRef<INiagaraStackRenderersOwner> StackOwner = bUseStateless
					? FNiagaraStackRenderersOwnerStateless::CreateShared(HandleViewModel.ToSharedRef())
					: FNiagaraStackRenderersOwnerStandard::CreateShared(HandleViewModel.ToSharedRef());
				UNiagaraRendererProperties* Original = OriginalOrder[0];
				HandleViewModel->Reset();
				TestFalse(TEXT("Reset handle view is invalid"), StackOwner->IsValid());
				TestFalse(TEXT("Reset view cannot move old renderer"), StackOwner->CanMoveRenderer(Original, 1));
				StackOwner->MoveRenderer(Original, 1);
				TestEqual(TEXT("Reset view leaves original order unchanged"), Renderers(), OriginalOrder);
				TestEqual(TEXT("Rejected operations have no undo"), Transactions->GetQueueLength(), 0);

				TStrongObjectPtr<UNiagaraSystem> OtherSystem(DuplicateObject<UNiagaraSystem>(System.Get(), GetTransientPackage()));
				FNiagaraSystemViewModelOptions Options;
				Options.bCanAutoCompile = false;
				Options.bCanSimulate = false;
				Options.bCompileForEdit = false;
				Options.bIsForDataProcessingOnly = true;
				TSharedRef<FNiagaraSystemViewModel> OtherModel = MakeShared<FNiagaraSystemViewModel>();
				OtherModel->Initialize(*OtherSystem, Options);
				HandleViewModel->Initialize(OtherModel, HandleIndex, nullptr);
				TArray<UNiagaraRendererProperties*> CurrentRenderers;
				StackOwner->GetRenderers(CurrentRenderers);
				TestTrue(TEXT("Reinitialized owner is valid"), StackOwner->IsValid());
				TestFalse(TEXT("Old renderer rejected after reinitialization"), StackOwner->CanMoveRenderer(Original, 1));
				if (TestEqual(TEXT("Owner resolves replacement system collection"), CurrentRenderers.Num(), 3))
				{
					UNiagaraRendererProperties* Target = CurrentRenderers[0];
					StackOwner->MoveRenderer(Target, 1);
					CurrentRenderers.Reset();
					StackOwner->GetRenderers(CurrentRenderers);
					TestEqual(TEXT("Reorder targets replacement system"), CurrentRenderers[1], Target);
				}
				TestEqual(TEXT("Original system order unchanged"), Renderers(), OriginalOrder);
				HandleViewModel->Reset();
				HandleViewModel.Reset();
				TestFalse(TEXT("Expired view invalidates owner"), StackOwner->IsValid());
				TestFalse(TEXT("Expired view rejects reorder"), StackOwner->CanMoveRenderer(Original, 1));
				OtherModel->Cleanup();
				OtherSystem->KillAllActiveCompilations();
			});

			It("Stack commands and direct edits share view refresh and drag positioning", [this]()
			{
				CreateView();
				TArray<UNiagaraStackRendererItem*> Items = RendererItems();
				if (!TestEqual(TEXT("Three renderer entries"), Items.Num(), 3))
				{
					return;
				}
				TestFalse(TEXT("First cannot move up"), Items[0]->CanMoveRendererUp());
				TestFalse(TEXT("Last cannot move down"), Items[2]->CanMoveRendererDown());
				Items[1]->MoveRendererDown();
				TestEqual(TEXT("UI move has one native event"), Notifications, 1);
				TestEqual(TEXT("UI keeps its undo label"), Transactions->GetUndoContext().Title.ToString(), FString(TEXT("Move renderer down")));
				TestEqual(TEXT("Stack follows UI move"), RendererItems()[2]->GetRendererProperties(), OriginalOrder[1]);
				TestTrue(TEXT("Direct edit with a view"), Move(OriginalOrder[1], 0));
				Items = RendererItems();
				TestEqual(TEXT("Stack follows direct move"), Items[0]->GetRendererProperties(), OriginalOrder[1]);
				TestEqual(TEXT("Direct call has no duplicate event"), Notifications, 2);
				const TSharedRef<FNiagaraStackEntryDragDropOp> Drag = MakeShared<FNiagaraStackEntryDragDropOp>(
					TArray<UNiagaraStackEntry*>({Items[0]}));
				const UNiagaraStackEntry::FDropRequest Request(Drag, EItemDropZone::BelowItem,
					UNiagaraStackEntry::EDragOptions::None, UNiagaraStackEntry::EDropOptions::None);
				const TOptional<UNiagaraStackEntry::FDropRequestResponse> Result = Items[2]->Drop(Request);
				TestTrue(TEXT("Drag to end accepted"), Result.IsSet() && Result->DropZone.IsSet());
				TestEqual(TEXT("Drag converts insertion offset to final index"), Renderers()[2], OriginalOrder[1]);
				TestEqual(TEXT("Drag emits once"), Notifications, 3);
				Model->Cleanup();
				Model.Reset();
				TestTrue(TEXT("Native edit after view cleanup"), Move(OriginalOrder[1], 0));
				TestEqual(TEXT("Closed view does not interfere"), Renderers()[0], OriginalOrder[1]);
			});

			It("The stack add menu offers the addable classes and adds and deletes through the shared operations", [this]()
			{
				CreateView();
				UNiagaraStackRenderItemGroup* Group = RendererGroup();
				if (!TestNotNull(TEXT("The emitter has a renderer group"), Group))
				{
					return;
				}
				TArray<TSharedRef<INiagaraStackItemGroupAddAction>> Actions;
				Group->GetAddUtilities()->GenerateAddActions(Actions);
				TArray<FString> ExpectedNames;
				const TArray<UClass*> AddableClasses = GetAddableRendererClasses(GetEmitterHandle());
				for (const FNiagaraRendererCreationInfo& CreationInfo : FNiagaraEditorModule::Get().GetRendererCreationInfos())
				{
					if (AddableClasses.Contains(FSoftClassPath(CreationInfo.RendererClassPath.ToString()).ResolveClass()))
					{
						ExpectedNames.Add(CreationInfo.DisplayName.ToString());
					}
				}
				TArray<FString> OfferedNames;
				for (const TSharedRef<INiagaraStackItemGroupAddAction>& Action : Actions)
				{
					OfferedNames.Add(Action->GetDisplayName().ToString());
				}
				ExpectedNames.Sort();
				OfferedNames.Sort();
				TestEqual(TEXT("The add menu offers exactly the addable registrations"), OfferedNames, ExpectedNames);
				const FText SpriteName = UNiagaraSpriteRendererProperties::StaticClass()->GetDisplayNameText();
				const TSharedRef<INiagaraStackItemGroupAddAction>* SpriteAction = Actions.FindByPredicate([&SpriteName](const TSharedRef<INiagaraStackItemGroupAddAction>& Action) { return Action->GetDisplayName().EqualTo(SpriteName); });
				if (!TestNotNull(TEXT("The add menu offers sprites"), SpriteAction))
				{
					return;
				}
				const int32 UndoBefore = Transactions->GetQueueLength();
				Group->GetAddUtilities()->ExecuteAddAction(*SpriteAction, INDEX_NONE);
				const UNiagaraSpriteRendererProperties* Added = Renderers().Num() == 4 ? Cast<UNiagaraSpriteRendererProperties>(Renderers()[3]) : nullptr;
				if (!TestNotNull(TEXT("The menu appends a sprite"), Added))
				{
					return;
				}
				TestEqual(TEXT("The menu's sprite has the editor's default material"), Added->Material.Get(), Cast<UMaterialInterface>(GetDefault<UNiagaraEditorSettings>()->DefaultSpriteRendererMaterial.TryLoad()));
				TestEqual(TEXT("The menu add is one undo entry"), Transactions->GetQueueLength(), UndoBefore + 1);
				TestTrue(TEXT("The menu add is titled by the operation"), Transactions->GetUndoContext().Title.ToString().Contains(TEXT("Add new renderer")));

				UNiagaraStackRendererItem* AddedItem = RendererItems().Num() == 4 ? RendererItems()[3] : nullptr;
				if (!TestNotNull(TEXT("The stack shows the added renderer"), AddedItem))
				{
					return;
				}
				{
					const FScopedTransaction Transaction(AddedItem->GetDeleteTransactionText());
					AddedItem->Delete();
				}
				TestEqual(TEXT("Deleting in the stack removes it"), Renderers(), OriginalOrder);
				TestTrue(TEXT("The delete can be undone"), GEditor->UndoTransaction());
				TArray<UNiagaraRendererProperties*> ExpectedAfterUndo = OriginalOrder;
				ExpectedAfterUndo.Add(const_cast<UNiagaraSpriteRendererProperties*>(Added));
				TestEqual(TEXT("Undo restores it at the end"), Renderers(), ExpectedAfterUndo);
			});

			It("Unrelated views do not refresh and removed entries cannot move", [this]()
			{
				CreateView();
				TStrongObjectPtr<UNiagaraEmitter> OtherEmitter(FNiagaraEditorTestUtilities::CreateEmptyTestEmitter());
				TStrongObjectPtr<UNiagaraSystem> OtherSystem(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(OtherEmitter.Get()));
				FNiagaraSystemViewModelOptions Options;
				Options.bCanAutoCompile = false;
				Options.bCanSimulate = false;
				Options.bCompileForEdit = false;
				TSharedRef<FNiagaraSystemViewModel> OtherModel = MakeShared<FNiagaraSystemViewModel>();
				OtherModel->Initialize(*OtherSystem, Options);
				UNiagaraStackEntry* OtherRoot = OtherModel->GetEmitterHandleViewModels()[0]->GetEmitterStackViewModel()->GetRootEntry();
				int32 OtherRefreshes = 0;
				const FDelegateHandle Observer = OtherRoot->OnStructureChanged().AddLambda([&OtherRefreshes](ENiagaraStructureChangedFlags) { ++OtherRefreshes; });
				ON_SCOPE_EXIT
				{
					OtherRoot->OnStructureChanged().Remove(Observer);
					OtherSystem->KillAllActiveCompilations();
					OtherModel->Cleanup();
				};
				TestTrue(TEXT("Move observed asset"), Move(OriginalOrder[0], 2));
				TestEqual(TEXT("Unrelated stack has no structural notification"), OtherRefreshes, 0);
				TStrongObjectPtr<UNiagaraStackRendererItem> RemovedItem(RendererItems()[0]);
				UNiagaraRendererProperties* RemovedRenderer = RemovedItem->GetRendererProperties();
				if (bUseStateless)
				{
					Stateless->RemoveRenderer(RemovedRenderer, FGuid());
				}
				else
				{
					Standard->RemoveRenderer(RemovedRenderer, Versioned.Version);
				}
				TestFalse(TEXT("Removed entry cannot move up"), RemovedItem->CanMoveRendererUp());
				TestFalse(TEXT("Removed entry cannot move down"), RemovedItem->CanMoveRendererDown());
				const int32 EventsBefore = Notifications;
				const int32 UndoBefore = Transactions->GetQueueLength();
				RemovedItem->MoveRendererDown();
				TestEqual(TEXT("Stale command has no event"), Notifications, EventsBefore);
				TestEqual(TEXT("Stale command has no undo"), Transactions->GetQueueLength(), UndoBefore);
			});
		});
	}

	It("Handle mode selects the active renderer collection when both backing objects remain", [this]()
	{
		bUseStateless = false;
		AddRenderer();
		AddRenderer();
		UNiagaraRendererProperties* StandardRenderer = Renderers()[0];
		GetEmitterHandle().SetEmitterMode(*System, ENiagaraEmitterMode::Stateless);
		UNiagaraStatelessEmitter* ActiveStateless = GetEmitterHandle().GetStatelessEmitter();
		UNiagaraRendererProperties* StatelessRenderer = NewObject<UNiagaraSpriteRendererProperties>(ActiveStateless, NAME_None, RF_Transactional);
		ActiveStateless->AddRenderer(StatelessRenderer, FGuid());
		ActiveStateless->AddRenderer(NewObject<UNiagaraSpriteRendererProperties>(ActiveStateless, NAME_None, RF_Transactional), FGuid());
		TestTrue(TEXT("Standard backing retained in stateless mode"), GetEmitterHandle().GetInstance().Emitter == Standard.Get());
		TestFalse(TEXT("Inactive standard move rejected"), MoveRenderer(GetEmitterHandle(), StandardRenderer, 1));
		TestTrue(TEXT("Active stateless move accepted"), MoveRenderer(GetEmitterHandle(), StatelessRenderer, 1));
		TestFalse(TEXT("Stateless renderer has no base"), HasBaseRenderer(GetEmitterHandle(), StatelessRenderer));
		GetEmitterHandle().SetEmitterMode(*System, ENiagaraEmitterMode::Standard);
		TestEqual(TEXT("Stateless backing retained in standard mode"), GetEmitterHandle().GetStatelessEmitter(), ActiveStateless);
		TestFalse(TEXT("Inactive stateless move rejected"), MoveRenderer(GetEmitterHandle(), StatelessRenderer, 0));
		TestTrue(TEXT("Active standard move accepted"), MoveRenderer(GetEmitterHandle(), StandardRenderer, 1));
	});

	It("Standard version resolution rejects unknown versions and isolates selected data", [this]()
	{
		bUseStateless = false;
		AddRenderer();
		AddRenderer();
		GetEmitterHandle().SetInstanceVersion(FGuid::NewGuid());
		TestTrue(TEXT("Unversioned emitter resolves its sole data for an explicit GUID"),
			MoveRenderer(GetEmitterHandle(), Versioned.GetEmitterData()->GetRenderers()[0], 1));
		GetEmitterHandle().SetInstanceVersion(Versioned.Version);
		Standard->EnableVersioning();
		const FGuid OriginalVersion = Standard->GetExposedVersion().VersionGuid;
		const TArray<UNiagaraRendererProperties*> First = Standard->GetEmitterData(OriginalVersion)->GetRenderers();
		const FGuid OtherVersion = Standard->AddNewVersion(1, 1);
		const TArray<UNiagaraRendererProperties*> Other = Standard->GetEmitterData(OtherVersion)->GetRenderers();
		Observe();
		GetEmitterHandle().ClearEmitter();
		TestFalse(TEXT("Missing owner rejected"), MoveRenderer(GetEmitterHandle(), First[0], 1));
		GetEmitterHandle().SetInstance(Versioned);
		GetEmitterHandle().SetInstanceVersion(FGuid::NewGuid());
		TestFalse(TEXT("Unknown version rejected"), MoveRenderer(GetEmitterHandle(), First[0], 1));
		TestFalse(TEXT("Unknown version query rejected"), CanMoveRenderer(GetEmitterHandle(), First[0], 1));
		TestEqual(TEXT("Rejected versions do not notify"), Notifications, 0);
		GetEmitterHandle().SetInstanceVersion(OtherVersion);
		TestTrue(TEXT("Explicit version moved"), MoveRenderer(GetEmitterHandle(), Other[0], 1));
		TestEqual(TEXT("Other version unchanged"), Standard->GetEmitterData(OriginalVersion)->GetRenderers(), First);
		GetEmitterHandle().SetInstanceVersion(FGuid());
		TestTrue(TEXT("Empty GUID selects exposed version"), MoveRenderer(GetEmitterHandle(), First[0], 1));
		TestEqual(TEXT("Exposed version moved"), Standard->GetEmitterData(OriginalVersion)->GetRenderers()[1], First[0]);
	});

	It("Native renderer moves preserve inherited identity and undo", [this]()
	{
		bUseStateless = false;
		AddRenderer();
		AddRenderer();
		Standard->bIsInheritable = true;
		TStrongObjectPtr<UNiagaraSystem> ChildSystem(FNiagaraEditorTestUtilities::CreateTestSystemForEmitter(Standard.Get()));
		ON_SCOPE_EXIT { ChildSystem->KillAllActiveCompilations(); };
		TStrongObjectPtr<UNiagaraEmitter> Child(ChildSystem->GetEmitterHandle(0).GetInstance().Emitter);
		const FVersionedNiagaraEmitter ChildVersion = ChildSystem->GetEmitterHandle(0).GetInstance();
		UNiagaraRendererProperties* Inherited = ChildVersion.GetEmitterData()->GetRenderers()[0];
		const TArray<UNiagaraRendererProperties*> InheritedOrder = ChildVersion.GetEmitterData()->GetRenderers();
		int32 ChildNotifications = 0;
		const FDelegateHandle ChildObserver = Child->OnRenderersChanged().AddLambda([&ChildNotifications]() { ++ChildNotifications; });
		ON_SCOPE_EXIT
		{
			Child->OnRenderersChanged().Remove(ChildObserver);
		};
		Transactions->Reset(NSLOCTEXT("RendererReorderTests", "InheritedReady", "Inherited fixture ready"));
		TestTrue(TEXT("Inherited merge identity recognized"), HasBaseRenderer(ChildSystem->GetEmitterHandle(0), Inherited));
		TestTrue(TEXT("Native query permits inherited moves"), CanMoveRenderer(ChildSystem->GetEmitterHandle(0), Inherited, 1));
		TestEqual(TEXT("Query has no notification"), ChildNotifications, 0);
		TestEqual(TEXT("Query has no undo entry"), Transactions->GetQueueLength(), 0);
		TestTrue(TEXT("Native move permits inherited moves"), MoveRenderer(ChildSystem->GetEmitterHandle(0), Inherited, 1));
		TestEqual(TEXT("Native move uses final index"), ChildVersion.GetEmitterData()->GetRenderers()[1], Inherited);
		TestTrue(TEXT("Moved renderer retains inherited identity"), HasBaseRenderer(ChildSystem->GetEmitterHandle(0), Inherited));
		TestEqual(TEXT("Native move notifies once"), ChildNotifications, 1);
		TestEqual(TEXT("Native move creates one undo entry"), Transactions->GetQueueLength(), 1);
		TestTrue(TEXT("Undo inherited native move"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo restores inherited order"), ChildVersion.GetEmitterData()->GetRenderers(), InheritedOrder);
		UNiagaraRendererProperties* Local = Inherited->StaticDuplicateWithNewMergeId(Child.Get());
		Child->AddRenderer(Local, ChildVersion.Version);
		TestFalse(TEXT("Copy has a local merge identity"), HasBaseRenderer(ChildSystem->GetEmitterHandle(0), Local));
		TestTrue(TEXT("Local renderer can cross an inherited position"), MoveRenderer(ChildSystem->GetEmitterHandle(0), Local, 0));
		TestEqual(TEXT("Local copy moved"), ChildVersion.GetEmitterData()->GetRenderers()[0], Local);
	});

	for (bool bProcessingOnly : {false, true})
	{
		It(bProcessingOnly ? TEXT("Processing stack preserves inherited reorder and copy") : TEXT("Normal stack rejects inherited reorder and permits copy"), [this, bProcessingOnly]()
		{
			bUseStateless = false;
			AddRenderer();
			AddRenderer();
			AddRenderer();
			CreateView(bProcessingOnly, true);
			TArray<UNiagaraStackRendererItem*> Items = RendererItems();
			if (!TestEqual(TEXT("Three inherited entries"), Items.Num(), 3))
			{
				return;
			}
			TestTrue(TEXT("Asset identity remains inherited"), HasBaseRenderer(GetEmitterHandle(), OriginalOrder[1]));
			TestEqual(TEXT("Up eligibility follows processing mode"), Items[1]->CanMoveRendererUp(), bProcessingOnly);
			TestEqual(TEXT("Down eligibility follows processing mode"), Items[1]->CanMoveRendererDown(), bProcessingOnly);
			Items[1]->MoveRendererUp();
			TestEqual(TEXT("Up applies only in processing mode"), Renderers()[bProcessingOnly ? 0 : 1], OriginalOrder[1]);
			Items = RendererItems();
			Items[bProcessingOnly ? 0 : 1]->MoveRendererDown();
			TestEqual(TEXT("Down restores order in processing mode"), Renderers(), OriginalOrder);
			TestEqual(TEXT("Commands have one event per actual move"), Notifications, bProcessingOnly ? 2 : 0);

			Items = RendererItems();
			const TSharedRef<FNiagaraStackEntryDragDropOp> Drag = MakeShared<FNiagaraStackEntryDragDropOp>(TArray<UNiagaraStackEntry*>({Items[2]}));
			const UNiagaraStackEntry::FDropRequest MoveRequest(Drag, EItemDropZone::AboveItem,
				UNiagaraStackEntry::EDragOptions::None, UNiagaraStackEntry::EDropOptions::None);
			const TOptional<UNiagaraStackEntry::FDropRequestResponse> MoveResult = Items[0]->Drop(MoveRequest);
			TestEqual(TEXT("Inherited drag follows processing mode"), MoveResult.IsSet() && MoveResult->DropZone.IsSet(), bProcessingOnly);
			TestEqual(TEXT("Backward drag uses final index"), Renderers()[bProcessingOnly ? 0 : 2], OriginalOrder[2]);

			Items = RendererItems();
			UNiagaraRendererProperties* CopySource = Items[2]->GetRendererProperties();
			const TSharedRef<FNiagaraStackEntryDragDropOp> CopyDrag = MakeShared<FNiagaraStackEntryDragDropOp>(TArray<UNiagaraStackEntry*>({Items[2]}));
			const UNiagaraStackEntry::FDropRequest CopyRequest(CopyDrag, EItemDropZone::AboveItem,
				UNiagaraStackEntry::EDragOptions::Copy, UNiagaraStackEntry::EDropOptions::None);
			const TOptional<UNiagaraStackEntry::FDropRequestResponse> CopyResult = Items[0]->Drop(CopyRequest);
			TestTrue(TEXT("Inherited copy accepted"), CopyResult.IsSet() && CopyResult->DropZone.IsSet());
			if (TestEqual(TEXT("Copy adds one renderer"), Renderers().Num(), 4))
			{
				TestTrue(TEXT("Copy is a distinct object at destination"), Renderers()[0] != CopySource);
				TestTrue(TEXT("Copy has a new merge identity"), Renderers()[0]->GetMergeId() != CopySource->GetMergeId());
				TestFalse(TEXT("Copy is locally owned"), HasBaseRenderer(GetEmitterHandle(), Renderers()[0]));
			}

			Items = RendererItems();
			UNiagaraStackRendererItem* const* InheritedItem = Items.FindByPredicate([this](const UNiagaraStackRendererItem* Item) { return HasBaseRenderer(GetEmitterHandle(), Item->GetRendererProperties()); });
			if (!TestNotNull(TEXT("An inherited entry remains"), InheritedItem))
			{
				return;
			}
			FText DeleteMessage;
			TestEqual(TEXT("Inherited delete eligibility follows processing mode"), (*InheritedItem)->TestCanDeleteWithMessage(DeleteMessage), bProcessingOnly);
			if (bProcessingOnly)
			{
				UNiagaraRendererProperties* Deleted = (*InheritedItem)->GetRendererProperties();
				{
					const FScopedTransaction Transaction((*InheritedItem)->GetDeleteTransactionText());
					(*InheritedItem)->Delete();
				}
				TestFalse(TEXT("A processing stack deletes the inherited renderer it offers to"), Renderers().Contains(Deleted));
			}
		});
	}

	It("An open stack follows a switch to lightweight mode onto the new stateless emitter's renderer changes", [this]()
	{
		bUseStateless = false;
		CreateView();
		FNiagaraEmitterHandle& StandardHandle = System->GetEmitterHandle(0);
		if (!TestNull(TEXT("The standard handle starts without a stateless emitter"), StandardHandle.GetStatelessEmitter()))
		{
			return;
		}
		StandardHandle.SetEmitterMode(*System, ENiagaraEmitterMode::Stateless);
		const UNiagaraStatelessEmitter* NewStateless = StandardHandle.GetStatelessEmitter();
		const UNiagaraStackViewModel* StackViewModel = Model->GetEmitterHandleViewModels()[0]->GetEmitterStackViewModel();
		TestTrue(TEXT("The open stack listens to the new stateless emitter's renderer changes"), NewStateless != nullptr && StackViewModel != nullptr && const_cast<UNiagaraStatelessEmitter*>(NewStateless)->OnRenderersChanged().IsBoundToObject(StackViewModel));
	});

	It("Adding through one registration uses that registration's factory", [this]()
	{
		bUseStateless = false;
		const FNiagaraRendererCreationInfo Preset(NSLOCTEXT("RendererReorderTests", "PresetSprite", "Preset sprite"), UNiagaraSpriteRendererProperties::StaticClass()->GetClassPathName(), FNiagaraRendererCreationInfo::FRendererFactory::CreateLambda(
			[](UObject* OuterEmitter) -> UNiagaraRendererProperties*
			{
				UNiagaraSpriteRendererProperties* Sprite = NewObject<UNiagaraSpriteRendererProperties>(OuterEmitter, NAME_None, RF_Transactional);
				Sprite->SortOrderHint = 42;
				return Sprite;
			}));
		const UNiagaraRendererProperties* Added = UE::Niagara::AssetOperations::AddRenderer(GetEmitterHandle(), Preset);
		TestTrue(TEXT("The registration's factory made the renderer"), Added != nullptr && Added->SortOrderHint == 42 && Renderers().Contains(Added));
	});

	It("Stack reset to base goes through the shared operation, keeps the renderer's place and is one undo step", [this]()
	{
		bUseStateless = false;
		AddRenderer();
		AddRenderer();
		AddRenderer();
		CreateView(false, true);
		UNiagaraRendererProperties* Original = Renderers()[1];
		const FProperty* SortOrderProperty = UNiagaraRendererProperties::StaticClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UNiagaraRendererProperties, SortOrderHint));
		const int32 BaseSortOrder = Original->SortOrderHint;
		const int32 ChangedSortOrder = BaseSortOrder + 5;
		PropertyAccessUtil::SetPropertyValue_Object(SortOrderProperty, Original, SortOrderProperty, &ChangedSortOrder, INDEX_NONE, PropertyAccessUtil::EditorReadOnlyFlags, EPropertyAccessChangeNotifyMode::Default);
		TArray<UNiagaraStackRendererItem*> Items = RendererItems();
		FText Message;
		if (!TestEqual(TEXT("Three inherited entries"), Items.Num(), 3) || !TestTrue(TEXT("The changed renderer offers reset"), Items[1]->TestCanResetToBaseWithMessage(Message)))
		{
			return;
		}
		const int32 QueueLength = Transactions->GetQueueLength();
		const FGuid MergeId = Original->GetMergeId();
		Items[1]->ResetToBase();
		const TArray<UNiagaraRendererProperties*> AfterReset = Renderers();
		UNiagaraRendererProperties* const* FoundReplacement = AfterReset.FindByPredicate([&MergeId](const UNiagaraRendererProperties* Candidate) { return Candidate->GetMergeId() == MergeId; });
		if (!TestNotNull(TEXT("A renderer with the original's merge id remains"), FoundReplacement))
		{
			return;
		}
		UNiagaraRendererProperties* Replacement = *FoundReplacement;
		TestTrue(TEXT("The renderer is replaced in place"), Replacement != Original && AfterReset.Num() == 3 && AfterReset.IndexOfByKey(Replacement) == 1);
		TestEqual(TEXT("The replacement has the parent's settings"), Replacement->SortOrderHint, BaseSortOrder);
		if (TestEqual(TEXT("The reset is one undo step"), Transactions->GetQueueLength(), QueueLength + 1))
		{
			const FString Title = Transactions->GetTransaction(Transactions->GetQueueLength() - 1)->GetTitle().ToString();
			TestTrue(FString::Printf(TEXT("The title '%s' says what it did"), *Title), Title.Contains(TEXT("Reset renderer to base")));
		}
		RendererGroup()->RefreshChildren();
		Items = RendererItems();
		TestTrue(TEXT("The stack shows the replacement in place"), Items.Num() == 3 && Items[1]->GetRendererProperties() == Replacement);
		TestTrue(TEXT("The reset can be undone"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo restores the original in place"), Renderers().Num() == 3 && Renderers()[1] == Original && Original->SortOrderHint == ChangedSortOrder);
	});

	It("An open stack rebinds a reset renderer's row, which keeps its name-keyed display name and notes through undo and redo", [this]()
	{
		bUseStateless = false;
		AddRenderer();
		AddRenderer();
		CreateView(false, true);
		UNiagaraRendererProperties* Original = Renderers()[0];
		const FString OriginalName = Original->GetName();
		const FProperty* SortOrderProperty = UNiagaraRendererProperties::StaticClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UNiagaraRendererProperties, SortOrderHint));
		const int32 ChangedSortOrder = Original->SortOrderHint + 5;
		PropertyAccessUtil::SetPropertyValue_Object(SortOrderProperty, Original, SortOrderProperty, &ChangedSortOrder, INDEX_NONE, PropertyAccessUtil::EditorReadOnlyFlags, EPropertyAccessChangeNotifyMode::Default);
		const UNiagaraEmitterEditorData* EditorData = Cast<UNiagaraEmitterEditorData>(GetEmitterHandle().GetEmitterData()->GetEditorData());
		UNiagaraStackViewModel* StackViewModel = Model->GetEmitterHandleViewModels()[0]->GetEmitterStackViewModel();
		if (!TestNotNull(TEXT("The emitter has editor data"), EditorData))
		{
			return;
		}
		const FText SparksName = NSLOCTEXT("RendererReorderTests", "Sparks", "Sparks");
		const FString OriginalKey = FNiagaraStackGraphUtilities::StackKeys::GenerateStackRendererEditorDataKey(*Original);
		EditorData->GetStackEditorData().SetStackEntryDisplayName(OriginalKey, SparksName);
		FNiagaraStackNoteData SparksNote;
		SparksNote.Message = NSLOCTEXT("RendererReorderTests", "SparksNote", "Sparks note");
		EditorData->GetStackEditorData().AddOrReplaceStackNote(OriginalKey, SparksNote, false);
		StackViewModel->Tick();
		const TFunction<void(const TCHAR*, UNiagaraRendererProperties*)> TestFirstRow = [this, &StackViewModel, &SparksName, &SparksNote](const TCHAR* When, UNiagaraRendererProperties* Expected)
		{
			StackViewModel->Tick();
			TArray<UNiagaraStackRendererItem*> Items = RendererItems();
			if (TestEqual(FString::Printf(TEXT("Two renderer rows %s"), When), Items.Num(), 2))
			{
				TestTrue(FString::Printf(TEXT("The first row is bound to the expected renderer %s"), When), Items[0]->GetRendererProperties() == Expected);
				const TOptional<FText> AlternateName = Items[0]->GetAlternateDisplayName();
				TestTrue(FString::Printf(TEXT("The row shows the display name %s"), When), AlternateName.IsSet() && AlternateName->EqualTo(SparksName));
				TestTrue(FString::Printf(TEXT("The row shows the note %s"), When), Items[0]->HasStackNoteData() && Items[0]->GetStackNoteData().Message.EqualTo(SparksNote.Message));
			}
		};

		// The path Python and external edits take: no stack command follows the operation.
		UNiagaraRendererProperties* Replacement = ResetRendererToBase(GetEmitterHandle(), Original);
		if (!TestNotNull(TEXT("The reset returns the replacement"), Replacement))
		{
			return;
		}
		TestFirstRow(TEXT("after reset"), Replacement);
		// Property and summary rows key on the object name too, so a shared name carries all of them.
		TestEqual(TEXT("The replacement takes the original's name"), Replacement->GetName(), OriginalName);
		TestNotEqual(TEXT("The original gets a new name"), Original->GetName(), OriginalName);

		TestTrue(TEXT("The reset can be undone"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo restores the original and its name"), Renderers()[0] == Original && Original->GetName() == OriginalName && Replacement->GetName() != OriginalName);
		TestFirstRow(TEXT("after undo"), Original);
		TestTrue(TEXT("The reset can be redone"), GEditor->RedoTransaction());
		TestTrue(TEXT("Redo restores the replacement and its name"), Renderers()[0] == Replacement && Replacement->GetName() == OriginalName && Original->GetName() != OriginalName);
		TestFirstRow(TEXT("after redo"), Replacement);
		TestTrue(TEXT("The reset can be undone again"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undoing again restores the original and its name"), Renderers()[0] == Original && Original->GetName() == OriginalName);
	});

	It("Renderer bindings finish rebuilding before a native move returns", [this]()
	{
		bUseStateless = false;
		AddRenderer();
		AddRenderer();
		FVersionedNiagaraEmitterData* Data = Versioned.GetEmitterData();
		// This uncompiled fixture has no static binding sources; a rebuild must discard stale bindings.
		const FNiagaraVariable StaleBinding(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Emitter.StaleRendererBinding"));
		Data->RendererBindings.AddParameter(StaleBinding);
		TestTrue(TEXT("Stale binding installed"), Data->RendererBindings.IndexOf(StaleBinding) != INDEX_NONE);
		TestTrue(TEXT("Move renderer"), MoveRenderer(GetEmitterHandle(), Data->GetRenderers()[0], 1));
		TestEqual(TEXT("Binding rebuild completed on return"), Data->RendererBindings.IndexOf(StaleBinding), INDEX_NONE);
	});

	It("Standard and stateless renderer order survives saving and reloading a system", [this]()
	{
		bUseStateless = false;
		AddRenderer();
		AddRenderer();
		AddRenderer();
		bUseStateless = true;
		AddRenderer();
		AddRenderer();
		AddRenderer();
		CreateView(true);
		const FVersionedNiagaraEmitter StandardInstance = System->GetEmitterHandle(0).GetInstance();
		TestTrue(TEXT("Reorder standard before save"),
			MoveRenderer(System->GetEmitterHandle(0), StandardInstance.GetEmitterData()->GetRenderers()[0], 2));
		TestTrue(TEXT("Reorder stateless before save"), Move(OriginalOrder[2], 0));
		TArray<FGuid> StandardIds;
		TArray<FGuid> StatelessIds;
		for (UNiagaraRendererProperties* Renderer : StandardInstance.GetEmitterData()->GetRenderers())
		{
			StandardIds.Add(Renderer->GetMergeId());
		}
		for (UNiagaraRendererProperties* Renderer : Renderers())
		{
			StatelessIds.Add(Renderer->GetMergeId());
		}
		Model->Cleanup();
		Model.Reset();
		System->KillAllActiveCompilations();

		const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString MountPoint = TEXT("/RendererReorderTest_") + Suffix + TEXT("/");
		const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / TEXT("RendererReorder") / Suffix) + TEXT("/");
		const FString Filename = Directory + TEXT("ReorderSystem.uasset");
		IFileManager::Get().MakeDirectory(*Directory, true);
		FPackageName::RegisterMountPoint(MountPoint, Directory);
		ON_SCOPE_EXIT
		{
			FPackageName::UnRegisterMountPoint(MountPoint, Directory);
			IFileManager::Get().Delete(*Filename);
			IFileManager::Get().DeleteDirectory(*Directory);
		};
		TStrongObjectPtr<UPackage> Package(CreatePackage(*(MountPoint + TEXT("ReorderSystem"))));
		TStrongObjectPtr<UNiagaraSystem> SavedSystem(DuplicateObject<UNiagaraSystem>(System.Get(), Package.Get(), TEXT("ReorderSystem")));
		TArray<UObject*> Objects;
		GetObjectsWithOuter(Package.Get(), Objects, EGetObjectsFlags::IncludeNestedObjects);
		for (UObject* Object : Objects)
		{
			Object->ClearFlags(RF_Transient);
		}
		SavedSystem->SetFlags(RF_Public);
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public;
		SaveArgs.SaveFlags = SAVE_NoError;
		SaveArgs.bSlowTask = false;
		if (!TestTrue(TEXT("Save disposable system"), UPackage::SavePackage(Package.Get(), SavedSystem.Get(), *Filename, SaveArgs)))
		{
			return;
		}
		// Vacate the package name so loading cannot return the existing in-memory system.
		Package->Rename(*(TEXT("/Temp/RendererReorderSaved_") + Suffix), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
		TStrongObjectPtr<UPackage> LoadedPackage(LoadPackage(nullptr, *Filename, LOAD_None));
		UNiagaraSystem* LoadedSystem = LoadedPackage ? FindObject<UNiagaraSystem>(LoadedPackage.Get(), TEXT("ReorderSystem")) : nullptr;
		ON_SCOPE_EXIT
		{
			if (LoadedSystem)
			{
				LoadedSystem->KillAllActiveCompilations();
			}
			if (LoadedPackage)
			{
				ResetLoaders(LoadedPackage.Get());
			}
		};
		if (!TestNotNull(TEXT("Reload system from disk"), LoadedSystem))
		{
			return;
		}
		TestTrue(TEXT("Reload creates a distinct object"), LoadedSystem != SavedSystem.Get());
		if (TestEqual(TEXT("Both emitter handles survive"), LoadedSystem->GetNumEmitters(), 2))
		{
			TArray<FGuid> LoadedStandardIds;
			TArray<FGuid> LoadedStatelessIds;
			for (UNiagaraRendererProperties* Renderer : LoadedSystem->GetEmitterHandle(0).GetInstance().GetEmitterData()->GetRenderers())
			{
				LoadedStandardIds.Add(Renderer->GetMergeId());
			}
			for (UNiagaraRendererProperties* Renderer : LoadedSystem->GetEmitterHandle(1).GetStatelessEmitter()->GetRenderers())
			{
				LoadedStatelessIds.Add(Renderer->GetMergeId());
			}
			TestEqual(TEXT("Standard identity and order persist"), LoadedStandardIds, StandardIds);
			TestEqual(TEXT("Stateless identity and order persist"), LoadedStatelessIds, StatelessIds);
		}
	});
}

#endif
