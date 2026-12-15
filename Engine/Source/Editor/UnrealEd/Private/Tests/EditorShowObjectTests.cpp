// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "AssetDefinitionRegistry.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "ContentBrowserModule.h"
#include "Containers/Ticker.h"
#include "Curves/CurveFloat.h"
#include "Editor.h"
#include "EditorShowObject.h"
#include "Engine/Blueprint.h"
#include "Engine/World.h"
#include "Factories/BlueprintFactory.h"
#include "GameFramework/Actor.h"
#include "IContentBrowserSingleton.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/ScopeExit.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Tests/TestAssetSandbox.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"

namespace UE::Editor::Tests
{
	BEGIN_DEFINE_SPEC(FEditorShowObjectSpec, "Editor.ShowObject", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
		TUniquePtr<FTestAssetSandbox> Sandbox;

		// An unsaved curve asset in the sandbox. The asset registry finds it in memory.
		UCurveFloat* CreateFixtureAsset()
		{
			const FString Name = FTestAssetSandbox::UniqueName(TEXT("Curve_ShowObject"));
			UPackage* Package = CreatePackage(*(Sandbox->Folder() / Name));
			UCurveFloat* Curve = NewObject<UCurveFloat>(Package, *Name, RF_Public | RF_Standalone);
			FAssetRegistryModule::AssetCreated(Curve);
			return Curve;
		}

		// An unsaved Actor Blueprint in the sandbox. Creating it compiles it, so its generated
		// class and default object exist.
		UBlueprint* CreateFixtureBlueprint()
		{
			const FString Name = FTestAssetSandbox::UniqueName(TEXT("BP_ShowObject"));
			UPackage* Package = CreatePackage(*(Sandbox->Folder() / Name));
			UBlueprintFactory* Factory = NewObject<UBlueprintFactory>();
			Factory->ParentClass = AActor::StaticClass();
			UBlueprint* Blueprint = Cast<UBlueprint>(Factory->FactoryCreateNew(
				UBlueprint::StaticClass(), Package, *Name, RF_Public | RF_Standalone,
				/*Context=*/nullptr, GWarn));
			FAssetRegistryModule::AssetCreated(Blueprint);
			return Blueprint;
		}

		// Shows the link that MakeLink builds for a fixture Blueprint, and tests that the
		// Blueprint's editor opened.
		void TestOpensBlueprintEditor(TFunctionRef<FSoftObjectPath(const UBlueprint&)> MakeLink)
		{
			if (!CanShowEditorUI())
			{
				AddInfo(TEXT("Skipping: ShowObject requires an active editor UI."));
				return;
			}
			UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
			UBlueprint* Blueprint = CreateFixtureBlueprint();
			if (!TestNotNull(TEXT("Blueprint"), Blueprint) || !Blueprint
				|| !TestNotNull(TEXT("generated class"), Blueprint->GeneratedClass.Get()))
			{
				return;
			}
			ON_SCOPE_EXIT { Subsystem->CloseAllEditorsForAsset(Blueprint); };

			FString FailureReason;
			TestTrue(TEXT("shown"), ShowObject(MakeLink(*Blueprint), &FailureReason));
			TestEqual(TEXT("reason"), FailureReason, FString());
			TestNotNull(TEXT("editor opened"), Subsystem->FindEditorForAsset(Blueprint, false));
		}

		static bool CanShowEditorUI()
		{
			return !GIsBuildMachine && FApp::CanEverRender();
		}

		// The folders whose assets can be edited. A test denies one under PermissionOwner, and removes it again, to
		// stand in for content that can't be edited, such as cooked content.
		static FPathPermissionList& GetWritableFolders()
		{
			// Loaded by name, since UnrealEd doesn't link AssetTools.
			return *FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().GetWritableFolderPermissionList();
		}

		// The folders the Content Browser shows. A test denies one under PermissionOwner, and removes it again, to
		// stand in for content the Content Browser hides, such as Fortnite's own content in UEFN.
		static FPathPermissionList& GetVisibleFolders()
		{
			return *FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().GetFolderPermissionList();
		}

		const FName PermissionOwner = TEXT("EditorShowObjectSpec");

		// The Content Browser applies a sync's selection on a later tick, so this polls for it, then calls Done.
		void TestSelectedInContentBrowser(const FAssetData& Asset, const FDoneDelegate& Done)
		{
			const double Deadline = FPlatformTime::Seconds() + 5.0;
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this, Asset, Done, Deadline](float)
			{
				// Loaded by name, as UEditorEngine::SyncBrowserToObjects does, since UnrealEd doesn't link ContentBrowser.
				TArray<FAssetData> Selected;
				FModuleManager::LoadModuleChecked<FContentBrowserModule>("ContentBrowser").Get().GetSelectedAssets(Selected);
				const bool bSelected = Selected.Contains(Asset);
				if (!bSelected && FPlatformTime::Seconds() < Deadline)
				{
					return true;
				}
				TestTrue(TEXT("selected in the Content Browser"), bSelected);
				Done.Execute();
				return false;
			}));
		}
	END_DEFINE_SPEC(FEditorShowObjectSpec)

	void FEditorShowObjectSpec::Define()
	{
		BeforeEach([this]()
		{
			Sandbox = MakeUnique<FTestAssetSandbox>(TEXT("EditorShowObjectSpecTemp"));
		});

		AfterEach([this]()
		{
			Sandbox.Reset();
		});

		It(TEXT("fails for a path with no asset"), [this]()
		{
			FString FailureReason;
			TestFalse(TEXT("shown"), ShowObject(FSoftObjectPath(TEXT("/Game/EditorShowObjectTests/Missing.Missing")), &FailureReason));
			TestEqual(TEXT("reason"), FailureReason, FString(TEXT("Asset not found at path: /Game/EditorShowObjectTests/Missing.Missing")));
		});

		It(TEXT("fails for an object that is not in an asset"), [this]()
		{
			UCurveFloat* Transient = NewObject<UCurveFloat>(GetTransientPackage(), NAME_None, RF_Transient);
			ON_SCOPE_EXIT { Transient->MarkAsGarbage(); };
			FString FailureReason;
			TestFalse(TEXT("shown"), ShowObject(FSoftObjectPath(Transient), &FailureReason));
			TestTrue(TEXT("reason"), FailureReason.StartsWith(TEXT("Asset not found at path:")));
		});

		It(TEXT("fails for an asset that it reveals and that the Content Browser hides"), [this]()
		{
			UCurveFloat* Curve = CreateFixtureAsset();
			GetVisibleFolders().AddDenyListItem(PermissionOwner, Sandbox->Folder());
			ON_SCOPE_EXIT { GetVisibleFolders().RemoveDenyListItem(PermissionOwner, Sandbox->Folder()); };

			FString FailureReason;
			TestFalse(TEXT("shown"), ShowObject(FSoftObjectPath(Curve), &FailureReason));
			TestEqual(TEXT("reason"), FailureReason, TEXT("The Content Browser hides ") + FSoftObjectPath(Curve).ToString() + TEXT(", so it can't be shown to the user; refer to it by path instead."));
		});

		LatentIt(TEXT("reveals an asset in the Content Browser without opening its editor"), FTimespan::FromSeconds(10.0), [this](const FDoneDelegate& Done)
		{
			if (!CanShowEditorUI())
			{
				AddInfo(TEXT("Skipping: ShowObject requires an active editor UI."));
				Done.Execute();
				return;
			}
			UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
			UCurveFloat* Curve = CreateFixtureAsset();
			ON_SCOPE_EXIT { Subsystem->CloseAllEditorsForAsset(Curve); };

			TestTrue(TEXT("shown"), ShowObject(FSoftObjectPath(Curve)));
			TestNull(TEXT("no editor opened"), Subsystem->FindEditorForAsset(Curve, false));
			TestSelectedInContentBrowser(FAssetData(Curve), Done);
		});

		LatentIt(TEXT("reveals a map in the Content Browser for an object inside it, without loading it"), FTimespan::FromSeconds(10.0), [this](const FDoneDelegate& Done)
		{
			if (!CanShowEditorUI())
			{
				AddInfo(TEXT("Skipping: ShowObject requires an active editor UI."));
				Done.Execute();
				return;
			}
			const FSoftObjectPath MapPath(TEXT("/Engine/Maps/Templates/Template_Default.Template_Default"));
			const FAssetData MapData = IAssetRegistry::GetChecked().GetAssetByObjectPath(MapPath);
			if (!TestTrue(TEXT("map in registry"), MapData.IsValid()))
			{
				Done.Execute();
				return;
			}
			const UWorld* EditorWorld = GEditor->GetEditorWorldContext().World();
			const bool bMapWasLoaded = FindObject<UObject>(nullptr, *MapPath.ToString()) != nullptr;

			TestTrue(TEXT("shown"), ShowObject(FSoftObjectPath(MapPath.GetAssetPath(), TEXT("PersistentLevel.SomeActor"))));
			if (!bMapWasLoaded)
			{
				TestNull(TEXT("map still not loaded"), FindObject<UObject>(nullptr, *MapPath.ToString()));
			}
			TestTrue(TEXT("editor world unchanged"), GEditor->GetEditorWorldContext().World() == EditorWorld);
			// A map that isn't loaded can't have an editor open; one that is loaded must not have gained one.
			if (UObject* LoadedMap = FindObject<UObject>(nullptr, *MapPath.ToString()))
			{
				TestNull(TEXT("no editor opened"), GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->FindEditorForAsset(LoadedMap, false));
			}
			TestSelectedInContentBrowser(MapData, Done);
		});

		It(TEXT("opens the asset's editor and fails when the subobject is not in it"), [this]()
		{
			if (!CanShowEditorUI())
			{
				AddInfo(TEXT("Skipping: ShowObject requires an active editor UI."));
				return;
			}
			UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
			UCurveFloat* Curve = CreateFixtureAsset();
			ON_SCOPE_EXIT { Subsystem->CloseAllEditorsForAsset(Curve); };
			const FSoftObjectPath MissingSubobject(FSoftObjectPath(Curve).GetAssetPath(), TEXT("Missing"));

			FString FailureReason;
			TestFalse(TEXT("shown"), ShowObject(MissingSubobject, &FailureReason));
			TestEqual(TEXT("reason"), FailureReason, TEXT("Subobject not found, so only its asset is open: ") + MissingSubobject.ToString());
			TestNotNull(TEXT("editor opened"), Subsystem->FindEditorForAsset(Curve, false));
		});

		It(TEXT("opens a Blueprint's editor for a link to the Blueprint"), [this]()
		{
			TestOpensBlueprintEditor([](const UBlueprint& Blueprint)
			{
				return FSoftObjectPath(&Blueprint);
			});
		});

		It(TEXT("opens a Blueprint's editor for a link to its generated class"), [this]()
		{
			// The fixture's class is loaded, so the registry maps it to its Blueprint. The class
			// default object test covers finding a Blueprint from its class's name.
			TestOpensBlueprintEditor([](const UBlueprint& Blueprint)
			{
				return FSoftObjectPath(Blueprint.GeneratedClass);
			});
		});

		It(TEXT("opens a Blueprint's editor for a link to its class default object"), [this]()
		{
			TestOpensBlueprintEditor([](const UBlueprint& Blueprint)
			{
				return FSoftObjectPath(Blueprint.GeneratedClass->GetDefaultObject());
			});
		});

		It(TEXT("opens a Blueprint's editor and fails when its default object has no such subobject"),
			[this]()
		{
			if (!CanShowEditorUI())
			{
				AddInfo(TEXT("Skipping: ShowObject requires an active editor UI."));
				return;
			}
			UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
			UBlueprint* Blueprint = CreateFixtureBlueprint();
			if (!TestNotNull(TEXT("Blueprint"), Blueprint) || !Blueprint
				|| !TestNotNull(TEXT("generated class"), Blueprint->GeneratedClass.Get()))
			{
				return;
			}
			ON_SCOPE_EXIT { Subsystem->CloseAllEditorsForAsset(Blueprint); };
			const FSoftObjectPath MissingSubobject(
				FSoftObjectPath(Blueprint->GeneratedClass->GetDefaultObject()).GetAssetPath(),
				TEXT("Missing"));

			FString FailureReason;
			TestFalse(TEXT("shown"), ShowObject(MissingSubobject, &FailureReason));
			TestEqual(TEXT("reason"), FailureReason,
				TEXT("Subobject not found, so only its asset is open: ") + MissingSubobject.ToString());
			TestNotNull(TEXT("editor opened"), Subsystem->FindEditorForAsset(Blueprint, false));
		});

		It(TEXT("fails for a native class and its default object, which have no editor"), [this]()
		{
			const FString NoEditorSuffix = TEXT(" is part of a native class, which has no editor.");
			FString FailureReason;
			TestFalse(TEXT("class shown"),
				ShowObject(FSoftObjectPath(AActor::StaticClass()), &FailureReason));
			TestEqual(TEXT("class reason"), FailureReason,
				TEXT("/Script/Engine.Actor") + NoEditorSuffix);
			TestFalse(TEXT("default object shown"),
				ShowObject(FSoftObjectPath(GetDefault<AActor>()), &FailureReason));
			TestEqual(TEXT("default object reason"), FailureReason,
				TEXT("/Script/Engine.Default__Actor") + NoEditorSuffix);
		});

		Describe(TEXT("ShowsObjectInContentBrowser"), [this]()
		{
			It(TEXT("is true for an asset that is revealed rather than opened"), [this]()
			{
				TestTrue(TEXT("in Content Browser"), ShowsObjectInContentBrowser(FSoftObjectPath(CreateFixtureAsset())));
			});

			It(TEXT("is true for an object inside a map, without loading the map"), [this]()
			{
				const FSoftObjectPath MapPath(TEXT("/Engine/Maps/Templates/Template_Default.Template_Default"));
				if (!TestTrue(TEXT("map in registry"), IAssetRegistry::GetChecked().GetAssetByObjectPath(MapPath).IsValid()))
				{
					return;
				}
				const bool bMapWasLoaded = FindObject<UObject>(nullptr, *MapPath.ToString()) != nullptr;

				TestTrue(TEXT("in Content Browser"),
					ShowsObjectInContentBrowser(FSoftObjectPath(MapPath.GetAssetPath(), TEXT("PersistentLevel.SomeActor"))));
				if (!bMapWasLoaded)
				{
					TestNull(TEXT("map still not loaded"), FindObject<UObject>(nullptr, *MapPath.ToString()));
				}
				else
				{
					AddInfo(TEXT("Skipped the not-loaded check: the map was already loaded."));
				}
			});

			It(TEXT("is false for an object inside an asset that opens its editor"), [this]()
			{
				const FSoftObjectPath Subobject(FSoftObjectPath(CreateFixtureAsset()).GetAssetPath(), TEXT("Missing"));
				TestFalse(TEXT("in Content Browser"), ShowsObjectInContentBrowser(Subobject));
			});

			It(TEXT("is false for a Blueprint, its generated class and its class default object"), [this]()
			{
				UBlueprint* Blueprint = CreateFixtureBlueprint();
				if (!TestNotNull(TEXT("Blueprint"), Blueprint) || !Blueprint
					|| !TestNotNull(TEXT("generated class"), Blueprint->GeneratedClass.Get()))
				{
					return;
				}
				TestFalse(TEXT("Blueprint"), ShowsObjectInContentBrowser(FSoftObjectPath(Blueprint)));
				TestFalse(TEXT("generated class"), ShowsObjectInContentBrowser(FSoftObjectPath(Blueprint->GeneratedClass)));
				TestFalse(TEXT("class default object"),
					ShowsObjectInContentBrowser(FSoftObjectPath(Blueprint->GeneratedClass->GetDefaultObject())));
			});

			It(TEXT("is false for an asset that the Content Browser hides"), [this]()
			{
				UCurveFloat* Curve = CreateFixtureAsset();
				GetVisibleFolders().AddDenyListItem(PermissionOwner, Sandbox->Folder());
				ON_SCOPE_EXIT { GetVisibleFolders().RemoveDenyListItem(PermissionOwner, Sandbox->Folder()); };

				TestFalse(TEXT("in the Content Browser"), ShowsObjectInContentBrowser(FSoftObjectPath(Curve)));
			});

			It(TEXT("is false for a path with no asset and for a native class"), [this]()
			{
				TestFalse(TEXT("no asset"), ShowsObjectInContentBrowser(FSoftObjectPath(TEXT("/Game/EditorShowObjectTests/Missing.Missing"))));
				TestFalse(TEXT("native class"), ShowsObjectInContentBrowser(FSoftObjectPath(AActor::StaticClass())));
			});
		});

		Describe(TEXT("RevealObjectInContentBrowser"), [this]()
		{
			It(TEXT("fails for an asset that the Content Browser hides"), [this]()
			{
				UCurveFloat* Curve = CreateFixtureAsset();
				GetVisibleFolders().AddDenyListItem(PermissionOwner, Sandbox->Folder());
				ON_SCOPE_EXIT { GetVisibleFolders().RemoveDenyListItem(PermissionOwner, Sandbox->Folder()); };

				FString FailureReason;
				TestFalse(TEXT("revealed"), RevealObjectInContentBrowser(FSoftObjectPath(Curve), &FailureReason));
				TestEqual(TEXT("reason"), FailureReason, TEXT("The Content Browser hides ") + FSoftObjectPath(Curve).ToString() + TEXT(", so it can't be shown to the user; refer to it by path instead."));
			});

			It(TEXT("fails for a path with no asset and for a native class"), [this]()
			{
				FString FailureReason;
				TestFalse(TEXT("no asset"), RevealObjectInContentBrowser(FSoftObjectPath(TEXT("/Game/EditorShowObjectTests/Missing.Missing")), &FailureReason));
				TestEqual(TEXT("no asset reason"), FailureReason, FString(TEXT("Asset not found at path: /Game/EditorShowObjectTests/Missing.Missing")));
				TestFalse(TEXT("native class"), RevealObjectInContentBrowser(FSoftObjectPath(AActor::StaticClass()), &FailureReason));
				TestEqual(TEXT("native class reason"), FailureReason, FString(TEXT("/Script/Engine.Actor is part of a native class, which has no editor.")));
			});

			LatentIt(TEXT("reveals a Blueprint without opening its editor"), FTimespan::FromSeconds(10.0), [this](const FDoneDelegate& Done)
			{
				if (!CanShowEditorUI())
				{
					AddInfo(TEXT("Skipping: revealing requires an active editor UI."));
					Done.Execute();
					return;
				}
				UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
				UBlueprint* Blueprint = CreateFixtureBlueprint();
				if (!TestNotNull(TEXT("Blueprint"), Blueprint) || !Blueprint
					|| !TestNotNull(TEXT("generated class"), Blueprint->GeneratedClass.Get()))
				{
					Done.Execute();
					return;
				}
				ON_SCOPE_EXIT { Subsystem->CloseAllEditorsForAsset(Blueprint); };

				TestTrue(TEXT("revealed"), RevealObjectInContentBrowser(FSoftObjectPath(Blueprint->GeneratedClass->GetDefaultObject())));
				TestNull(TEXT("no editor opened"), Subsystem->FindEditorForAsset(Blueprint, false));
				TestSelectedInContentBrowser(FAssetData(Blueprint), Done);
			});

			LatentIt(TEXT("reveals the asset an object is inside without opening its editor"), FTimespan::FromSeconds(10.0), [this](const FDoneDelegate& Done)
			{
				if (!CanShowEditorUI())
				{
					AddInfo(TEXT("Skipping: revealing requires an active editor UI."));
					Done.Execute();
					return;
				}
				UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
				UCurveFloat* Curve = CreateFixtureAsset();
				ON_SCOPE_EXIT { Subsystem->CloseAllEditorsForAsset(Curve); };

				TestTrue(TEXT("revealed"), RevealObjectInContentBrowser(FSoftObjectPath(FSoftObjectPath(Curve).GetAssetPath(), TEXT("Missing"))));
				TestNull(TEXT("no editor opened"), Subsystem->FindEditorForAsset(Curve, false));
				TestSelectedInContentBrowser(FAssetData(Curve), Done);
			});
		});

		Describe(TEXT("OpenObjectEditor"), [this]()
		{
			It(TEXT("fails for a path with no asset and for a native class"), [this]()
			{
				FString FailureReason;
				TestFalse(TEXT("no asset"), OpenObjectEditor(FSoftObjectPath(TEXT("/Game/EditorShowObjectTests/Missing.Missing")), &FailureReason));
				TestEqual(TEXT("no asset reason"), FailureReason, FString(TEXT("Asset not found at path: /Game/EditorShowObjectTests/Missing.Missing")));
				TestFalse(TEXT("native class"), OpenObjectEditor(FSoftObjectPath(AActor::StaticClass()), &FailureReason));
				TestEqual(TEXT("native class reason"), FailureReason, FString(TEXT("/Script/Engine.Actor is part of a native class, which has no editor.")));
			});

			It(TEXT("opens the editor of an asset that ShowObject only reveals"), [this]()
			{
				if (!CanShowEditorUI())
				{
					AddInfo(TEXT("Skipping: opening requires an active editor UI."));
					return;
				}
				UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
				UCurveFloat* Curve = CreateFixtureAsset();
				ON_SCOPE_EXIT { Subsystem->CloseAllEditorsForAsset(Curve); };

				FString FailureReason;
				TestTrue(TEXT("opened"), OpenObjectEditor(FSoftObjectPath(Curve), &FailureReason));
				TestEqual(TEXT("reason"), FailureReason, FString());
				const IAssetEditorInstance* Editor = Subsystem->FindEditorForAsset(Curve, false);
				if (TestNotNull(TEXT("editor opened"), Editor))
				{
					TestTrue(TEXT("opened to edit"), Editor->GetOpenMethod() == EAssetOpenMethod::Edit);
				}
			});

			It(TEXT("opens read-only an asset that can't be edited and whose type can be viewed"), [this]()
			{
				if (!CanShowEditorUI())
				{
					AddInfo(TEXT("Skipping: opening requires an active editor UI."));
					return;
				}
				UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
				UObject* Texture = FSoftObjectPath(TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture")).TryLoad();
				if (!TestNotNull(TEXT("texture"), Texture))
				{
					return;
				}
				// The editor a user has open for the shared texture would be focused, and must not be closed.
				if (Subsystem->FindEditorForAsset(Texture, /*bFocusIfOpen=*/false))
				{
					AddInfo(TEXT("Skipping: an editor is already open for the texture."));
					return;
				}
				const FString TexturePackage = Texture->GetPackage()->GetName();
				GetWritableFolders().AddDenyListItem(PermissionOwner, TexturePackage);
				ON_SCOPE_EXIT
				{
					Subsystem->CloseAllEditorsForAsset(Texture);
					GetWritableFolders().RemoveDenyListItem(PermissionOwner, TexturePackage);
				};

				TestTrue(TEXT("opened"), OpenObjectEditor(FSoftObjectPath(Texture)));
				const IAssetEditorInstance* Editor = Subsystem->FindEditorForAsset(Texture, false);
				if (TestNotNull(TEXT("editor opened"), Editor))
				{
					TestTrue(TEXT("opened read-only"), Editor->GetOpenMethod() == EAssetOpenMethod::View);
				}
			});

			It(TEXT("opens the editor of an asset that the Content Browser hides"), [this]()
			{
				if (!CanShowEditorUI())
				{
					AddInfo(TEXT("Skipping: opening requires an active editor UI."));
					return;
				}
				UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
				UCurveFloat* Curve = CreateFixtureAsset();
				GetVisibleFolders().AddDenyListItem(PermissionOwner, Sandbox->Folder());
				ON_SCOPE_EXIT
				{
					Subsystem->CloseAllEditorsForAsset(Curve);
					GetVisibleFolders().RemoveDenyListItem(PermissionOwner, Sandbox->Folder());
				};

				TestTrue(TEXT("opened"), OpenObjectEditor(FSoftObjectPath(Curve)));
				TestNotNull(TEXT("editor opened"), Subsystem->FindEditorForAsset(Curve, false));
			});

			It(TEXT("fails for an asset that can't be opened and that the Content Browser hides"), [this]()
			{
				if (!CanShowEditorUI())
				{
					AddInfo(TEXT("Skipping: opening requires an active editor UI."));
					return;
				}
				UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
				UCurveFloat* Curve = CreateFixtureAsset();
				GetWritableFolders().AddDenyListItem(PermissionOwner, Sandbox->Folder());
				GetVisibleFolders().AddDenyListItem(PermissionOwner, Sandbox->Folder());
				ON_SCOPE_EXIT
				{
					Subsystem->CloseAllEditorsForAsset(Curve);
					GetVisibleFolders().RemoveDenyListItem(PermissionOwner, Sandbox->Folder());
					GetWritableFolders().RemoveDenyListItem(PermissionOwner, Sandbox->Folder());
				};

				FString FailureReason;
				TestFalse(TEXT("opened or revealed"), OpenObjectEditor(FSoftObjectPath(Curve), &FailureReason));
				TestEqual(TEXT("reason"), FailureReason, TEXT("The Content Browser hides ") + FSoftObjectPath(Curve).ToString() + TEXT(", so it can't be shown to the user; refer to it by path instead."));
				TestNull(TEXT("no editor opened"), Subsystem->FindEditorForAsset(Curve, false));
			});

			LatentIt(TEXT("reveals in the Content Browser an asset that can't be edited and whose type can't be viewed"), FTimespan::FromSeconds(10.0), [this](const FDoneDelegate& Done)
			{
				if (!CanShowEditorUI())
				{
					AddInfo(TEXT("Skipping: opening requires an active editor UI."));
					Done.Execute();
					return;
				}
				UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
				UCurveFloat* Curve = CreateFixtureAsset();
				GetWritableFolders().AddDenyListItem(PermissionOwner, Sandbox->Folder());
				ON_SCOPE_EXIT
				{
					Subsystem->CloseAllEditorsForAsset(Curve);
					GetWritableFolders().RemoveDenyListItem(PermissionOwner, Sandbox->Folder());
				};

				TestTrue(TEXT("revealed"), OpenObjectEditor(FSoftObjectPath(Curve)));
				TestNull(TEXT("no editor opened"), Subsystem->FindEditorForAsset(Curve, false));
				TestSelectedInContentBrowser(FAssetData(Curve), Done);
			});

			It(TEXT("opens the asset's editor and fails when the subobject is not in it"), [this]()
			{
				if (!CanShowEditorUI())
				{
					AddInfo(TEXT("Skipping: opening requires an active editor UI."));
					return;
				}
				UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
				UCurveFloat* Curve = CreateFixtureAsset();
				ON_SCOPE_EXIT { Subsystem->CloseAllEditorsForAsset(Curve); };
				const FSoftObjectPath MissingSubobject(FSoftObjectPath(Curve).GetAssetPath(), TEXT("Missing"));

				FString FailureReason;
				TestFalse(TEXT("opened"), OpenObjectEditor(MissingSubobject, &FailureReason));
				TestEqual(TEXT("reason"), FailureReason, TEXT("Subobject not found, so only its asset is open: ") + MissingSubobject.ToString());
				TestNotNull(TEXT("editor opened"), Subsystem->FindEditorForAsset(Curve, false));
			});

			It(TEXT("opens a Blueprint's editor for a link to its class default object"), [this]()
			{
				if (!CanShowEditorUI())
				{
					AddInfo(TEXT("Skipping: opening requires an active editor UI."));
					return;
				}
				UAssetEditorSubsystem* Subsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
				UBlueprint* Blueprint = CreateFixtureBlueprint();
				if (!TestNotNull(TEXT("Blueprint"), Blueprint) || !Blueprint
					|| !TestNotNull(TEXT("generated class"), Blueprint->GeneratedClass.Get()))
				{
					return;
				}
				ON_SCOPE_EXIT { Subsystem->CloseAllEditorsForAsset(Blueprint); };

				TestTrue(TEXT("opened"), OpenObjectEditor(FSoftObjectPath(Blueprint->GeneratedClass->GetDefaultObject())));
				TestNotNull(TEXT("editor opened"), Subsystem->FindEditorForAsset(Blueprint, false));
			});

			LatentIt(TEXT("reveals a map in the Content Browser for a link to it, without loading it"), FTimespan::FromSeconds(10.0), [this](const FDoneDelegate& Done)
			{
				if (!CanShowEditorUI())
				{
					AddInfo(TEXT("Skipping: revealing requires an active editor UI."));
					Done.Execute();
					return;
				}
				const FSoftObjectPath MapPath(TEXT("/Engine/Maps/Templates/Template_Default.Template_Default"));
				const FAssetData MapData = IAssetRegistry::GetChecked().GetAssetByObjectPath(MapPath);
				if (!TestTrue(TEXT("map in registry"), MapData.IsValid()))
				{
					Done.Execute();
					return;
				}
				const UWorld* EditorWorld = GEditor->GetEditorWorldContext().World();
				const bool bMapWasLoaded = FindObject<UObject>(nullptr, *MapPath.ToString()) != nullptr;
				// An earlier test can leave the map selected, which would pass the selection check without a reveal.
				GEditor->SyncBrowserToObject(FAssetData(CreateFixtureAsset()));

				TestTrue(TEXT("revealed"), OpenObjectEditor(MapPath));
				if (!bMapWasLoaded)
				{
					TestNull(TEXT("map still not loaded"), FindObject<UObject>(nullptr, *MapPath.ToString()));
				}
				TestTrue(TEXT("editor world unchanged"), GEditor->GetEditorWorldContext().World() == EditorWorld);
				TestSelectedInContentBrowser(MapData, Done);
			});
		});

		Describe(TEXT("GetObjectEditorName"), [this]()
		{
			It(TEXT("names an asset's type as its asset definition does"), [this]()
			{
				const FSoftObjectPath MaterialPath(TEXT("/Engine/EngineMaterials/WorldGridMaterial.WorldGridMaterial"));
				const FAssetData MaterialData = IAssetRegistry::GetChecked().GetAssetByObjectPath(MaterialPath);
				const UAssetDefinition* Definition = UAssetDefinitionRegistry::Get()->GetAssetDefinitionForAsset(MaterialData);
				if (!TestNotNull(TEXT("material definition"), Definition))
				{
					return;
				}

				const TOptional<FText> Name = GetObjectEditorName(MaterialPath);
				if (TestTrue(TEXT("named"), Name.IsSet()))
				{
					TestEqual(TEXT("name"), Name->ToString(), Definition->GetAssetDisplayName().ToString());
					TestFalse(TEXT("name not empty"), Name->IsEmpty());
				}
			});

			It(TEXT("is unset for a map, for a path with no asset and for a native class"), [this]()
			{
				const FSoftObjectPath MapPath(TEXT("/Engine/Maps/Templates/Template_Default.Template_Default"));
				if (TestTrue(TEXT("map in registry"), IAssetRegistry::GetChecked().GetAssetByObjectPath(MapPath).IsValid()))
				{
					TestFalse(TEXT("map"), GetObjectEditorName(MapPath).IsSet());
				}
				TestFalse(TEXT("no asset"), GetObjectEditorName(FSoftObjectPath(TEXT("/Game/EditorShowObjectTests/Missing.Missing"))).IsSet());
				TestFalse(TEXT("native class"), GetObjectEditorName(FSoftObjectPath(AActor::StaticClass())).IsSet());
			});
		});
	}
}

#endif // WITH_AUTOMATION_TESTS
