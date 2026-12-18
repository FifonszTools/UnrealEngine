// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AIAssistantActorLink.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetToolsModule.h"
#include "Components/StaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "DragAndDrop/ActorDragDropOp.h"
#include "DragAndDrop/CompositeDragDropOp.h"
#include "DragAndDrop/FolderDragDropOp.h"
#include "Editor.h"
#include "Engine/Level.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "Input/Events.h"
#include "Misc/AutomationTest.h"
#include "Misc/NamePermissionList.h"
#include "Misc/ScopeExit.h"
#include "Model.h"
#include "UObject/SoftObjectPath.h"

#include "AIAssistantHostServices.h"
#include "AIAssistantTestFlags.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	enum class EPlayActorLevel
	{
		Persistent,
		// A level of its own that the play world holds, as it holds a World Partition streaming cell.
		Added,
	};

	// A world standing in for a play session's while in scope, holding an actor named after EditorActor with the actor
	// GUID ActorGuid in the level PlayActorLevel names.
	struct FTestPlaySession
	{
		UWorld* World = nullptr;
		UWorld* AddedLevelWorld = nullptr;
		AActor* PlayActor = nullptr;
		UWorld* PreviousPlayWorld = nullptr;
		UWorld* PreviousEditorWorld = nullptr;

		FTestPlaySession(const AActor& EditorActor, const FGuid& ActorGuid, EPlayActorLevel PlayActorLevel = EPlayActorLevel::Persistent)
		{
			// Each world gets a new package, since a world created in the package of an earlier one rebuilds that one's
			// level in place, which can leave it in a state SpawnActor fails fatally on.
			World = UWorld::CreateWorld(EWorldType::PIE, /*bInformEngineOfWorld=*/false);
			UWorld* ActorWorld = World;
			if (PlayActorLevel == EPlayActorLevel::Added)
			{
				AddedLevelWorld = UWorld::CreateWorld(EWorldType::PIE, /*bInformEngineOfWorld=*/false);
				World->AddLevel(AddedLevelWorld->PersistentLevel);
				ActorWorld = AddedLevelWorld;
			}
			FActorSpawnParameters SpawnParameters;
			SpawnParameters.Name = EditorActor.GetFName();
			SpawnParameters.OverrideActorGuid = ActorGuid;
			PlayActor = ActorWorld->SpawnActor<AStaticMeshActor>(SpawnParameters);
			GEditor->ObjectsThatExistInEditorWorld.Set(PlayActor);
			PreviousPlayWorld = GEditor->PlayWorld;
			PreviousEditorWorld = GEditor->EditorWorld;
			GEditor->PlayWorld = World;
			GEditor->EditorWorld = EditorActor.GetWorld();
		}

		~FTestPlaySession()
		{
			GEditor->SelectNone(/*bNoteSelectionChange=*/false, /*bDeselectBSPSurfs=*/true);
			GEditor->ObjectsThatExistInEditorWorld.Clear(PlayActor);
			GEditor->PlayWorld = PreviousPlayWorld;
			GEditor->EditorWorld = PreviousEditorWorld;
			if (AddedLevelWorld)
			{
				World->RemoveLevel(AddedLevelWorld->PersistentLevel);
				AddedLevelWorld->DestroyWorld(/*bInformEngineOfWorld=*/false);
				AddedLevelWorld->RemoveFromRoot();
			}
			World->DestroyWorld(/*bInformEngineOfWorld=*/false);
			World->RemoveFromRoot();
		}
	};

	// A level of its own package that EditorWorld holds while in scope, as it holds a sublevel the editor added.
	struct FTestEditorSublevel
	{
		UWorld& EditorWorld;
		UWorld* LevelWorld = nullptr;
		ULevel* Level = nullptr;

		explicit FTestEditorSublevel(UWorld& InEditorWorld)
			: EditorWorld(InEditorWorld)
		{
			LevelWorld = UWorld::CreateWorld(EWorldType::Editor, /*bInformEngineOfWorld=*/false);
			Level = LevelWorld->PersistentLevel;
			Level->OwningWorld = &EditorWorld;
			EditorWorld.AddLevel(Level);
		}

		~FTestEditorSublevel()
		{
			EditorWorld.RemoveLevel(Level);
			Level->OwningWorld = LevelWorld;
			LevelWorld->DestroyWorld(/*bInformEngineOfWorld=*/false);
			LevelWorld->RemoveFromRoot();
		}
	};
}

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
			const FTestPlaySession PlaySession(*Actor, Actor->GetActorInstanceGuid());
			GEditor->SelectNone(/*bNoteSelectionChange=*/false, /*bDeselectBSPSurfs=*/true);
			TestTrue(TEXT("Shown"), ShowLinkedActor(FSoftObjectPath(Actor)));
			TestTrue(TEXT("PlayActorSelected"), PlaySession.PlayActor->IsSelected());
			TestFalse(TEXT("EditorActorSelected"), Actor->IsSelected());
		});

		It(TEXT("selects the play world's counterpart in another of its levels, such as a streaming cell"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			const FTestPlaySession PlaySession(*Actor, Actor->GetActorInstanceGuid(), EPlayActorLevel::Added);
			GEditor->SelectNone(/*bNoteSelectionChange=*/false, /*bDeselectBSPSurfs=*/true);
			TestTrue(TEXT("Shown"), ShowLinkedActor(FSoftObjectPath(Actor)));
			TestTrue(TEXT("PlayActorSelected"), PlaySession.PlayActor->IsSelected());
			TestFalse(TEXT("EditorActorSelected"), Actor->IsSelected());
		});

		It(TEXT("selects the editor actor during a play session when only another actor has its name"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			const FTestPlaySession PlaySession(*Actor, FGuid::NewGuid());
			GEditor->SelectNone(/*bNoteSelectionChange=*/false, /*bDeselectBSPSurfs=*/true);
			TestTrue(TEXT("Shown"), ShowLinkedActor(FSoftObjectPath(Actor)));
			TestFalse(TEXT("OtherActorSelected"), PlaySession.PlayActor->IsSelected());
			TestTrue(TEXT("EditorActorSelected"), Actor->IsSelected());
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

	Describe(TEXT("GetBrowseToAssets"), [this]
	{
		const TCHAR* const MeshPath = TEXT("/Engine/BasicShapes/Cube.Cube");

		It(TEXT("finds the mesh an actor shows, as the Outliner's Browse to Asset does"), [this, MeshPath]
		{
			UStaticMesh* const Mesh = LoadObject<UStaticMesh>(nullptr, MeshPath);
			if (!TestNotNull(TEXT("Actor"), Actor) || !TestNotNull(TEXT("Mesh"), Mesh))
			{
				return;
			}
			Actor->GetStaticMeshComponent()->SetStaticMesh(Mesh);
			const TArray<FAssetData> Assets = GetBrowseToAssets(*Actor);
			TestTrue(TEXT("Mesh"), Assets.ContainsByPredicate([MeshPath](const FAssetData& Data) { return Data.GetObjectPathString() == MeshPath; }));
		});

		It(TEXT("leaves out a mesh that the Content Browser hides"), [this, MeshPath]
		{
			UStaticMesh* const Mesh = LoadObject<UStaticMesh>(nullptr, MeshPath);
			if (!TestNotNull(TEXT("Actor"), Actor) || !TestNotNull(TEXT("Mesh"), Mesh))
			{
				return;
			}
			Actor->GetStaticMeshComponent()->SetStaticMesh(Mesh);
			const TSharedRef<FPathPermissionList>& VisibleFolders = FAssetToolsModule::GetModule().Get().GetFolderPermissionList();
			const FName PermissionOwner(TEXT("AIAssistantActorLinkTest"));
			VisibleFolders->AddDenyListItem(PermissionOwner, TEXT("/Engine/BasicShapes"));
			ON_SCOPE_EXIT { VisibleFolders->RemoveDenyListItem(PermissionOwner, TEXT("/Engine/BasicShapes")); };
			TestTrue(TEXT("NoAssets"), GetBrowseToAssets(*Actor).IsEmpty());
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
			TestFalse(TEXT("OpensInContentBrowser"), Info->bOpensInContentBrowser);
		});

		It(TEXT("reports that an actor missing from the open level doesn't open in the Content Browser"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			const FSoftObjectPath Path(FSoftObjectPath(Actor).GetAssetPath(), TEXT("PersistentLevel.NoSuchActor"));
			const TOptional<FAssistantAssetInfo> Info = CreateEditorWebApplicationHostServices().GetAssetInfo(Path.ToString());
			if (TestTrue(TEXT("Found"), Info.IsSet()))
			{
				TestFalse(TEXT("OpensInContentBrowser"), Info->bOpensInContentBrowser);
			}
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
			TestTrue(TEXT("OpensInContentBrowser"), Info->bOpensInContentBrowser);
			TestFalse(TEXT("HiddenInContentBrowser"), Info->bHiddenInContentBrowser);
		});

		It(TEXT("reports that the Content Browser hides the level of an actor in a level that isn't open"), [this]
		{
			if (!TestTrue(TEXT("MapInRegistry"), IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(TEXT("/Engine/Maps/Entry.Entry"))).IsValid()))
			{
				return;
			}
			const TCHAR* const Folder = TEXT("/Engine/Maps");
			const TSharedRef<FPathPermissionList>& VisibleFolders =
				FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get().GetFolderPermissionList();
			const FName PermissionOwner(TEXT("AIAssistantActorLinkTest"));
			VisibleFolders->AddDenyListItem(PermissionOwner, Folder);
			ON_SCOPE_EXIT { VisibleFolders->RemoveDenyListItem(PermissionOwner, Folder); };

			const TOptional<FAssistantAssetInfo> Info =
				CreateEditorWebApplicationHostServices().GetAssetInfo(TEXT("/Engine/Maps/Entry.Entry:PersistentLevel.Torch_3"));
			if (TestTrue(TEXT("Found"), Info.IsSet()))
			{
				TestTrue(TEXT("HiddenInContentBrowser"), Info->bHiddenInContentBrowser);
				TestFalse(TEXT("OpensInContentBrowser"), Info->bOpensInContentBrowser);
			}
		});

		It(TEXT("names the actor links it answered when the editor's map changes"), [this]
		{
			if (!TestNotNull(TEXT("Actor"), Actor))
			{
				return;
			}
			const FString ActorLink = FSoftObjectPath(Actor).ToString();
			const FWebHostServices HostServices = CreateEditorWebApplicationHostServices();
			(void)HostServices.GetAssetInfo(ActorLink);
			(void)HostServices.GetAssetInfo(TEXT("/Engine/EngineMaterials/DefaultMaterial.DefaultMaterial"));
			TArray<FString> ChangedPaths;
			const TArray<UE::ToolsetRegistry::FDelegateHandleRaii> Subscriptions = HostServices.SubscribeToAssetInfoChanges(
				[&ChangedPaths](const TArray<FString>& Paths) { ChangedPaths.Append(Paths); });

			FEditorDelegates::MapChange.Broadcast(MapChangeEventFlags::Default);

			TestEqual(TEXT("ChangedPaths"), ChangedPaths, TArray<FString>{ ActorLink });
		});

		It(TEXT("reports that an actor opens in the Content Browser once the editor removes its level"), [this]
		{
			UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
			if (!TestNotNull(TEXT("EditorWorld"), EditorWorld))
			{
				return;
			}
			const FTestEditorSublevel Sublevel(*EditorWorld);
			FActorSpawnParameters SpawnParameters;
			SpawnParameters.OverrideLevel = Sublevel.Level;
			const AActor* SublevelActor = EditorWorld->SpawnActor<AStaticMeshActor>(SpawnParameters);
			if (!TestNotNull(TEXT("SublevelActor"), SublevelActor))
			{
				return;
			}
			const FString ActorLink = FSoftObjectPath(SublevelActor).ToString();
			const FWebHostServices HostServices = CreateEditorWebApplicationHostServices();
			const TOptional<FAssistantAssetInfo> OpenLevelInfo = HostServices.GetAssetInfo(ActorLink);
			if (!TestTrue(TEXT("OpenLevelInfo"), OpenLevelInfo.IsSet()) || !TestFalse(TEXT("OpensInContentBrowserWhileOpen"), OpenLevelInfo->bOpensInContentBrowser))
			{
				return;
			}
			TArray<bool> OpensInContentBrowser;
			const TArray<UE::ToolsetRegistry::FDelegateHandleRaii> Subscriptions = HostServices.SubscribeToAssetInfoChanges(
				[&HostServices, &OpensInContentBrowser](const TArray<FString>& Paths)
				{
					for (const FString& Path : Paths)
					{
						const TOptional<FAssistantAssetInfo> Info = HostServices.GetAssetInfo(Path);
						OpensInContentBrowser.Add(Info.IsSet() && Info->bOpensInContentBrowser);
					}
				});

			EditorWorld->RemoveLevel(Sublevel.Level);
			FWorldDelegates::LevelRemovedFromWorld.Broadcast(Sublevel.Level, EditorWorld);

			TestEqual(TEXT("OpensInContentBrowser"), OpensInContentBrowser, TArray<bool>{ true });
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
