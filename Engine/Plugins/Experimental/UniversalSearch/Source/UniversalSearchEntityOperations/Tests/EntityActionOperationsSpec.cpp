// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Ticker.h"
#include "DataStorage/Features.h"
#include "Editor.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Entity.h"
#include "EntityActionOperations.h"
#include "LevelEntity.h"
#include "SceneGraphUtil.h"
#include "Selection.h"
#include "TedsActionSystem.h"
#include "TedsStandardActions.h"
#include "UObject/Package.h"

namespace UE::Editor::DataStorage::Actions::Tests
{
	BEGIN_DEFINE_SPEC(FEntityActionOperationsSpec,
		"Editor.DataStorage.Actions.EntityOperations",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

		/** Frames to wait for the entity's TEDS row before giving up. */
		static constexpr int32 MaxFramesToWait = 30;

		ICoreProvider* Storage = nullptr;
		ICompatibilityProvider* Compatibility = nullptr;
		UActionSystem* ActionSystem = nullptr;

		TWeakObjectPtr<verse::entity> Entity;
		RowHandle EntityRow = InvalidRowHandle;
		FTSTicker::FDelegateHandle PendingTicker;

		FRowHandleArrayView EntityRowView() const
		{
			return FRowHandleArrayView(&EntityRow, 1, FRowHandleArrayView::EFlags::IsSorted | FRowHandleArrayView::EFlags::IsUnique);
		}

		/** False when setup failed, which already reported the error. */
		bool IsReady() const
		{
			return Storage && ActionSystem && Storage->IsRowAvailable(EntityRow);
		}

		static UTypedElementSelectionSet* GetLevelEditorSelection()
		{
			return GEditor ? GEditor->GetSelectedActors()->GetElementSelectionSet() : nullptr;
		}

	END_DEFINE_SPEC(FEntityActionOperationsSpec)

	void FEntityActionOperationsSpec::Define()
	{
		LatentBeforeEach([this](const FDoneDelegate& Done)
			{
				Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
				Compatibility = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
				ActionSystem = Storage ? Storage->FindFactory<UActionSystem>() : nullptr;
				UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
				if (!Storage || !Compatibility || !ActionSystem || !World)
				{
					AddError(TEXT("TEDS, the action system or the editor world is unavailable."));
					Done.Execute();
					return;
				}

				Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(World)
					.SetInitialTransform(FTransform(FVector(1000.0, 0.0, 0.0)))
					.SetEntityName(TEXT("ActionOperationsSpec")));

				// The entity's row is created by TEDS sync, which can land a few frames later.
				PendingTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
					[this, Done, FramesLeft = MaxFramesToWait](float) mutable
					{
						EntityRow = Entity.IsValid() ? Compatibility->FindRowWithCompatibleObjectExplicit(Entity.Get()) : InvalidRowHandle;
						if (Storage->IsRowAvailable(EntityRow) || --FramesLeft <= 0)
						{
							if (!Storage->IsRowAvailable(EntityRow))
							{
								AddError(TEXT("The entity has no TEDS row."));
							}
							Done.Execute();
							return false;
						}
						return true;
					}));
			});

		AfterEach([this]()
			{
				FTSTicker::RemoveTicker(PendingTicker);
				if (UTypedElementSelectionSet* Selection = GetLevelEditorSelection())
				{
					Selection->ClearSelection(FTypedElementSelectionOptions());
				}
				if (verse::entity* EntityPtr = Entity.Get())
				{
					if (ALevelEntity* LevelEntity = ALevelEntity::GetLevelEntityActor(EntityPtr))
					{
						LevelEntity->DestroyEntity(EntityPtr, LevelEntity->GetEntityProxyFromEntity(EntityPtr));
					}
				}
				Entity.Reset();
				EntityRow = InvalidRowHandle;
			});

		It("Lists Focus, Select and the copy and Reference Viewer actions for an entity", [this]()
			{
				if (!IsReady())
				{
					return;
				}
				TArray<RowHandle> Found;
				ActionSystem->GetActions(Found, EntityRowView());
				TestTrue("Focus", Found.Contains(ActionSystem->FindAction(Standard::Focus)));
				TestTrue("Select", Found.Contains(ActionSystem->FindAction(Standard::Select)));
				TestTrue("Copy File Path", Found.Contains(ActionSystem->FindAction(Entity::CopyFilePath)));
				TestTrue("Copy Object Path", Found.Contains(ActionSystem->FindAction(Entity::CopyObjectPath)));
				TestTrue("Reference Viewer", Found.Contains(ActionSystem->FindAction(Entity::ReferenceViewer)));
				TestFalse("Open", Found.Contains(ActionSystem->FindAction(Standard::Open)));
			});

		It("Focuses the viewport on the entity", [this]()
			{
				if (!IsReady())
				{
					return;
				}
				const RowHandle Focus = ActionSystem->FindAction(Standard::Focus);
				TArray<FRowOutcome> Outcomes;
				ActionSystem->Test(Outcomes, Focus, EntityRowView());
				if (TestEqual("Outcomes", Outcomes.Num(), 1))
				{
					TestTrue(FString::Printf(TEXT("Can focus (%s)"), *Outcomes[0].Description.ToString()), Outcomes[0].bSuccess);
				}
				TestEqual("Applied", ActionSystem->Apply(Focus, EntityRowView()).NumApplied, 1);
			});

		It("Selects the entity in place of the selection", [this]()
			{
				UTypedElementSelectionSet* Selection = GetLevelEditorSelection();
				if (!IsReady() || !TestNotNull("Level Editor selection", Selection))
				{
					return;
				}
				TestEqual("Applied", ActionSystem->Apply(ActionSystem->FindAction(Standard::Select), EntityRowView()).NumApplied, 1);
				int32 NumSelectedEntities = 0;
				bool bEntitySelected = false;
				Selection->ForEachSelectedObject<verse::entity>([this, &NumSelectedEntities, &bEntitySelected](verse::entity* Selected)
					{
						++NumSelectedEntities;
						bEntitySelected = bEntitySelected || Selected == Entity.Get();
						return true;
					});
				TestTrue("Entity selected", bEntitySelected);
				TestEqual("Only the entity", NumSelectedEntities, 1);
			});

		// The clipboard isn't reliable in a headless editor, so these only check the copy ran.
		It("Copies the entity's object path, and its file path only once its level is saved", [this]()
			{
				const UPackage* Package = Entity.IsValid() ? Entity->GetPackage() : nullptr;
				if (!IsReady() || !TestNotNull("Package", Package))
				{
					return;
				}
				TestEqual("Object path", ActionSystem->Apply(ActionSystem->FindAction(Entity::CopyObjectPath), EntityRowView()).NumApplied, 1);
				TestEqual("File path", ActionSystem->Apply(ActionSystem->FindAction(Entity::CopyFilePath), EntityRowView()).NumApplied,
					Package->GetLoadedPath().IsEmpty() ? 0 : 1);
			});
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
