// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AIAssistantActorLink.h"

#include "AssetRegistry/IAssetRegistry.h"
#include "Components/SceneComponent.h"
#include "DragAndDrop/ActorDragDropOp.h"
#include "DragAndDrop/CompositeDragDropOp.h"
#include "DragAndDrop/FolderDragDropOp.h"
#include "Editor.h"
#include "Engine/Level.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "Input/Events.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Model.h"
#include "UObject/SoftObjectPath.h"

#include "AIAssistantHostServices.h"
#include "AIAssistantTestFlags.h"

#if WITH_DEV_AUTOMATION_TESTS

BEGIN_DEFINE_SPEC(FAIAssistantActorLinkTest, "AIAssistant.Assistant.ActorLink", AIAssistantTest::Flags)
	AStaticMeshActor* Actor = nullptr;
END_DEFINE_SPEC(FAIAssistantActorLinkTest)

void FAIAssistantActorLinkTest::Define()
{
	using namespace UE::AIAssistant;

	BeforeEach([this]
	{
		UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
		Actor = World ? World->SpawnActor<AStaticMeshActor>() : nullptr;
		TestNotNull(TEXT("Actor"), Actor);
	});

	AfterEach([this]
	{
		if (Actor)
		{
			GEditor->SelectNone(/*bNoteSelectionChange=*/false, /*bDeselectBSPSurfs=*/true);
			Actor->GetWorld()->EditorDestroyActor(Actor, /*bShouldModifyLevel=*/false);
			Actor = nullptr;
		}
	});

	Describe(TEXT("FindLinkedActor"), [this]
	{
		It(TEXT("finds the actor a path names"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			TestEqual(TEXT("Actor"), FindLinkedActor(FSoftObjectPath(Actor)), static_cast<AActor*>(Actor));
		});

		It(TEXT("finds the actor that owns the component a path names"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			TestEqual(TEXT("Actor"), FindLinkedActor(FSoftObjectPath(Actor->GetRootComponent())), static_cast<AActor*>(Actor));
		});

		It(TEXT("finds nothing for an asset"), [this]
		{
			TestNull(TEXT("Actor"), FindLinkedActor(FSoftObjectPath(TEXT("/Engine/EngineMaterials/WorldGridMaterial.WorldGridMaterial"))));
		});

		It(TEXT("finds nothing for an actor that was destroyed"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			const FSoftObjectPath Path(Actor);
			Actor->GetWorld()->EditorDestroyActor(Actor, /*bShouldModifyLevel=*/false);
			Actor = nullptr;
			TestNull(TEXT("Actor"), FindLinkedActor(Path));
		});
	});

	Describe(TEXT("NamesActorInLevel"), [this]
	{
		It(TEXT("is true for an actor in a level that isn't open"), [this]
		{
			if (!TestTrue(TEXT("MapInRegistry"), IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(TEXT("/Engine/Maps/Entry.Entry"))).IsValid()))
			{
				return;
			}
			TestTrue(TEXT("Actor"), NamesActorInLevel(FSoftObjectPath(TEXT("/Engine/Maps/Entry.Entry:PersistentLevel.Torch_3"))));
		});

		It(TEXT("is true for an actor in the open level"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			TestTrue(TEXT("Actor"), NamesActorInLevel(FSoftObjectPath(Actor)));
		});

		It(TEXT("is false for loaded level contents that are not actors"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			const UObject* Model = Actor->GetLevel()->Model;
			if (!TestNotNull(TEXT("Model"), Model))
			{
				return;
			}
			TestFalse(TEXT("Actor"), NamesActorInLevel(FSoftObjectPath(Model)));
		});

		It(TEXT("is false for the level itself"), [this]
		{
			TestFalse(TEXT("Actor"), NamesActorInLevel(FSoftObjectPath(TEXT("/Engine/Maps/Entry.Entry:PersistentLevel"))));
		});

		It(TEXT("is false for a path inside an asset other than a level"), [this]
		{
			TestFalse(TEXT("Actor"), NamesActorInLevel(FSoftObjectPath(TEXT("/Engine/EngineMaterials/WorldGridMaterial.WorldGridMaterial:Expression_0.Input"))));
		});
	});

	Describe(TEXT("GetActorLinkNotice"), [this]
	{
		It(TEXT("asks to open the level an actor is in"), [this]
		{
			if (!TestTrue(TEXT("MapInRegistry"), IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(TEXT("/Engine/Maps/Entry.Entry"))).IsValid()))
			{
				return;
			}
			const FText Notice = GetActorLinkNotice(FSoftObjectPath(TEXT("/Engine/Maps/Entry.Entry:PersistentLevel.Torch_3")));
			TestEqual(TEXT("Notice"), Notice.ToString(), TEXT("Open Entry to select this actor."));
		});

		It(TEXT("says an actor is missing from the open level"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			const FSoftObjectPath ActorPath(Actor);
			const FSoftObjectPath Path(ActorPath.GetAssetPath(), TEXT("PersistentLevel.NoSuchActor"));
			const FText Notice = GetActorLinkNotice(Path);
			TestTrue(TEXT("Notice"), Notice.ToString().StartsWith(TEXT("Couldn't select this actor in ")));
		});

		It(TEXT("is empty for a path inside an asset other than a level"), [this]
		{
			TestTrue(TEXT("Notice"), GetActorLinkNotice(FSoftObjectPath(TEXT("/Engine/EngineMaterials/WorldGridMaterial.WorldGridMaterial:Expression_0"))).IsEmpty());
		});

		It(TEXT("is empty for a level, which the caller shows as its map"), [this]
		{
			TestTrue(TEXT("Notice"), GetActorLinkNotice(FSoftObjectPath(TEXT("/Engine/Maps/Entry.Entry:PersistentLevel"))).IsEmpty());
		});
	});

	Describe(TEXT("ShowLinkedActor"), [this]
	{
		It(TEXT("selects the actor a path names"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			GEditor->SelectNone(/*bNoteSelectionChange=*/false, /*bDeselectBSPSurfs=*/true);
			TestTrue(TEXT("Shown"), ShowLinkedActor(FSoftObjectPath(Actor)));
			TestTrue(TEXT("Selected"), Actor->IsSelected());
		});

		It(TEXT("selects the play world's counterpart during a play session"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			UWorld* PlayWorld = UWorld::CreateWorld(EWorldType::PIE, /*bInformEngineOfWorld=*/false);
			if (!TestNotNull(TEXT("PlayWorld"), PlayWorld))
			{
				return;
			}
			PlayWorld->AddToRoot();
			FActorSpawnParameters SpawnParameters;
			SpawnParameters.Name = Actor->GetFName();
			AStaticMeshActor* PlayActor = PlayWorld->SpawnActor<AStaticMeshActor>(SpawnParameters);
			UWorld* const PreviousPlayWorld = GEditor->PlayWorld;
			UWorld* const PreviousEditorWorld = GEditor->EditorWorld;
			GEditor->PlayWorld = PlayWorld;
			GEditor->EditorWorld = Actor->GetWorld();
			GEditor->ObjectsThatExistInEditorWorld.Set(PlayActor);
			ON_SCOPE_EXIT
			{
				GEditor->SelectNone(/*bNoteSelectionChange=*/false, /*bDeselectBSPSurfs=*/true);
				GEditor->ObjectsThatExistInEditorWorld.Clear(PlayActor);
				GEditor->PlayWorld = PreviousPlayWorld;
				GEditor->EditorWorld = PreviousEditorWorld;
				PlayWorld->DestroyWorld(/*bInformEngineOfWorld=*/false);
				PlayWorld->RemoveFromRoot();
			};
			if (!TestEqual(TEXT("Counterpart"), EditorUtilities::GetSimWorldCounterpartActor(Actor), static_cast<AActor*>(PlayActor)))
			{
				return;
			}
			GEditor->SelectNone(/*bNoteSelectionChange=*/false, /*bDeselectBSPSurfs=*/true);
			TestTrue(TEXT("Shown"), ShowLinkedActor(FSoftObjectPath(Actor)));
			TestTrue(TEXT("PlayActorSelected"), PlayActor->IsSelected());
			TestFalse(TEXT("EditorActorSelected"), Actor->IsSelected());
		});

		It(TEXT("leaves a level that isn't open to the caller, which shows its map"), [this]
		{
			if (!TestTrue(TEXT("MapInRegistry"), IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(TEXT("/Engine/Maps/Entry.Entry"))).IsValid()))
			{
				return;
			}
			TestFalse(TEXT("Shown"), ShowLinkedActor(FSoftObjectPath(TEXT("/Engine/Maps/Entry.Entry:PersistentLevel.Torch_3"))));
		});

		It(TEXT("leaves the selection alone for an actor missing from the open level"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			GEditor->SelectNone(/*bNoteSelectionChange=*/false, /*bDeselectBSPSurfs=*/true);
			GEditor->SelectActor(Actor, /*bInSelected=*/true, /*bNotify=*/false);
			const FSoftObjectPath ActorPath(Actor);
			TestTrue(TEXT("Shown"), ShowLinkedActor(FSoftObjectPath(ActorPath.GetAssetPath(), TEXT("PersistentLevel.NoSuchActor"))));
			TestTrue(TEXT("StillSelected"), Actor->IsSelected());
			TestEqual(TEXT("SelectedCount"), GEditor->GetSelectedActorCount(), 1);
		});

		It(TEXT("leaves the selection alone for an actor that can't be selected"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			AStaticMeshActor* Locked = Actor->GetWorld()->SpawnActor<AStaticMeshActor>();
			if (!TestNotNull(TEXT("Locked"), Locked))
			{
				return;
			}
			GEditor->SelectNone(/*bNoteSelectionChange=*/false, /*bDeselectBSPSurfs=*/true);
			GEditor->SelectActor(Actor, /*bInSelected=*/true, /*bNotify=*/false);
			ULevel* Level = Locked->GetLevel();
			const bool bWasLocked = Level->bLocked;
			Level->bLocked = true;
			ON_SCOPE_EXIT
			{
				Level->bLocked = bWasLocked;
				Locked->GetWorld()->EditorDestroyActor(Locked, /*bShouldModifyLevel=*/false);
			};
			if (!TestFalse(TEXT("Selectable"), GEditor->CanSelectActor(Locked, /*bInSelected=*/true, /*bSelectEvenIfHidden=*/true)))
			{
				return;
			}
			TestTrue(TEXT("Shown"), ShowLinkedActor(FSoftObjectPath(Locked)));
			TestFalse(TEXT("LockedSelected"), Locked->IsSelected());
			TestTrue(TEXT("StillSelected"), Actor->IsSelected());
			TestEqual(TEXT("SelectedCount"), GEditor->GetSelectedActorCount(), 1);
		});

		It(TEXT("leaves an asset to the caller"), [this]
		{
			TestFalse(TEXT("Shown"), ShowLinkedActor(FSoftObjectPath(TEXT("/Engine/EngineMaterials/WorldGridMaterial.WorldGridMaterial"))));
		});
	});

	Describe(TEXT("GetDraggedActors"), [this]
	{
		It(TEXT("describes each actor an Outliner drag carries"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			FActorDragDropOp Operation;
			Operation.Actors.Add(Actor);
			const TOptional<TArray<FAssistantAssetRef>> Actors = GetDraggedActors(Operation);
			if (!TestTrue(TEXT("Found"), Actors.IsSet()) || !TestEqual(TEXT("Count"), Actors->Num(), 1))
			{
				return;
			}
			TestEqual(TEXT("Name"), (*Actors)[0].Name, Actor->GetActorLabel());
			TestEqual(TEXT("Path"), (*Actors)[0].Path, FSoftObjectPath(Actor).ToString());
			TestEqual(TEXT("AssetType"), (*Actors)[0].AssetType, TEXT("Static Mesh Actor"));
		});

		It(TEXT("finds the actors in a drag of actors and folders"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			const TSharedRef<FCompositeDragDropOp> Operation = MakeShared<FCompositeDragDropOp>();
			const TSharedRef<FFolderDragDropOp> FolderOperation = MakeShared<FFolderDragDropOp>();
			FolderOperation->Folders.Add(TEXT("Folder"));
			Operation->AddSubOp(FolderOperation);
			const TSharedRef<FActorDragDropOp> ActorOperation = MakeShared<FActorDragDropOp>();
			ActorOperation->Actors.Add(Actor);
			Operation->AddSubOp(ActorOperation);
			const TOptional<TArray<FAssistantAssetRef>> Actors =
				CreateEditorWebApplicationHostServices().GetDroppedAssets(FDragDropEvent(FPointerEvent(), Operation));
			if (TestTrue(TEXT("Found"), Actors.IsSet()) && TestEqual(TEXT("Count"), Actors->Num(), 1))
			{
				TestEqual(TEXT("Path"), (*Actors)[0].Path, FSoftObjectPath(Actor).ToString());
			}
		});

		It(TEXT("finds nothing in a drag of actors from another world, such as a play session's"), [this]
		{
			UWorld* OtherWorld = UWorld::CreateWorld(EWorldType::Editor, /*bInformEngineOfWorld=*/false);
			if (!TestNotNull(TEXT("OtherWorld"), OtherWorld))
			{
				return;
			}
			ON_SCOPE_EXIT
			{
				OtherWorld->DestroyWorld(/*bInformEngineOfWorld=*/false);
				OtherWorld->RemoveFromRoot();
			};
			AActor* OtherActor = OtherWorld->SpawnActor<AStaticMeshActor>();
			if (!TestNotNull(TEXT("OtherActor"), OtherActor))
			{
				return;
			}
			FActorDragDropOp Operation;
			Operation.Actors.Add(OtherActor);
			TestFalse(TEXT("Found"), GetDraggedActors(Operation).IsSet());
		});

		It(TEXT("finds nothing in a drag without actors"), [this]
		{
			TestFalse(TEXT("Found"), GetDraggedActors(FCompositeDragDropOp()).IsSet());
		});

		It(TEXT("finds nothing in a drag whose actors are gone"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			FActorDragDropOp Operation;
			Operation.Actors.Add(Actor);
			Actor->GetWorld()->EditorDestroyActor(Actor, /*bShouldModifyLevel=*/false);
			Actor = nullptr;
			TestFalse(TEXT("Found"), GetDraggedActors(Operation).IsSet());
		});
	});

	Describe(TEXT("GetAssetInfo"), [this]
	{
		It(TEXT("reports an actor's type under the link the page sent"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			const FString Link = FSoftObjectPath(Actor).ToString();
			const TOptional<FAssistantAssetInfo> Info = CreateEditorWebApplicationHostServices().GetAssetInfo(Link);
			if (!TestTrue(TEXT("Found"), Info.IsSet()))
			{
				return;
			}
			TestEqual(TEXT("FullPath"), Info->FullPath, Link);
			TestEqual(TEXT("AssetType"), Info->AssetType, TEXT("Static Mesh Actor"));
		});

		It(TEXT("reports an empty type for an actor in a level that isn't open, rather than its map's"), [this]
		{
			if (!TestTrue(TEXT("MapInRegistry"), IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(TEXT("/Engine/Maps/Entry.Entry"))).IsValid()))
			{
				return;
			}
			const FString Link = TEXT("/Engine/Maps/Entry.Entry:PersistentLevel.Torch_3");
			const TOptional<FAssistantAssetInfo> Info = CreateEditorWebApplicationHostServices().GetAssetInfo(Link);
			if (!TestTrue(TEXT("Found"), Info.IsSet()))
			{
				return;
			}
			TestEqual(TEXT("FullPath"), Info->FullPath, Link);
			TestTrue(TEXT("AssetType"), Info->AssetType.IsEmpty());
			TestTrue(TEXT("Thumbnail"), Info->Thumbnail.IsEmpty());
		});
	});

	Describe(TEXT("RevealAsset"), [this]
	{
		It(TEXT("selects the actor a link names"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			GEditor->SelectNone(/*bNoteSelectionChange=*/false, /*bDeselectBSPSurfs=*/true);
			CreateEditorWebApplicationHostServices().RevealAsset(FSoftObjectPath(Actor).ToString());
			TestTrue(TEXT("Selected"), Actor->IsSelected());
		});
	});
}

#endif
