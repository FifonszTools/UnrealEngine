// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetDeleteModel.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Assets/AssetTypes.h"
#include "Containers/UnrealString.h"
#include "Editor/EditorEngineDelegates.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Entity.h"  // verse::entity::StaticClass(), for the CDO cases
#include "EntityPrefab.h"
#include "EntityTypeRegistry.h"
#include "IAssetTools.h"
#include "LevelEntity.h"      // verse::level_entity: @hide_in_editor, the engine-internal base case
#include "Math/Transform.h"
#include "MeshEntityComponent.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "Misc/ScopeExit.h"
#include "SceneGraph/SceneGraphEditorSubsystem.h"
#include "SceneGraph/Scripting/SceneGraphScripting.h"
#include "SceneGraph/Scripting/SceneGraphScriptingPrefabs.h"
#include "SimulationEntity.h" // verse::simulation_entity: hidden, yet an offered prefab base
#include "SphereLightEntityComponent.h"
#include "SVerseClassCombo.h"  // FVerseClassComboEntry, the entity type registry's list entries
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SceneGraphEditorSubsystemTestUtils.h"
#include "UObject/OverridableManager.h"
#include "UObject/Package.h"
#include "UObject/PropertyVisitor.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::SceneGraphEditorSubsystem::Tests
{
	// A folder of the project's own, resolved by the subsystem. It can't be /Temp: that root is
	// read-only, and the subsystem refuses to create assets there. Nothing here is ever saved.
	const FString PrefabScratchFolder = TEXT("SceneGraphEditorSubsystemSpec");

	const FString PrefabScratchNamePrefix = TEXT("SceneGraphEditorSubsystemSpec_");
}

BEGIN_DEFINE_SPEC(
	FSceneGraphEditorSubsystemPrefabSpec,
	TEXT("AIAssistant.Toolsets.SceneGraph.Prefabs"),
	UE::SceneGraphEditorSubsystem::Tests::TestFlags)

	void ExpectNoException()
	{
		check(RaisedErrors.IsValid());
		TestEqual(TEXT("Error"), *RaisedErrors->GetErrors(), TEXT(""));
		// Recreate (not Reset/destroy) so multi-cycle tests can keep capturing.
		RaisedErrors = MakeUnique<UE::SceneGraphEditorSubsystem::Tests::FRaisedErrors>();
	}

	FString ExpectRaise(const FString& ErrorMessage, TFunctionRef<void()> Call)
	{
		check(RaisedErrors.IsValid());
		AddExpectedMessagePlain(ErrorMessage, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		RaisedErrors->CaptureErrorsIn(Call);
		const FString Raised = RaisedErrors->GetErrors();
		TestTrue(*FString::Printf(TEXT("Error contains '%s'"), *ErrorMessage), Raised.Contains(ErrorMessage));
		RaisedErrors = MakeUnique<UE::SceneGraphEditorSubsystem::Tests::FRaisedErrors>();
		return Raised;
	}

	// A name no asset can already be using, so the collision pre-check never fires by accident.
	// Digits, not Short: Short GUIDs can contain '-', which prefab names (Verse identifiers) don't allow.
	FString UniqueAssetName() const
	{
		return FString::Printf(TEXT("%s%s"), *UE::SceneGraphEditorSubsystem::Tests::PrefabScratchNamePrefix,
			*FGuid::NewGuid().ToString(EGuidFormats::Digits));
	}

	// Creates a scratch prefab through the subsystem itself; the returned Prefab is null on failure.
	// The caller asserts via ExpectNoException and cleans up with DeleteScratchPrefab.
	FSceneGraphPrefabInfo CreateScratchPrefab()
	{
		check(RaisedErrors.IsValid());
		FSceneGraphPrefabInfo Info;
		const FString AssetName = UniqueAssetName();
		RaisedErrors->CaptureErrorsIn([this, &Info, &AssetName]()
		{
			Info = Subsystem->CreatePrefab(UE::SceneGraphEditorSubsystem::Tests::PrefabScratchFolder, AssetName);
		});
		return Info;
	}

	// Places an entity of the given class in the editor world - a prefab instance when the class is a
	// prefab's generated class, and a plain entity otherwise. Null on failure; the caller asserts via
	// ExpectNoException.
	UBaseEntity* PlaceScratchEntity(TSubclassOf<UBaseEntity> EntityClass, UBaseEntity* ParentEntity = nullptr)
	{
		check(RaisedErrors.IsValid());
		FSceneGraphEntityInfo Placed;
		RaisedErrors->CaptureErrorsIn([this, &Placed, &EntityClass, ParentEntity]()
		{
			Placed = Subsystem->CreateEntity(
				EntityClass, FTransform::Identity, TEXT("SceneGraphEditorSubsystemSpecEntity"), ParentEntity);
		});
		return Placed.Entity;
	}

	void DeleteScratchEntity(UBaseEntity* Entity)
	{
		if (!Entity)
		{
			return;
		}
		check(RaisedErrors.IsValid());
		RaisedErrors->CaptureErrorsIn([this, Entity]() { Subsystem->DeleteEntity(Entity); });
	}

	void DeleteScratchPrefab(UEntityPrefab* Prefab)
	{
		if (!Prefab)
		{
			return;
		}
		// The asset was never saved: drop the references that keep it alive and the package's dirty
		// flag, so it can be collected and can't prompt a save in an interactive editor run.
		Prefab->ClearFlags(RF_Public | RF_Standalone);
		Prefab->GetPackage()->SetDirtyFlag(false);
	}

	// The text display component and its first editable struct property with an editable member, its color. One known
	// engine component rather than a scan of every offered class: touching some classes' reflection logs warnings.
	UClass* FindComponentClassWithEditableStructMember(const FStructProperty*& OutStructProperty, const FProperty*& OutMemberProperty)
	{
		UClass* Class = FindObject<UClass>(verse::sphere_light_component::StaticClass()->GetOutermost(), TEXT("text_display_component"));
		for (TFieldIterator<FStructProperty> StructIt(Class); StructIt; ++StructIt)
		{
			// A natively serialized struct is overridden as a whole, so its members never get a node of their own.
			if (!StructIt->HasAllPropertyFlags(CPF_Edit) || StructIt->HasAnyPropertyFlags(CPF_EditConst) || StructIt->Struct->UseNativeSerialization())
			{
				continue;
			}
			for (TFieldIterator<FProperty> MemberIt(StructIt->Struct); MemberIt; ++MemberIt)
			{
				if (MemberIt->HasAllPropertyFlags(CPF_Edit) && !MemberIt->HasAnyPropertyFlags(CPF_EditConst))
				{
					OutStructProperty = *StructIt;
					OutMemberProperty = *MemberIt;
					return Class;
				}
			}
		}
		return nullptr;
	}

	// Every scratch prefab still in memory. The create tools build the asset before the steps
	// that can still raise, so a late failure returns nothing while the asset stays behind.
	void DeleteScratchPrefabs()
	{
		for (TObjectIterator<UEntityPrefab> It; It; ++It)
		{
			if (It->GetName().StartsWith(UE::SceneGraphEditorSubsystem::Tests::PrefabScratchNamePrefix))
			{
				DeleteScratchPrefab(*It);
			}
		}
	}

private:
	TUniquePtr<UE::SceneGraphEditorSubsystem::Tests::FRaisedErrors> RaisedErrors;
	TUniquePtr<UE::SceneGraphEditorSubsystem::Tests::FScopedLevelDirtyFlag> LevelDirtyFlag;
	USceneGraphEditorSubsystem* Subsystem = nullptr;

END_DEFINE_SPEC(FSceneGraphEditorSubsystemPrefabSpec)

void FSceneGraphEditorSubsystemPrefabSpec::Define()
{
	using UE::SceneGraphEditorSubsystem::Tests::PrefabScratchFolder;

	BeforeEach([this]()
	{
		Subsystem = UE::SceneGraphEditorSubsystem::Tests::GetSubsystem();
		check(Subsystem);
		RaisedErrors = MakeUnique<UE::SceneGraphEditorSubsystem::Tests::FRaisedErrors>();
		LevelDirtyFlag = MakeUnique<UE::SceneGraphEditorSubsystem::Tests::FScopedLevelDirtyFlag>();
	});

	AfterEach([this]()
	{
		DeleteScratchPrefabs();
		LevelDirtyFlag.Reset();
		if (RaisedErrors.IsValid())
		{
			ExpectNoException();
		}
	});

	Describe(TEXT("CreatePrefab"), [this]()
	{
		It(TEXT("Creates an empty prefab with a generated class and a root entity"), [this]()
		{
			const FSceneGraphPrefabInfo Info = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Info.Prefab); };
			ExpectNoException();
			TestNotNull(TEXT("A prefab asset was created"), Info.Prefab.Get());
			if (!Info.Prefab)
			{
				return;
			}
			TestEqual(TEXT("Name is the asset's name"), Info.Name, Info.Prefab->GetName());
			TestNotNull(TEXT("Instances can be placed from the generated class"), Info.GeneratedClass.Get());
			TestNotNull(TEXT("The prefab's contents are reachable as an entity"), Info.RootEntity.Get());
			TestSamePtr(TEXT("ParentClass is the entity base"), Info.ParentClass.Get(), verse::entity::StaticClass());
		});

		It(TEXT("Creates a prefab deriving from another entity class, and reports the parent"), [this]()
		{
			// Another prefab's generated class is the entity class a creator most often derives from,
			// and unlike a native class it is guaranteed not to be the entity base.
			const FSceneGraphPrefabInfo Base = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Base.Prefab); };
			ExpectNoException();
			if (!Base.Prefab || !Base.GeneratedClass)
			{
				return;
			}

			FSceneGraphPrefabInfo Derived;
			ON_SCOPE_EXIT { DeleteScratchPrefab(Derived.Prefab); };
			const FString AssetName = UniqueAssetName();
			RaisedErrors->CaptureErrorsIn([this, &Derived, &AssetName, &Base]()
			{
				Derived = Subsystem->CreatePrefab(PrefabScratchFolder, AssetName, Base.GeneratedClass);
			});
			ExpectNoException();
			TestNotNull(TEXT("A derived prefab asset was created"), Derived.Prefab.Get());
			TestSamePtr(TEXT("The parent class is reported"),
				Derived.ParentClass.Get(), Base.GeneratedClass.Get());
		});

		It(TEXT("Creates a simulation prefab from the simulation entity base"), [this]()
		{
			// simulation_entity is hidden but is what the editor's Simulation Prefab factory derives from,
			// so it is the one hidden class the parent-class rule lets through.
			FSceneGraphPrefabInfo Info;
			ON_SCOPE_EXIT { DeleteScratchPrefab(Info.Prefab); };
			const FString AssetName = UniqueAssetName();
			RaisedErrors->CaptureErrorsIn([this, &Info, &AssetName]()
			{
				Info = Subsystem->CreatePrefab(PrefabScratchFolder, AssetName,
					verse::simulation_entity::StaticClass());
			});
			ExpectNoException();
			TestNotNull(TEXT("A simulation prefab asset was created"), Info.Prefab.Get());
			TestSamePtr(TEXT("The simulation entity base is reported"),
				Info.ParentClass.Get(), verse::simulation_entity::StaticClass());
		});

		It(TEXT("Raises on an engine-internal entity class as the prefab base"), [this]()
		{
			// A prefab class does not inherit its base's hidden flags, so deriving from one would produce
			// a placeable stand-in for a class the editor does not offer.
			TGuardValue<bool> DisallowLevelEntityPrefabs(UE::LevelEntityStatics::bAllowLevelEntityPrefabs, false);
			const FString AssetName = UniqueAssetName();
			ExpectRaise(TEXT("engine-internal entity class"), [this, &AssetName]()
			{
				Subsystem->CreatePrefab(PrefabScratchFolder, AssetName,
					verse::level_entity::StaticClass());
			});
		});

		It(TEXT("Creates a level prefab from the level entity base when level entity prefabs are allowed"), [this]()
		{
			// The class lists never offer the resulting level prefab, so the base is safe to accept here.
			TGuardValue<bool> AllowLevelEntityPrefabs(UE::LevelEntityStatics::bAllowLevelEntityPrefabs, true);
			FSceneGraphPrefabInfo Info;
			ON_SCOPE_EXIT { DeleteScratchPrefab(Info.Prefab); };
			const FString AssetName = UniqueAssetName();
			RaisedErrors->CaptureErrorsIn([this, &Info, &AssetName]()
			{
				Info = Subsystem->CreatePrefab(PrefabScratchFolder, AssetName,
					verse::level_entity::StaticClass());
			});
			ExpectNoException();
			TestNotNull(TEXT("A level prefab asset was created"), Info.Prefab.Get());
			TestSamePtr(TEXT("The level entity base is reported"),
				Info.ParentClass.Get(), verse::level_entity::StaticClass());
		});

		It(TEXT("Raises on a level prefab class as an entity class"), [this]()
		{
			// Level prefabs are created through the base, but an instance of one may only replace a level's level_entity.
			TGuardValue<bool> AllowLevelEntityPrefabs(UE::LevelEntityStatics::bAllowLevelEntityPrefabs, true);
			FSceneGraphPrefabInfo Info;
			ON_SCOPE_EXIT { DeleteScratchPrefab(Info.Prefab); };
			const FString AssetName = UniqueAssetName();
			RaisedErrors->CaptureErrorsIn([this, &Info, &AssetName]()
			{
				Info = Subsystem->CreatePrefab(PrefabScratchFolder, AssetName,
					verse::level_entity::StaticClass());
			});
			ExpectNoException();
			if (!TestNotNull(TEXT("A level prefab asset was created"), Info.Prefab.Get()))
			{
				return;
			}

			ExpectRaise(TEXT("is a level prefab class"), [this, &Info]()
			{
				Subsystem->CreateEntity(Info.Prefab->GeneratedClass.Get(), FTransform::Identity, FString());
			});
		});

		It(TEXT("Keeps a level prefab class out of the entity type registry"), [this]()
		{
			// The registry feeds every entity class list in the editor: Add Entity, Replace With Prefab, Place Actors and
			// the prefab parent picker. A level prefab is not hidden like its base, so the registry excludes it by type.
			// A plain prefab made the same way proves the list was rebuilt, so the level prefab's absence is not a stale list.
			TGuardValue<bool> AllowLevelEntityPrefabs(UE::LevelEntityStatics::bAllowLevelEntityPrefabs, true);
			FSceneGraphPrefabInfo LevelPrefabInfo;
			FSceneGraphPrefabInfo PlainPrefabInfo;
			ON_SCOPE_EXIT { DeleteScratchPrefab(LevelPrefabInfo.Prefab); DeleteScratchPrefab(PlainPrefabInfo.Prefab); };
			const FString LevelPrefabName = UniqueAssetName();
			const FString PlainPrefabName = UniqueAssetName();
			RaisedErrors->CaptureErrorsIn([this, &LevelPrefabInfo, &PlainPrefabInfo, &LevelPrefabName, &PlainPrefabName]()
			{
				LevelPrefabInfo = Subsystem->CreatePrefab(PrefabScratchFolder, LevelPrefabName,
					verse::level_entity::StaticClass());
				PlainPrefabInfo = Subsystem->CreatePrefab(PrefabScratchFolder, PlainPrefabName, nullptr);
			});
			ExpectNoException();
			if (!TestNotNull(TEXT("A level prefab asset was created"), LevelPrefabInfo.Prefab.Get())
				|| !TestNotNull(TEXT("A plain prefab asset was created"), PlainPrefabInfo.Prefab.Get()))
			{
				return;
			}

			// The registry rebuilds on its next tick after an asset is added; tick it by hand. Its Tick override is private,
			// so go through the tickable base it implements.
			FEntityTypeRegistry& Registry = FEntityTypeRegistry::Get();
			Registry.InvalidateClass(verse::entity::StaticClass());
			static_cast<FTickableEditorObject&>(Registry).Tick(0.0f);
			TArray<FVerseClassComboEntryPtr>* VerseClassList = nullptr;
			Registry.SubscribeToVerseClassList(VerseClassList);
			if (!TestNotNull(TEXT("The entity type registry has a class list"), VerseClassList))
			{
				return;
			}

			auto ListsClass = [VerseClassList](const UClass* Class)
			{
				return VerseClassList->ContainsByPredicate([Class](const FVerseClassComboEntryPtr& Entry)
				{
					return Entry->IsClass() && Entry->GetVerseClass() == Class;
				});
			};
			TestTrue(TEXT("The entity type registry lists the plain prefab"), ListsClass(PlainPrefabInfo.Prefab->GeneratedClass.Get()));
			TestFalse(TEXT("The entity type registry lists the level prefab"), ListsClass(LevelPrefabInfo.Prefab->GeneratedClass.Get()));
		});

		It(TEXT("Releases a prefab's class from the entity type registry when a delete starts, lists it again after, and drops it once released"), [this]()
		{
			// Without this, the registry's reference blocks every prefab's safe delete.
			// The second prefab checks that only the deleted one is released.
			const FSceneGraphPrefabInfo Info = CreateScratchPrefab();
			const FSceneGraphPrefabInfo OtherInfo = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Info.Prefab); DeleteScratchPrefab(OtherInfo.Prefab); };
			ExpectNoException();
			if (!TestNotNull(TEXT("A prefab asset was created"), Info.Prefab.Get())
				|| !TestNotNull(TEXT("A second prefab asset was created"), OtherInfo.Prefab.Get()))
			{
				return;
			}

			if (IAssetRegistry::GetChecked().IsLoadingAssets())
			{
				AddWarning(TEXT("The asset registry is still discovering assets, so the entity type registry would not rebuild; skipped."));
				return;
			}

			FEntityTypeRegistry& Registry = FEntityTypeRegistry::Get();
			TArray<FVerseClassComboEntryPtr>* VerseClassList = nullptr;
			const TArray<FVerseClassTypeEntry>* VerseClassTypeList = nullptr;
			Registry.SubscribeToVerseClassList(VerseClassList);
			Registry.SubscribeToVerseClassList(VerseClassTypeList);
			if (!TestNotNull(TEXT("The entity type registry has a class list"), VerseClassList)
				|| !TestNotNull(TEXT("The entity type registry has a class type list"), VerseClassTypeList))
			{
				return;
			}
			// Matches unloaded entries by package too: they have no class pointer.
			auto InClassList = [VerseClassList](const UClass* Class)
			{
				const FName PackageName = Class->GetPackage()->GetFName();
				return VerseClassList->ContainsByPredicate([Class, PackageName](const FVerseClassComboEntryPtr& Entry)
				{
					return Entry->GetVerseClass() == Class || Entry->GetAssetIdentifier().PackageName == PackageName;
				});
			};
			auto InClassTypeList = [VerseClassTypeList](const UClass* Class)
			{
				const FString ObjectPathPrefix = Class->GetPackage()->GetName() + TEXT(".");
				return VerseClassTypeList->ContainsByPredicate([Class, &ObjectPathPrefix](const FVerseClassTypeEntry& Entry)
				{
					return Entry.VerseClass == Class || Entry.VerseClassAssetName.StartsWith(ObjectPathPrefix);
				});
			};
			auto InBothLists = [&InClassList, &InClassTypeList](const UClass* Class)
			{
				return InClassList(Class) && InClassTypeList(Class);
			};

			// The registry rebuilds next tick after an asset is added; tick it via its tickable base.
			Registry.InvalidateClass(verse::entity::StaticClass());
			static_cast<FTickableEditorObject&>(Registry).Tick(0.0f);
			UClass* PrefabClass = Info.Prefab->GeneratedClass.Get();
			UClass* OtherPrefabClass = OtherInfo.Prefab->GeneratedClass.Get();
			if (!TestTrue(TEXT("The registry lists the prefab before the delete"), InBothLists(PrefabClass)))
			{
				return;
			}

			UE::Editor::Assets::OnAssetsPreDelete.Broadcast(TArray<UObject*>{Info.Prefab.Get()});
			TestFalse(TEXT("The class list released the prefab's class"), InClassList(PrefabClass));
			TestFalse(TEXT("The class type list released the prefab's class"), InClassTypeList(PrefabClass));
			TestTrue(TEXT("The registry kept the other prefab's class"), InBothLists(OtherPrefabClass));

			FAssetDeleteModel DeleteModel(TArray<UObject*>{Info.Prefab.Get()});
			while (DeleteModel.GetState() != FAssetDeleteModel::Finished)
			{
				DeleteModel.Tick(0.0f);
			}
			if (!TestFalse(TEXT("Nothing else holds the prefab in memory"), DeleteModel.IsAnythingReferencedInMemoryByNonUndo()))
			{
				for (const TSharedPtr<FPendingDelete>& PendingDelete : *DeleteModel.GetPendingDeletedAssets())
				{
					for (const FReferencerInformation& Reference : PendingDelete->MemoryReferences.ExternalReferences)
					{
						if (Reference.Referencer)
						{
							AddInfo(FString::Printf(TEXT("Held in memory by %s"), *Reference.Referencer->GetPathName()));
						}
					}
				}
			}

			static_cast<FTickableEditorObject&>(Registry).Tick(0.0f);
			TestTrue(TEXT("The registry lists the prefab again when the delete doesn't happen"), InBothLists(PrefabClass));

			// Releasing clears RF_Public as a delete does, so neither prefab is an asset any more.
			DeleteScratchPrefab(Info.Prefab);
			DeleteScratchPrefab(OtherInfo.Prefab);
			Registry.InvalidateClass(verse::entity::StaticClass());
			static_cast<FTickableEditorObject&>(Registry).Tick(0.0f);
			TestFalse(TEXT("The class list doesn't list the released prefab, loaded or unloaded"), InClassList(PrefabClass));
			TestFalse(TEXT("The class type list doesn't list the released prefab, loaded or unloaded"), InClassTypeList(PrefabClass));
			TestFalse(TEXT("The class list doesn't list the other released prefab"), InClassList(OtherPrefabClass));
			TestFalse(TEXT("The class type list doesn't list the other released prefab"), InClassTypeList(OtherPrefabClass));
		});

		It(TEXT("Raises on a level prefab's skeleton class as the prefab base"), [this]()
		{
			// Accepting level_entity-derived bases must not exempt them from the checks every other base meets.
			TGuardValue<bool> AllowLevelEntityPrefabs(UE::LevelEntityStatics::bAllowLevelEntityPrefabs, true);
			FSceneGraphPrefabInfo Info;
			ON_SCOPE_EXIT { DeleteScratchPrefab(Info.Prefab); };
			const FString AssetName = UniqueAssetName();
			RaisedErrors->CaptureErrorsIn([this, &Info, &AssetName]()
			{
				Info = Subsystem->CreatePrefab(PrefabScratchFolder, AssetName,
					verse::level_entity::StaticClass());
			});
			ExpectNoException();
			if (!TestNotNull(TEXT("A level prefab asset was created"), Info.Prefab.Get())
				|| !TestNotNull(TEXT("The level prefab has a skeleton class"), Info.Prefab->SkeletonGeneratedClass.Get()))
			{
				return;
			}

			const FString DerivedAssetName = UniqueAssetName();
			ExpectRaise(TEXT("is a Blueprint skeleton"), [this, &Info, &DerivedAssetName]()
			{
				Subsystem->CreatePrefab(PrefabScratchFolder, DerivedAssetName, Info.Prefab->SkeletonGeneratedClass.Get());
			});
		});

		It(TEXT("Raises when no asset name is given"), [this]()
		{
			ExpectRaise(TEXT("No asset name was provided"), [this]()
			{
				Subsystem->CreatePrefab(PrefabScratchFolder, TEXT(""));
			});
		});

		It(TEXT("Raises on an asset name that is not a legal object name"), [this]()
		{
			// A separator in the name would otherwise pass as extra folder nesting: the path stays legal,
			// so the collision check looks for the wrong object and the asset is created with a name no
			// object can carry.
			ExpectRaise(TEXT("is not a valid asset name"), [this]()
			{
				Subsystem->CreatePrefab(PrefabScratchFolder, TEXT("Nested/Name"));
			});
		});

		It(TEXT("Raises on a folder that is not a mounted content path"), [this]()
		{
			const FString AssetName = UniqueAssetName();
			const FString Raised = ExpectRaise(TEXT("is not a valid asset path"), [this, &AssetName]()
			{
				Subsystem->CreatePrefab(TEXT("/NoSuchMountRoot_ZZZ/Prefabs"), AssetName);
			});
			// The engine's own reason lists every mounted root, which runs past 100K characters in a large project.
			TestFalse(TEXT("The error does not list every mounted root"), Raised.Contains(TEXT("/Engine/")));
		});

		It(TEXT("Raises on a folder the host does not allow writing to"), [this]()
		{
			// UEFN narrows the writable folders to the open project's own, but a plain editor narrows none, so the spec locks one.
			const FName PermissionOwner("SceneGraphEditorSubsystemSpec");
			const FString LockedFolder = FString::Printf(
				TEXT("/Game/%s/Locked"), *UE::SceneGraphEditorSubsystem::Tests::PrefabScratchFolder);
			IAssetTools::Get().GetWritableFolderPermissionList()->AddDenyListItem(PermissionOwner, LockedFolder);
			ON_SCOPE_EXIT
			{
				IAssetTools::Get().GetWritableFolderPermissionList()->UnregisterOwner(PermissionOwner);
			};

			const FString AssetName = UniqueAssetName();
			ExpectRaise(TEXT("is not writable in this project"), [this, &LockedFolder, &AssetName]()
			{
				Subsystem->CreatePrefab(LockedFolder, AssetName);
			});
		});

		It(TEXT("Raises on a folder under a read-only content root"), [this]()
		{
			// An asset there could never be saved, so it is refused rather than half-created.
			const FString AssetName = UniqueAssetName();
			ExpectRaise(TEXT("is not a valid asset path"), [this, &AssetName]()
			{
				Subsystem->CreatePrefab(TEXT("/Temp/SceneGraphEditorSubsystemSpec"), AssetName);
			});
		});

		It(TEXT("Raises rather than overwriting an asset that already exists"), [this]()
		{
			const FSceneGraphPrefabInfo Info = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Info.Prefab); };
			ExpectNoException();
			if (!Info.Prefab)
			{
				return;
			}

			// This is the guard that keeps CreateBlueprint's check() on a duplicate name unreachable.
			ExpectRaise(TEXT("An asset already exists at"), [this, &Info]()
			{
				Subsystem->CreatePrefab(PrefabScratchFolder, Info.Name);
			});
		});
	});

	Describe(TEXT("CreatePrefabFromEntities"), [this]()
	{
		It(TEXT("Builds a prefab out of placed entities and swaps an instance in for them"), [this]()
		{
			// The sources have to be siblings of one another, which two entities placed at the root are.
			UBaseEntity* First = PlaceScratchEntity(verse::entity::StaticClass());
			UBaseEntity* Second = PlaceScratchEntity(verse::entity::StaticClass());
			FSceneGraphPrefabConversion Conversion;
			ON_SCOPE_EXIT
			{
				// A conversion moves the sources into the prefab, so only a failed one leaves them to delete.
				if (Conversion.Instance.Entity)
				{
					DeleteScratchEntity(Conversion.Instance.Entity);
				}
				else
				{
					DeleteScratchEntity(First);
					DeleteScratchEntity(Second);
				}
			};
			ExpectNoException();
			if (!First || !Second)
			{
				return;
			}

			const FString AssetName = UniqueAssetName();
			RaisedErrors->CaptureErrorsIn([this, &Conversion, First, Second, &AssetName]()
			{
				Conversion = Subsystem->CreatePrefabFromEntities({First, Second}, PrefabScratchFolder, AssetName);
			});
			ExpectNoException();
			TestNotNull(TEXT("A prefab asset was created"), Conversion.Prefab.Prefab.Get());
			TestNotNull(TEXT("Instances can be placed from the generated class"), Conversion.Prefab.GeneratedClass.Get());
			TestNotNull(TEXT("The prefab's contents are reachable as an entity"), Conversion.Prefab.RootEntity.Get());
			if (!TestNotNull(TEXT("The instance standing in for the sources is returned"), Conversion.Instance.Entity.Get()))
			{
				return;
			}
			TestSamePtr(TEXT("The instance is of the new prefab's class"), Conversion.Instance.Entity->GetClass(), Conversion.Prefab.GeneratedClass.Get());

			FSceneGraphPrefabInfo Owner;
			RaisedErrors->CaptureErrorsIn([this, &Owner, &Conversion]() { Owner = Subsystem->GetPrefabForEntity(Conversion.Instance.Entity); });
			ExpectNoException();
			TestSamePtr(TEXT("The instance comes from the new prefab"), Owner.Prefab.Get(), Conversion.Prefab.Prefab.Get());
		});

		It(TEXT("Keeps the mesh assigned to a mesh component of a converted entity"), [this]()
		{
			UBaseEntity* Source = PlaceScratchEntity(verse::entity::StaticClass());
			FSceneGraphPrefabConversion Conversion;
			ON_SCOPE_EXIT
			{
				if (Conversion.Instance.Entity)
				{
					DeleteScratchEntity(Conversion.Instance.Entity);
				}
				else
				{
					DeleteScratchEntity(Source);
				}
				DeleteScratchPrefab(Conversion.Prefab.Prefab);
			};
			ExpectNoException();
			if (!Source)
			{
				return;
			}

			FSceneGraphEntityComponentInfo Added;
			RaisedErrors->CaptureErrorsIn([this, &Added, Source]() { Added = Subsystem->AddComponent(Source, verse::mesh_component::StaticClass()); });
			ExpectNoException();
			verse::mesh_component* MeshComponent = Cast<verse::mesh_component>(Added.Component.Get());
			// The Verse field's property name is mangled, so it is found by its type: the one mesh field mesh_component declares.
			const FObjectProperty* MeshProperty = nullptr;
			for (TFieldIterator<FObjectProperty> It(verse::mesh_component::StaticClass(), EFieldIteratorFlags::ExcludeSuper); It; ++It)
			{
				if (It->PropertyClass && It->PropertyClass->IsChildOf(verse::mesh::StaticClass()))
				{
					MeshProperty = *It;
					break;
				}
			}
			if (!TestNotNull(TEXT("The entity has a mesh component"), MeshComponent) || !TestNotNull(TEXT("The mesh component has a Mesh property"), MeshProperty))
			{
				return;
			}

			// Assigned the way the asset picker assigns it: a fresh wrapper subobject with all of its properties overridden, set
			// into the component's Mesh field with that field overridden. The class default is the cube, so a sphere tells the two apart.
			const FSoftObjectPath MeshPath(TEXT("/Engine/BasicShapes/Sphere.Sphere"));
			verse::mesh* Wrapper = NewObject<verse::mesh>(MeshComponent, NAME_None, MeshComponent->GetMaskedFlags(RF_PropagateToSubObjects));
			Wrapper->SetAssetPath(MeshPath);
			if (FOverridableManager::Get().IsEnabled(Wrapper))
			{
				FOverridableManager::Get().OverrideAllObjectProperties(Wrapper);
			}
			MeshProperty->SetObjectPropertyValue_InContainer(MeshComponent, Wrapper);
			FPropertyVisitorPath MeshFieldPath;
			MeshFieldPath.Push(FPropertyVisitorInfo(MeshProperty));
			FOverridableManager::Get().OverrideProperty(MeshComponent, MeshFieldPath);

			const FString AssetName = UniqueAssetName();
			RaisedErrors->CaptureErrorsIn([this, &Conversion, Source, &AssetName]()
			{
				Conversion = Subsystem->CreatePrefabFromEntities({Source}, PrefabScratchFolder, AssetName);
			});
			ExpectNoException();
			if (!TestNotNull(TEXT("The instance standing in for the source is returned"), Conversion.Instance.Entity.Get())
				|| !TestNotNull(TEXT("The prefab's contents are reachable as an entity"), Conversion.Prefab.RootEntity.Get()))
			{
				return;
			}

			// Looked up through the entity's own components, so a mesh component left outered to it but not added doesn't count.
			auto MeshPathOf = [this, MeshProperty](UBaseEntity* Entity, FSoftObjectPath& OutPath)
			{
				for (const FSceneGraphEntityComponentInfo& Info : Subsystem->GetComponents(Entity))
				{
					if (const verse::mesh_component* Component = Cast<verse::mesh_component>(Info.Component.Get()))
					{
						const verse::mesh* Mesh = Cast<verse::mesh>(MeshProperty->GetObjectPropertyValue_InContainer(Component));
						OutPath = Mesh ? Mesh->GetSoftObjectPath() : FSoftObjectPath();
						return true;
					}
				}
				return false;
			};

			FSoftObjectPath InstancePath;
			if (TestTrue(TEXT("The instance carries the mesh component"), MeshPathOf(Conversion.Instance.Entity.Get(), InstancePath)))
			{
				TestEqual(TEXT("The instance's mesh component keeps the assigned mesh"), InstancePath, MeshPath);
			}
			FSoftObjectPath PrefabPath;
			if (TestTrue(TEXT("The prefab carries the mesh component"), MeshPathOf(Conversion.Prefab.RootEntity.Get(), PrefabPath)))
			{
				TestEqual(TEXT("The prefab's mesh component keeps the assigned mesh"), PrefabPath, MeshPath);
			}
		});

		It(TEXT("Raises when no entities are given"), [this]()
		{
			const FString AssetName = UniqueAssetName();
			ExpectRaise(TEXT("No entities were provided"), [this, &AssetName]()
			{
				Subsystem->CreatePrefabFromEntities({}, PrefabScratchFolder, AssetName);
			});
		});

		It(TEXT("Raises on a null entity"), [this]()
		{
			const FString AssetName = UniqueAssetName();
			ExpectRaise(TEXT("No entity was provided"), [this, &AssetName]()
			{
				Subsystem->CreatePrefabFromEntities({nullptr}, PrefabScratchFolder, AssetName);
			});
		});

		It(TEXT("Raises on entities that are not siblings of one another"), [this]()
		{
			// The sources are grouped under one new parent, so two different parents cannot be mixed. A
			// parent and its own descendant can be: the whole subtree moves.
			UBaseEntity* FirstParent = PlaceScratchEntity(verse::entity::StaticClass());
			UBaseEntity* SecondParent = PlaceScratchEntity(verse::entity::StaticClass());
			UBaseEntity* FirstChild = PlaceScratchEntity(verse::entity::StaticClass(), FirstParent);
			UBaseEntity* SecondChild = PlaceScratchEntity(verse::entity::StaticClass(), SecondParent);
			// Deleting each parent takes its child with it.
			ON_SCOPE_EXIT
			{
				DeleteScratchEntity(FirstParent);
				DeleteScratchEntity(SecondParent);
			};
			ExpectNoException();
			if (!FirstChild || !SecondChild)
			{
				return;
			}

			const FString AssetName = UniqueAssetName();
			ExpectRaise(TEXT("can't be created from these entities"), [this, FirstChild, SecondChild, &AssetName]()
			{
				Subsystem->CreatePrefabFromEntities({FirstChild, SecondChild}, PrefabScratchFolder, AssetName);
			});
		});

		It(TEXT("Raises on an entity that is not placed in a scene"), [this]()
		{
			// A class-default entity belongs to no world, so there is nothing to convert; the refusal
			// has to come before any asset is created.
			UBaseEntity* DefaultEntity = Cast<UBaseEntity>(verse::entity::StaticClass()->GetDefaultObject());
			if (!DefaultEntity)
			{
				return;
			}
			const FString AssetName = UniqueAssetName();
			ExpectRaise(TEXT("can't be created from these entities"), [this, DefaultEntity, &AssetName]()
			{
				Subsystem->CreatePrefabFromEntities({DefaultEntity}, PrefabScratchFolder, AssetName);
			});
		});
	});

	Describe(TEXT("ListPrefabs"), [this]()
	{
		It(TEXT("Lists an unsaved prefab by a case-insensitive substring of its name, with its registry summary"), [this]()
		{
			const FSceneGraphPrefabInfo Created = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Created.Prefab); };
			ExpectNoException();
			if (!Created.Prefab)
			{
				return;
			}

			FSceneGraphPrefabList List;
			RaisedErrors->CaptureErrorsIn([this, &List, &Created]() { List = Subsystem->ListPrefabs(Created.Name.ToLower()); });
			ExpectNoException();
			TestEqual(TEXT("One prefab matches"), List.NumMatchingPrefabs, 1);
			if (!TestEqual(TEXT("One summary is returned"), List.Prefabs.Num(), 1))
			{
				return;
			}
			const FSceneGraphPrefabSummary& Summary = List.Prefabs[0];
			TestEqual(TEXT("PrefabPath is the asset"), Summary.PrefabPath.ToString(), Created.Prefab->GetPathName());
			TestEqual(TEXT("Name is the asset name"), Summary.Name, Created.Name);
			TestEqual(TEXT("PackageName is the asset's package"), Summary.PackageName, Created.Prefab->GetPackage()->GetName());
			TestEqual(TEXT("ParentClassPath is the entity base"), Summary.ParentClassPath.ToString(), Created.Prefab->ParentClass->GetPathName());
			TestFalse(TEXT("A prefab on a native base does not derive from a prefab"), Summary.bDerivesFromPrefab);
		});

		It(TEXT("Marks a prefab deriving from another prefab, naming the base prefab's class"), [this]()
		{
			const FSceneGraphPrefabInfo Base = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Base.Prefab); };
			ExpectNoException();
			if (!Base.Prefab || !Base.GeneratedClass)
			{
				return;
			}

			FSceneGraphPrefabInfo Derived;
			ON_SCOPE_EXIT { DeleteScratchPrefab(Derived.Prefab); };
			const FString AssetName = UniqueAssetName();
			RaisedErrors->CaptureErrorsIn([this, &Derived, &AssetName, &Base]()
			{
				Derived = Subsystem->CreatePrefab(PrefabScratchFolder, AssetName, Base.GeneratedClass);
			});
			ExpectNoException();
			if (!Derived.Prefab)
			{
				return;
			}

			FSceneGraphPrefabList List;
			RaisedErrors->CaptureErrorsIn([this, &List, &AssetName]() { List = Subsystem->ListPrefabs(AssetName); });
			ExpectNoException();
			if (!TestEqual(TEXT("One summary is returned"), List.Prefabs.Num(), 1))
			{
				return;
			}
			TestTrue(TEXT("Derives from a prefab"), List.Prefabs[0].bDerivesFromPrefab);
			TestEqual(TEXT("ParentClassPath is the base prefab's class"), List.Prefabs[0].ParentClassPath.ToString(), Base.GeneratedClass->GetPathName());
		});

		It(TEXT("Counts matches past MaxResults"), [this]()
		{
			const FSceneGraphPrefabInfo Created = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Created.Prefab); };
			ExpectNoException();
			if (!Created.Prefab)
			{
				return;
			}

			FSceneGraphPrefabList List;
			RaisedErrors->CaptureErrorsIn([this, &List, &Created]() { List = Subsystem->ListPrefabs(Created.Name, /*MaxResults=*/ 0); });
			ExpectNoException();
			TestTrue(TEXT("No summaries are returned"), List.Prefabs.IsEmpty());
			TestEqual(TEXT("The match is still counted"), List.NumMatchingPrefabs, 1);
		});
	});

	Describe(TEXT("GetPrefab"), [this]()
	{
		It(TEXT("Reads a prefab's handles back"), [this]()
		{
			const FSceneGraphPrefabInfo Created = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Created.Prefab); };
			ExpectNoException();
			if (!Created.Prefab)
			{
				return;
			}

			FSceneGraphPrefabInfo Read;
			RaisedErrors->CaptureErrorsIn([this, &Read, &Created]() { Read = Subsystem->GetPrefab(Created.Prefab); });
			ExpectNoException();
			TestSamePtr(TEXT("Same prefab"), Read.Prefab.Get(), Created.Prefab.Get());
			TestSamePtr(TEXT("Same generated class"), Read.GeneratedClass.Get(), Created.GeneratedClass.Get());
			TestSamePtr(TEXT("Same root entity"), Read.RootEntity.Get(), Created.RootEntity.Get());
		});

		It(TEXT("Raises on a null prefab"), [this]()
		{
			ExpectRaise(TEXT("No prefab was provided"), [this]() { Subsystem->GetPrefab(nullptr); });
		});
	});

	Describe(TEXT("GetPrefabForEntity"), [this]()
	{
		It(TEXT("Resolves an entity in a prefab's contents back to the prefab"), [this]()
		{
			const FSceneGraphPrefabInfo Created = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Created.Prefab); };
			ExpectNoException();
			if (!Created.Prefab || !Created.RootEntity)
			{
				return;
			}

			FSceneGraphPrefabInfo Resolved;
			RaisedErrors->CaptureErrorsIn([this, &Resolved, &Created]()
			{
				Resolved = Subsystem->GetPrefabForEntity(Created.RootEntity);
			});
			ExpectNoException();
			TestSamePtr(TEXT("Resolves to the owning prefab"), Resolved.Prefab.Get(), Created.Prefab.Get());
		});

		It(TEXT("Raises for an entity that comes from no prefab"), [this]()
		{
			UBaseEntity* DefaultEntity = Cast<UBaseEntity>(verse::entity::StaticClass()->GetDefaultObject());
			if (!DefaultEntity)
			{
				return;
			}
			ExpectRaise(TEXT("does not come from a prefab"), [this, DefaultEntity]() { Subsystem->GetPrefabForEntity(DefaultEntity); });
		});

		It(TEXT("Raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]() { Subsystem->GetPrefabForEntity(nullptr); });
		});
	});

	Describe(TEXT("ListEntities"), [this]()
	{
		It(TEXT("Lists the placed instances of a prefab and nothing else, and counts them past MaxResults"), [this]()
		{
			const FSceneGraphPrefabInfo Prefab = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab.Prefab); };
			ExpectNoException();
			if (!Prefab.Prefab || !Prefab.GeneratedClass)
			{
				return;
			}
			UBaseEntity* First = PlaceScratchEntity(Prefab.GeneratedClass);
			UBaseEntity* Second = PlaceScratchEntity(Prefab.GeneratedClass);
			UBaseEntity* Plain = PlaceScratchEntity(verse::entity::StaticClass());
			ON_SCOPE_EXIT
			{
				DeleteScratchEntity(First);
				DeleteScratchEntity(Second);
				DeleteScratchEntity(Plain);
			};
			ExpectNoException();
			if (!First || !Second || !Plain)
			{
				return;
			}

			FSceneGraphEntityList Unlimited;
			FSceneGraphEntityList Capped;
			RaisedErrors->CaptureErrorsIn([this, &Unlimited, &Capped, &Prefab]()
			{
				Unlimited = Subsystem->ListEntities(/*RootEntity=*/ nullptr, TEXT(""), Prefab.Prefab, /*bRecursive=*/ true, /*MaxResults=*/ -1);
				Capped = Subsystem->ListEntities(/*RootEntity=*/ nullptr, TEXT(""), Prefab.Prefab, /*bRecursive=*/ true, /*MaxResults=*/ 1);
			});
			ExpectNoException();
			auto Lists = [](const FSceneGraphEntityList& Result, const UBaseEntity* Entity)
			{
				return Result.Entities.ContainsByPredicate([Entity](const FSceneGraphEntityInfo& Info) { return Info.Entity.Get() == Entity; });
			};
			TestEqual(TEXT("Both placements are listed"), Unlimited.Entities.Num(), 2);
			TestTrue(TEXT("The first placement is listed"), Lists(Unlimited, First));
			TestTrue(TEXT("The second placement is listed"), Lists(Unlimited, Second));
			TestFalse(TEXT("A plain entity is not listed"), Lists(Unlimited, Plain));
			for (const FSceneGraphEntityInfo& Info : Unlimited.Entities)
			{
				TestSamePtr(TEXT("Every placement has the prefab's class"), Info.EntityClass.Get(), Prefab.GeneratedClass.Get());
			}
			TestEqual(TEXT("One placement is returned under the cap"), Capped.Entities.Num(), 1);
			TestEqual(TEXT("Both placements are still counted"), Capped.NumMatchingEntities, 2);
		});

		It(TEXT("Finds a placement nested inside another prefab's instance"), [this]()
		{
			const FSceneGraphPrefabInfo Inner = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Inner.Prefab); };
			ExpectNoException();
			if (!Inner.Prefab || !Inner.GeneratedClass)
			{
				return;
			}
			const FSceneGraphPrefabInfo Outer = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Outer.Prefab); };
			ExpectNoException();
			if (!Outer.Prefab || !Outer.RootEntity)
			{
				return;
			}

			// The nested instance lives in the outer prefab's contents, so the outer class is recompiled before placing it.
			FSceneGraphEntityInfo Nested;
			FSceneGraphPrefabInfo Compiled;
			RaisedErrors->CaptureErrorsIn([this, &Nested, &Compiled, &Inner, &Outer]()
			{
				Nested = Subsystem->CreateEntity(Inner.GeneratedClass, FTransform::Identity, TEXT("NestedInstance"), Outer.RootEntity);
				Subsystem->ApplyPrefabEdits(Outer.Prefab);
				Compiled = Subsystem->GetPrefab(Outer.Prefab);
			});
			ExpectNoException();
			if (!Nested.Entity || !Compiled.GeneratedClass)
			{
				return;
			}
			UBaseEntity* Placement = PlaceScratchEntity(Compiled.GeneratedClass);
			ON_SCOPE_EXIT { DeleteScratchEntity(Placement); };
			ExpectNoException();
			if (!Placement)
			{
				return;
			}

			FSceneGraphEntityList UnderPlacement;
			FSceneGraphEntityList Everywhere;
			RaisedErrors->CaptureErrorsIn([this, &UnderPlacement, &Everywhere, &Inner, Placement]()
			{
				UnderPlacement = Subsystem->ListEntities(Placement, TEXT(""), Inner.Prefab);
				Everywhere = Subsystem->ListEntities(/*RootEntity=*/ nullptr, TEXT(""), Inner.Prefab);
			});
			ExpectNoException();
			if (!TestEqual(TEXT("The outer placement contains one instance of the inner prefab"), UnderPlacement.Entities.Num(), 1))
			{
				return;
			}
			const UBaseEntity* NestedPlacement = UnderPlacement.Entities[0].Entity.Get();
			TestSamePtr(TEXT("The nested placement has the inner prefab's class"), UnderPlacement.Entities[0].EntityClass.Get(), Inner.GeneratedClass.Get());
			TestTrue(TEXT("A level-wide listing finds the nested placement"), Everywhere.Entities.ContainsByPredicate(
				[NestedPlacement](const FSceneGraphEntityInfo& Info) { return Info.Entity.Get() == NestedPlacement; }));
		});
	});

	Describe(TEXT("DescribePrefab"), [this]()
	{
		It(TEXT("Describes an empty prefab: its handles, an empty chain and its root as the one authored entity"), [this]()
		{
			const FSceneGraphPrefabInfo Created = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Created.Prefab); };
			ExpectNoException();
			if (!Created.Prefab)
			{
				return;
			}

			FSceneGraphPrefabDescription Description;
			RaisedErrors->CaptureErrorsIn([this, &Description, &Created]() { Description = Subsystem->DescribePrefab(Created.Prefab); });
			ExpectNoException();
			TestTrue(TEXT("The Verse metadata of an unsaved prefab is read"), Description.bVerseDataFromLastSave);
			TestFalse(TEXT("An unsaved prefab has no registry coverage gap"), Description.CoverageGaps.Contains(ESceneGraphCoverageGap::VerseRegistryEntryUnavailable));
			TestSamePtr(TEXT("The description names the prefab"), Description.Prefab.Prefab.Get(), Created.Prefab.Get());
			TestSamePtr(TEXT("The description carries the generated class"), Description.Prefab.GeneratedClass.Get(), Created.GeneratedClass.Get());
			TestSamePtr(TEXT("The chain ends at the entity class"), Description.ParentChain.NativeBaseClass.Get(), verse::entity::StaticClass());
			TestTrue(TEXT("No base prefab is listed"), Description.ParentChain.ParentChain.IsEmpty());
			TestEqual(TEXT("The prefab expands to its root alone"), Description.NumEntitiesExpanded, 1);
			TestEqual(TEXT("Every expanded entity is returned"), Description.NumEntitiesReturned, 1);
			TestFalse(TEXT("The walk is not truncated"), Description.bTruncated);
			if (!TestEqual(TEXT("One entity is returned"), Description.Entities.Num(), 1))
			{
				return;
			}
			const FSceneGraphEntityDescription& Root = Description.Entities[0];
			TestEqual(TEXT("The root has no parent"), Root.ParentId, INDEX_NONE);
			TestEqual(TEXT("The root is at depth zero"), Root.Depth, 0);
			TestSamePtr(TEXT("The root is the prefab's contents entity"), Root.Entity.Entity.Get(), Created.RootEntity.Get());
			TestEqual(TEXT("The root is authored in the prefab"), Root.Origin, ESceneGraphEntityOrigin::AuthoredHere);
			TestFalse(TEXT("A prefab's own root is not an instance of itself"), Root.bIsPrefabInstanceRoot);
		});

		It(TEXT("Reports an entity inherited from the base prefab with that prefab as its origin"), [this]()
		{
			const FSceneGraphPrefabInfo Base = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Base.Prefab); };
			ExpectNoException();
			if (!Base.Prefab || !Base.GeneratedClass || !Base.RootEntity)
			{
				return;
			}

			FSceneGraphEntityInfo Child;
			RaisedErrors->CaptureErrorsIn([this, &Child, &Base]()
			{
				Child = Subsystem->CreateEntity(verse::entity::StaticClass(), FTransform::Identity, TEXT("InheritedChild"), Base.RootEntity);
			});
			ExpectNoException();
			if (!Child.Entity)
			{
				return;
			}

			// Deriving after the child exists makes the derived class's default object inherit it.
			FSceneGraphPrefabInfo Derived;
			ON_SCOPE_EXIT { DeleteScratchPrefab(Derived.Prefab); };
			const FString AssetName = UniqueAssetName();
			RaisedErrors->CaptureErrorsIn([this, &Derived, &AssetName, &Base]()
			{
				Derived = Subsystem->CreatePrefab(PrefabScratchFolder, AssetName, Base.GeneratedClass);
			});
			ExpectNoException();
			if (!Derived.Prefab)
			{
				return;
			}

			FSceneGraphPrefabDescription Description;
			RaisedErrors->CaptureErrorsIn([this, &Description, &Derived]() { Description = Subsystem->DescribePrefab(Derived.Prefab); });
			ExpectNoException();
			TestSamePtr(TEXT("The chain ends at the entity class"), Description.ParentChain.NativeBaseClass.Get(), verse::entity::StaticClass());
			if (!TestEqual(TEXT("One base prefab is listed"), Description.ParentChain.ParentChain.Num(), 1))
			{
				return;
			}
			const FSceneGraphPrefabChainLink& Link = Description.ParentChain.ParentChain[0];
			TestSamePtr(TEXT("The chain link is the base prefab"), Link.Prefab.Prefab.Get(), Base.Prefab.Get());
			TestSamePtr(TEXT("The link carries the base prefab's class"), Link.Prefab.GeneratedClass.Get(), Base.GeneratedClass.Get());
			TestEqual(TEXT("The link names the base prefab's package"), Link.PackageName, Base.Prefab->GetPackage()->GetName());
			TestEqual(TEXT("The derived prefab expands to its root and the inherited child"), Description.NumEntitiesExpanded, 2);
			TestEqual(TEXT("One entity is inherited"), Description.NumInheritedFromBase, 1);
			const FSceneGraphEntityDescription* Inherited = Description.Entities.FindByPredicate(
				[](const FSceneGraphEntityDescription& Candidate) { return Candidate.Origin == ESceneGraphEntityOrigin::InheritedFromBase; });
			if (!TestNotNull(TEXT("An inherited entity is returned"), Inherited))
			{
				return;
			}
			TestSamePtr(TEXT("The inherited entity names the base prefab as its origin"), Inherited->OriginPrefab.Get(), Base.Prefab.Get());
			TestEqual(TEXT("The inherited entity hangs off the root"), Inherited->ParentId, 0);
			TestEqual(TEXT("The inherited entity is one level down"), Inherited->Depth, 1);
		});

		It(TEXT("Caps the returned entities at MaxEntities and still counts the prefab"), [this]()
		{
			const FSceneGraphPrefabInfo Created = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Created.Prefab); };
			ExpectNoException();
			if (!Created.Prefab)
			{
				return;
			}

			FSceneGraphPrefabDescription Description;
			RaisedErrors->CaptureErrorsIn([this, &Description, &Created]()
			{
				Description = Subsystem->DescribePrefab(Created.Prefab, /*MaxDepth=*/ -1, /*MaxEntities=*/ 0);
			});
			ExpectNoException();
			TestTrue(TEXT("No entities are returned"), Description.Entities.IsEmpty());
			TestTrue(TEXT("The expanded count still covers the root"), Description.NumEntitiesExpanded >= 1);
			TestTrue(TEXT("The walk reports its truncation"), Description.bTruncated);
			TestTrue(TEXT("The findings say they are partial"), Description.Findings.ContainsByPredicate(
				[](const FSceneGraphFinding& Finding) { return Finding.Code == TEXT("FindingsPartialDueToTruncation"); }));
		});

		It(TEXT("Lists a nested prefab instance's root only, and walks into it when asked"), [this]()
		{
			const FSceneGraphPrefabInfo Inner = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Inner.Prefab); };
			ExpectNoException();
			if (!Inner.Prefab || !Inner.GeneratedClass || !Inner.RootEntity)
			{
				return;
			}
			FSceneGraphEntityInfo InnerChild;
			RaisedErrors->CaptureErrorsIn([this, &InnerChild, &Inner]()
			{
				InnerChild = Subsystem->CreateEntity(verse::entity::StaticClass(), FTransform::Identity, TEXT("InnerChild"), Inner.RootEntity);
			});
			ExpectNoException();
			if (!InnerChild.Entity)
			{
				return;
			}

			const FSceneGraphPrefabInfo Outer = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Outer.Prefab); };
			ExpectNoException();
			if (!Outer.Prefab || !Outer.RootEntity)
			{
				return;
			}
			FSceneGraphEntityInfo Nested;
			RaisedErrors->CaptureErrorsIn([this, &Nested, &Inner, &Outer]()
			{
				Nested = Subsystem->CreateEntity(Inner.GeneratedClass, FTransform::Identity, TEXT("NestedInstance"), Outer.RootEntity);
			});
			ExpectNoException();
			if (!Nested.Entity)
			{
				return;
			}

			FSceneGraphPrefabDescription RootsOnly;
			FSceneGraphPrefabDescription Descended;
			RaisedErrors->CaptureErrorsIn([this, &RootsOnly, &Descended, &Outer]()
			{
				RootsOnly = Subsystem->DescribePrefab(Outer.Prefab);
				Descended = Subsystem->DescribePrefab(Outer.Prefab, /*MaxDepth=*/ -1, /*MaxEntities=*/ 500, /*bIncludeOverrides=*/ true, /*bDescendIntoNestedInstances=*/ true);
			});
			ExpectNoException();

			TestEqual(TEXT("The outer prefab expands through the nested instance"), RootsOnly.NumEntitiesExpanded, 3);
			TestEqual(TEXT("One nested instance root is counted"), RootsOnly.NumNestedPrefabInstanceRoots, 1);
			if (!TestEqual(TEXT("The root and the nested instance root are returned"), RootsOnly.Entities.Num(), 2))
			{
				return;
			}
			const FSceneGraphEntityDescription& InstanceRoot = RootsOnly.Entities[1];
			TestSamePtr(TEXT("The nested root is the placed instance"), InstanceRoot.Entity.Entity.Get(), Nested.Entity.Get());
			TestEqual(TEXT("The nested root is a nested prefab instance"), InstanceRoot.Origin, ESceneGraphEntityOrigin::NestedPrefabInstance);
			TestTrue(TEXT("The nested root is an instance root"), InstanceRoot.bIsPrefabInstanceRoot);
			TestSamePtr(TEXT("The nested root names the inner prefab"), InstanceRoot.InstanceOfPrefab.Get(), Inner.Prefab.Get());
			TestEqual(TEXT("The nested root still counts its child"), InstanceRoot.NumChildren, 1);
			TestEqual(TEXT("Nesting is the reason on the entity"), InstanceRoot.ChildrenOmitted, ESceneGraphChildrenOmission::NestedPrefabInstance);

			if (!TestEqual(TEXT("Descending returns the inner child too"), Descended.Entities.Num(), 3))
			{
				return;
			}
			TestEqual(TEXT("The nested root's children are walked"), Descended.Entities[1].ChildrenOmitted, ESceneGraphChildrenOmission::None);
			TestEqual(TEXT("The inner child hangs off the nested root"), Descended.Entities[2].ParentId, Descended.Entities[1].Id);
			TestEqual(TEXT("The inner child is two levels down"), Descended.Entities[2].Depth, 2);
			TestEqual(TEXT("The inner child comes from the nested instance"), Descended.Entities[2].Origin, ESceneGraphEntityOrigin::NestedPrefabInstance);
		});

		It(TEXT("Raises on a null prefab"), [this]()
		{
			FSceneGraphPrefabDescription Description;
			ExpectRaise(TEXT("No prefab was provided"), [this, &Description]() { Description = Subsystem->DescribePrefab(nullptr); });
			TestNull(TEXT("No prefab is reported"), Description.Prefab.Prefab.Get());
			TestNull(TEXT("No native base is reported"), Description.ParentChain.NativeBaseClass.Get());
		});
	});

	Describe(TEXT("ApplyPrefabEdits"), [this]()
	{
		It(TEXT("Recompiles a prefab, leaving it usable"), [this]()
		{
			const FSceneGraphPrefabInfo Created = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Created.Prefab); };
			ExpectNoException();
			if (!Created.Prefab)
			{
				return;
			}

			RaisedErrors->CaptureErrorsIn([this, &Created]() { Subsystem->ApplyPrefabEdits(Created.Prefab); });
			ExpectNoException();

			// Recompiling reinstances the generated class, so the prefab is re-read rather than the
			// pre-compile handles being reused.
			FSceneGraphPrefabInfo Read;
			RaisedErrors->CaptureErrorsIn([this, &Read, &Created]() { Read = Subsystem->GetPrefab(Created.Prefab); });
			ExpectNoException();
			TestNotNull(TEXT("The prefab still has a generated class"), Read.GeneratedClass.Get());
			TestNotNull(TEXT("The prefab's contents are still reachable"), Read.RootEntity.Get());
		});

		It(TEXT("Raises on a null prefab"), [this]()
		{
			ExpectRaise(TEXT("No prefab was provided"), [this]() { Subsystem->ApplyPrefabEdits(nullptr); });
		});
	});

	Describe(TEXT("ResetPrefabInstance"), [this]()
	{
		It(TEXT("Resets a placed prefab instance, leaving it in the scene"), [this]()
		{
			const FSceneGraphPrefabInfo Prefab = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab.Prefab); };
			ExpectNoException();
			if (!Prefab.Prefab || !Prefab.GeneratedClass)
			{
				return;
			}
			UBaseEntity* Instance = PlaceScratchEntity(Prefab.GeneratedClass);
			ON_SCOPE_EXIT { DeleteScratchEntity(Instance); };
			ExpectNoException();
			if (!Instance)
			{
				return;
			}

			RaisedErrors->CaptureErrorsIn([this, Instance]() { Subsystem->ResetPrefabInstance(Instance); });
			ExpectNoException();
			// The reset restores the instance in place; only entities it had added are destroyed.
			TestTrue(TEXT("The instance is still in the scene"), IsValid(Instance));
		});

		It(TEXT("Raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]() { Subsystem->ResetPrefabInstance(nullptr); });
		});

		It(TEXT("Raises on a prefab's own contents rather than a placed instance"), [this]()
		{
			// The prefab template's root is an archetype. It reads as a prefab instance root whenever the
			// prefab derives from another prefab, so the refusal rests on the template check.
			const FSceneGraphPrefabInfo Base = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Base.Prefab); };
			ExpectNoException();
			if (!Base.Prefab || !Base.GeneratedClass)
			{
				return;
			}

			FSceneGraphPrefabInfo Derived;
			ON_SCOPE_EXIT { DeleteScratchPrefab(Derived.Prefab); };
			const FString AssetName = UniqueAssetName();
			RaisedErrors->CaptureErrorsIn([this, &Derived, &AssetName, &Base]()
			{
				Derived = Subsystem->CreatePrefab(PrefabScratchFolder, AssetName, Base.GeneratedClass);
			});
			ExpectNoException();
			if (!Derived.RootEntity)
			{
				return;
			}

			ExpectRaise(TEXT("is not placed in a level"), [this, &Derived]()
			{
				Subsystem->ResetPrefabInstance(Derived.RootEntity);
			});
		});

		It(TEXT("Raises on a placed entity that is not a prefab instance"), [this]()
		{
			UBaseEntity* Entity = PlaceScratchEntity(verse::entity::StaticClass());
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			ExpectRaise(TEXT("is not the root entity of a prefab instance"), [this, Entity]() { Subsystem->ResetPrefabInstance(Entity); });
		});
	});

	Describe(TEXT("BreakPrefabInstance"), [this]()
	{
		It(TEXT("Detaches a placed prefab instance, leaving an entity that comes from no prefab"), [this]()
		{
			const FSceneGraphPrefabInfo Prefab = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab.Prefab); };
			ExpectNoException();
			if (!Prefab.Prefab || !Prefab.GeneratedClass)
			{
				return;
			}
			UBaseEntity* Instance = PlaceScratchEntity(Prefab.GeneratedClass);
			ExpectNoException();
			if (!Instance)
			{
				return;
			}

			// A successful break recreates the entity, so the detached one is what gets cleaned up.
			FSceneGraphEntityInfo Broken;
			ON_SCOPE_EXIT { DeleteScratchEntity(Broken.Entity ? Broken.Entity.Get() : Instance); };
			RaisedErrors->CaptureErrorsIn([this, &Broken, Instance]()
			{
				Broken = Subsystem->BreakPrefabInstance(Instance);
			});
			ExpectNoException();
			TestNotNull(TEXT("An entity replaces the instance"), Broken.Entity.Get());
			if (!Broken.Entity)
			{
				return;
			}
			// The break swaps the prefab's generated class for the plain entity base; reporting the class
			// is why this hands back an FSceneGraphEntityInfo rather than the entity alone.
			TestSamePtr(TEXT("The entity is no longer of the prefab's class"),
				Broken.EntityClass.Get(), verse::entity::StaticClass());

			// The detached entity no longer derives from the prefab, which is what the break is for.
			ExpectRaise(TEXT("does not come from a prefab"), [this, &Broken]() { Subsystem->GetPrefabForEntity(Broken.Entity); });
		});

		It(TEXT("Raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]() { Subsystem->BreakPrefabInstance(nullptr); });
		});

		It(TEXT("Raises on a prefab's own contents rather than a placed instance"), [this]()
		{
			// Breaking a prefab template's root would recreate it, rewriting the asset's own contents.
			const FSceneGraphPrefabInfo Base = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Base.Prefab); };
			ExpectNoException();
			if (!Base.Prefab || !Base.GeneratedClass)
			{
				return;
			}

			FSceneGraphPrefabInfo Derived;
			ON_SCOPE_EXIT { DeleteScratchPrefab(Derived.Prefab); };
			const FString AssetName = UniqueAssetName();
			RaisedErrors->CaptureErrorsIn([this, &Derived, &AssetName, &Base]()
			{
				Derived = Subsystem->CreatePrefab(PrefabScratchFolder, AssetName, Base.GeneratedClass);
			});
			ExpectNoException();
			if (!Derived.RootEntity)
			{
				return;
			}

			ExpectRaise(TEXT("is not placed in a level"), [this, &Derived]()
			{
				Subsystem->BreakPrefabInstance(Derived.RootEntity);
			});
		});

		It(TEXT("Raises on a placed entity that is not a prefab instance"), [this]()
		{
			UBaseEntity* Entity = PlaceScratchEntity(verse::entity::StaticClass());
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			ExpectRaise(TEXT("is not the root entity of a prefab instance"), [this, Entity]() { Subsystem->BreakPrefabInstance(Entity); });
		});
	});

	Describe(TEXT("ReplaceEntity"), [this]()
	{
		It(TEXT("Replaces a placed entity with a prefab instance in the same parent slot, keeping its world location"), [this]()
		{
			const FSceneGraphPrefabInfo Prefab = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab.Prefab); };
			ExpectNoException();
			if (!Prefab.Prefab || !Prefab.GeneratedClass)
			{
				return;
			}
			UBaseEntity* Parent = PlaceScratchEntity(verse::entity::StaticClass());
			ON_SCOPE_EXIT { DeleteScratchEntity(Parent); };
			UBaseEntity* Entity = PlaceScratchEntity(verse::entity::StaticClass(), Parent);
			ExpectNoException();
			if (!Parent || !Entity)
			{
				return;
			}
			const FTransform Target(FRotator::ZeroRotator, FVector(100.0, 200.0, 300.0));
			RaisedErrors->CaptureErrorsIn([this, Entity, &Target]() { Subsystem->SetEntityTransform(Entity, Target); });
			ExpectNoException();

			FSceneGraphEntityInfo Replacement;
			FTransform ReplacementTransform;
			FSceneGraphEntityList Children;
			RaisedErrors->CaptureErrorsIn([this, &Replacement, &ReplacementTransform, &Children, Entity, Parent, &Prefab]()
			{
				Replacement = Subsystem->ReplaceEntity(Entity, Prefab.GeneratedClass);
				if (Replacement.Entity)
				{
					ReplacementTransform = Subsystem->GetEntityTransform(Replacement.Entity);
					Children = Subsystem->ListEntities(Parent, TEXT(""), nullptr, /*bRecursive=*/ false, /*MaxResults=*/ -1);
				}
			});
			ExpectNoException();
			if (!TestNotNull(TEXT("A replacement entity is returned"), Replacement.Entity.Get()))
			{
				return;
			}
			TestNotSamePtr(TEXT("The replacement is a new entity"), Replacement.Entity.Get(), Entity);
			TestSamePtr(TEXT("The replacement is of the prefab's class"), Replacement.EntityClass.Get(), Prefab.GeneratedClass.Get());
			TestTrue(TEXT("The world location is kept"), ReplacementTransform.GetLocation().Equals(Target.GetLocation()));
			TestEqual(TEXT("The parent has one child"), Children.Entities.Num(), 1);
			if (Children.Entities.Num() == 1)
			{
				TestSamePtr(TEXT("The replacement took the old entity's slot"),
					Children.Entities[0].Entity.Get(), Replacement.Entity.Get());
			}

			FSceneGraphPrefabInfo Owner;
			RaisedErrors->CaptureErrorsIn([this, &Owner, &Replacement]() { Owner = Subsystem->GetPrefabForEntity(Replacement.Entity); });
			ExpectNoException();
			TestSamePtr(TEXT("The replacement is an instance of the prefab"), Owner.Prefab.Get(), Prefab.Prefab.Get());
		});

		It(TEXT("Replaces a prefab instance with a plain entity"), [this]()
		{
			const FSceneGraphPrefabInfo Prefab = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab.Prefab); };
			ExpectNoException();
			if (!Prefab.Prefab || !Prefab.GeneratedClass)
			{
				return;
			}
			UBaseEntity* Instance = PlaceScratchEntity(Prefab.GeneratedClass);
			ExpectNoException();
			if (!Instance)
			{
				return;
			}

			// A successful replace destroys the instance, so the replacement is what gets cleaned up.
			FSceneGraphEntityInfo Replacement;
			ON_SCOPE_EXIT { DeleteScratchEntity(Replacement.Entity ? Replacement.Entity.Get() : Instance); };
			RaisedErrors->CaptureErrorsIn([this, &Replacement, Instance]()
			{
				Replacement = Subsystem->ReplaceEntity(Instance, verse::entity::StaticClass());
			});
			ExpectNoException();
			if (!TestNotNull(TEXT("A replacement entity is returned"), Replacement.Entity.Get()))
			{
				return;
			}
			TestSamePtr(TEXT("The replacement is a plain entity"), Replacement.EntityClass.Get(), verse::entity::StaticClass());
			ExpectRaise(TEXT("does not come from a prefab"), [this, &Replacement]() { Subsystem->GetPrefabForEntity(Replacement.Entity); });
		});

		It(TEXT("Raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]() { Subsystem->ReplaceEntity(nullptr, verse::entity::StaticClass()); });
		});

		It(TEXT("Raises on a null entity class"), [this]()
		{
			UBaseEntity* Entity = PlaceScratchEntity(verse::entity::StaticClass());
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}
			ExpectRaise(TEXT("No entity class was provided"), [this, Entity]() { Subsystem->ReplaceEntity(Entity, nullptr); });
		});

		It(TEXT("Raises on an engine-internal entity class"), [this]()
		{
			UBaseEntity* Entity = PlaceScratchEntity(verse::entity::StaticClass());
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}
			ExpectRaise(TEXT("engine-internal entity class"), [this, Entity]()
			{
				Subsystem->ReplaceEntity(Entity, verse::level_entity::StaticClass());
			});
		});

		It(TEXT("Raises on the level's root entity"), [this]()
		{
			FSceneGraphWorldTree World;
			RaisedErrors->CaptureErrorsIn([this, &World]()
			{
				World = Subsystem->DescribeWorld(/*RootEntity=*/ nullptr, /*MaxDepth=*/ -1, /*MaxEntities=*/ 0);
			});
			ExpectNoException();
			if (!TestTrue(TEXT("The editor world has a level root"), World.Levels.Num() > 0 && World.Levels[0].Root.Entity != nullptr))
			{
				return;
			}
			ExpectRaise(TEXT("root entity the engine created"), [this, &World]()
			{
				Subsystem->ReplaceEntity(World.Levels[0].Root.Entity, verse::entity::StaticClass());
			});
		});

		It(TEXT("Raises on a prefab's own contents rather than a placed entity"), [this]()
		{
			const FSceneGraphPrefabInfo Prefab = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab.Prefab); };
			ExpectNoException();
			if (!Prefab.RootEntity)
			{
				return;
			}
			ExpectRaise(TEXT("is a prefab's root entity"), [this, &Prefab]()
			{
				Subsystem->ReplaceEntity(Prefab.RootEntity, verse::entity::StaticClass());
			});

			FSceneGraphEntityInfo TemplateChild;
			RaisedErrors->CaptureErrorsIn([this, &TemplateChild, &Prefab]()
			{
				TemplateChild = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("TemplateChild"), Prefab.RootEntity);
			});
			ExpectNoException();
			if (!TemplateChild.Entity)
			{
				return;
			}
			ExpectRaise(TEXT("is a prefab's own contents"), [this, &TemplateChild]()
			{
				Subsystem->ReplaceEntity(TemplateChild.Entity, verse::entity::StaticClass());
			});
		});

		It(TEXT("Raises on an entity inherited from a prefab instance"), [this]()
		{
			const FSceneGraphPrefabInfo Prefab = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab.Prefab); };
			ExpectNoException();
			if (!Prefab.Prefab || !Prefab.RootEntity)
			{
				return;
			}

			// The child lives in the prefab's contents, so the class is recompiled before placing an instance that inherits it.
			FSceneGraphEntityInfo TemplateChild;
			FSceneGraphPrefabInfo Compiled;
			RaisedErrors->CaptureErrorsIn([this, &TemplateChild, &Compiled, &Prefab]()
			{
				TemplateChild = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("InheritedChild"), Prefab.RootEntity);
				Subsystem->ApplyPrefabEdits(Prefab.Prefab);
				Compiled = Subsystem->GetPrefab(Prefab.Prefab);
			});
			ExpectNoException();
			if (!TemplateChild.Entity || !Compiled.GeneratedClass)
			{
				return;
			}
			UBaseEntity* Instance = PlaceScratchEntity(Compiled.GeneratedClass);
			ON_SCOPE_EXIT { DeleteScratchEntity(Instance); };
			ExpectNoException();
			if (!Instance)
			{
				return;
			}

			FSceneGraphEntityList Children;
			RaisedErrors->CaptureErrorsIn([this, &Children, Instance]()
			{
				Children = Subsystem->ListEntities(Instance, TEXT(""), nullptr, /*bRecursive=*/ false, /*MaxResults=*/ -1);
			});
			ExpectNoException();
			if (!TestEqual(TEXT("The instance inherits the child"), Children.Entities.Num(), 1))
			{
				return;
			}
			ExpectRaise(TEXT("belongs to a prefab instance"), [this, &Children]()
			{
				Subsystem->ReplaceEntity(Children.Entities[0].Entity, verse::entity::StaticClass());
			});
		});
	});

	Describe(TEXT("GetPrefabOverrides"), [this]()
	{
		It(TEXT("Reports well-formed changes for a placed prefab instance"), [this]()
		{
			const FSceneGraphPrefabInfo Prefab = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab.Prefab); };
			ExpectNoException();
			if (!Prefab.Prefab || !Prefab.GeneratedClass)
			{
				return;
			}
			UBaseEntity* Instance = PlaceScratchEntity(Prefab.GeneratedClass);
			ON_SCOPE_EXIT { DeleteScratchEntity(Instance); };
			ExpectNoException();
			if (!Instance)
			{
				return;
			}

			// Placing an instance sets its name and transform, so whether anything is recorded is the
			// engine's business; what is asserted is that every reported entry is usable.
			FSceneGraphOverrideList Overrides;
			RaisedErrors->CaptureErrorsIn([this, &Overrides, Instance]()
			{
				Overrides = Subsystem->GetPrefabOverrides(Instance);
			});
			ExpectNoException();
			TestEqual(TEXT("Every change is returned below the cap"), Overrides.NumOverrides, Overrides.Overrides.Num());
			for (const FSceneGraphOverrideEntry& Override : Overrides.Overrides)
			{
				TestNotNull(TEXT("The change names the object it was recorded on"), Override.Object.Get());
				TestFalse(TEXT("The change names a property"), Override.PropertyPath.IsEmpty());
				TestTrue(TEXT("The change resolves its property"), Override.bTopLevelPropertyResolved);
				TestFalse(TEXT("The change carries the details panel's label"), Override.DisplayName.IsEmpty());
			}
		});

		It(TEXT("Caps the returned changes at MaxResults and still counts them"), [this]()
		{
			const FSceneGraphPrefabInfo Prefab = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab.Prefab); };
			ExpectNoException();
			if (!Prefab.Prefab || !Prefab.GeneratedClass)
			{
				return;
			}
			UBaseEntity* Instance = PlaceScratchEntity(Prefab.GeneratedClass);
			ON_SCOPE_EXIT { DeleteScratchEntity(Instance); };
			ExpectNoException();
			if (!Instance)
			{
				return;
			}

			// Moving the instance records a transform change on it, so there is at least one change to cap.
			FSceneGraphOverrideList Unlimited;
			FSceneGraphOverrideList Capped;
			RaisedErrors->CaptureErrorsIn([this, &Unlimited, &Capped, Instance]()
			{
				Subsystem->SetEntityTransform(Instance, FTransform(FVector(100.f, 200.f, 300.f)));
				Unlimited = Subsystem->GetPrefabOverrides(Instance, /*MaxResults=*/ -1);
				Capped = Subsystem->GetPrefabOverrides(Instance, /*MaxResults=*/ 0);
			});
			ExpectNoException();
			TestTrue(TEXT("No changes are returned under a zero cap"), Capped.Overrides.IsEmpty());
			TestEqual(TEXT("Every change is still counted"), Capped.NumOverrides, Unlimited.Overrides.Num());
		});

		It(TEXT("Names a changed struct member by its own property and marks the struct above it as intermediate"), [this]()
		{
			const FStructProperty* StructProperty = nullptr;
			const FProperty* MemberProperty = nullptr;
			UClass* ComponentClass = FindComponentClassWithEditableStructMember(StructProperty, MemberProperty);
			ExpectNoException();
			if (!TestNotNull(TEXT("The text display component has an editable struct member"), ComponentClass))
			{
				return;
			}
			AddInfo(FString::Printf(TEXT("Fixture: %s, %s.%s"), *ComponentClass->GetName(), *StructProperty->GetName(), *MemberProperty->GetName()));

			// The component lives in the prefab, so the instance's copy is archetyped to it and records overrides.
			const FSceneGraphPrefabInfo Created = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Created.Prefab); };
			ExpectNoException();
			if (!Created.Prefab || !Created.RootEntity)
			{
				return;
			}
			FSceneGraphPrefabInfo Prefab;
			RaisedErrors->CaptureErrorsIn([this, &Created, &Prefab, ComponentClass]()
			{
				Subsystem->AddComponent(Created.RootEntity, ComponentClass);
				Subsystem->ApplyPrefabEdits(Created.Prefab);
				Prefab = Subsystem->GetPrefab(Created.Prefab);
			});
			ExpectNoException();
			if (!Prefab.GeneratedClass)
			{
				return;
			}
			UBaseEntity* Instance = PlaceScratchEntity(Prefab.GeneratedClass);
			ON_SCOPE_EXIT { DeleteScratchEntity(Instance); };
			ExpectNoException();
			if (!Instance)
			{
				return;
			}

			TArray<FSceneGraphEntityComponentInfo> Components;
			RaisedErrors->CaptureErrorsIn([this, &Components, Instance]() { Components = Subsystem->GetComponents(Instance); });
			ExpectNoException();
			const FSceneGraphEntityComponentInfo* ComponentInfo = Components.FindByPredicate(
				[ComponentClass](const FSceneGraphEntityComponentInfo& Candidate) { return Candidate.ComponentClass.Get() == ComponentClass; });
			if (!TestNotNull(TEXT("The instance carries the prefab's component"), ComponentInfo))
			{
				return;
			}
			UObject* Component = ComponentInfo->Component.Get();

			FPropertyVisitorPath MemberPath;
			MemberPath.Push(FPropertyVisitorInfo(StructProperty));
			MemberPath.Push(FPropertyVisitorInfo(MemberProperty));
			FOverridableManager::Get().OverrideProperty(Component, MemberPath);

			FSceneGraphOverrideList Overrides;
			RaisedErrors->CaptureErrorsIn([this, &Overrides, Instance]() { Overrides = Subsystem->GetPrefabOverrides(Instance); });
			ExpectNoException();
			const FSceneGraphOverrideEntry* Member = Overrides.Overrides.FindByPredicate([Component, MemberProperty](const FSceneGraphOverrideEntry& Entry)
			{
				return Entry.Object == Component && Entry.PropertyPath == MemberProperty->GetName();
			});
			if (TestNotNull(TEXT("The changed member is reported on the component"), Member))
			{
				TestEqual(TEXT("The member is replaced"), Member->Operation, ESceneGraphOverrideOperation::Replace);
				TestFalse(TEXT("The member is the change itself"), Member->bIntermediate);
				TestTrue(TEXT("The member resolves its property"), Member->bTopLevelPropertyResolved);
				TestFalse(TEXT("The member carries the details panel's label"), Member->DisplayName.IsEmpty());
			}
			const FSceneGraphOverrideEntry* Struct = Overrides.Overrides.FindByPredicate([Component, StructProperty](const FSceneGraphOverrideEntry& Entry)
			{
				return Entry.Object == Component && Entry.PropertyPath == StructProperty->GetName();
			});
			if (TestNotNull(TEXT("The struct above the member is reported"), Struct))
			{
				TestEqual(TEXT("The struct only records a change below it"), Struct->Operation, ESceneGraphOverrideOperation::Modified);
				TestTrue(TEXT("The struct is intermediate"), Struct->bIntermediate);
			}

			// The tree encoding reports the same change as a dot path on the component, counted once.
			FSceneGraphWorldTree Tree;
			RaisedErrors->CaptureErrorsIn([this, &Tree, Instance]() { Tree = Subsystem->DescribeWorld(Instance); });
			ExpectNoException();
			const FSceneGraphComponentDescription* Described = Tree.Entities.IsEmpty() ? nullptr : Tree.Entities[0].Components.FindByPredicate(
				[Component](const FSceneGraphComponentDescription& Candidate) { return Candidate.Component.Component.Get() == Component; });
			TestNotNull(TEXT("The instance root describes the component"), Described);
			if (Described == nullptr)
			{
				return;
			}
			const FString MemberPathString = StructProperty->GetName() + TEXT(".") + MemberProperty->GetName();
			TestTrue(TEXT("The description paths the member from the component's root"), Described->Overrides.ContainsByPredicate(
				[&MemberPathString](const FSceneGraphOverrideEntry& Entry) { return Entry.PropertyPath == MemberPathString && !Entry.bIntermediate; }));
			TestTrue(TEXT("The struct above the member is intermediate in the description"), Described->Overrides.ContainsByPredicate(
				[StructProperty](const FSceneGraphOverrideEntry& Entry) { return Entry.PropertyPath == StructProperty->GetName() && Entry.bIntermediate; }));
			TestNotEqual(TEXT("The component reports an overridden state"), Described->OverriddenState, FString(TEXT("NoOverrides")));
			TestTrue(TEXT("The change is counted"), Tree.NumOverriddenProperties >= 1);
		});

		It(TEXT("Raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]() { Subsystem->GetPrefabOverrides(nullptr); });
		});

		It(TEXT("Raises on a prefab's own contents rather than a placed instance"), [this]()
		{
			const FSceneGraphPrefabInfo Created = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Created.Prefab); };
			ExpectNoException();
			if (!Created.Prefab || !Created.RootEntity)
			{
				return;
			}

			ExpectRaise(TEXT("is not placed in a level"), [this, &Created]()
			{
				Subsystem->GetPrefabOverrides(Created.RootEntity);
			});
		});

		It(TEXT("Raises on a placed entity that is not a prefab instance"), [this]()
		{
			UBaseEntity* Entity = PlaceScratchEntity(verse::entity::StaticClass());
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			ExpectRaise(TEXT("is not the root entity of a prefab instance"), [this, Entity]() { Subsystem->GetPrefabOverrides(Entity); });
		});
	});

	Describe(TEXT("DescribeWorld"), [this]()
	{
		It(TEXT("Reports an entity added to a placed instance as an Add under the entities property, naming the added entity"), [this]()
		{
			const FSceneGraphPrefabInfo Prefab = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab.Prefab); };
			ExpectNoException();
			if (!Prefab.Prefab || !Prefab.GeneratedClass)
			{
				return;
			}
			UBaseEntity* Instance = PlaceScratchEntity(Prefab.GeneratedClass);
			ON_SCOPE_EXIT { DeleteScratchEntity(Instance); };
			ExpectNoException();
			if (!Instance)
			{
				return;
			}
			// Deleting the instance takes the added child with it.
			UBaseEntity* Added = PlaceScratchEntity(verse::entity::StaticClass(), Instance);
			ExpectNoException();
			if (!Added)
			{
				return;
			}

			FSceneGraphWorldTree Tree;
			RaisedErrors->CaptureErrorsIn([this, &Tree, Instance]() { Tree = Subsystem->DescribeWorld(Instance, /*MaxDepth=*/ 0); });
			ExpectNoException();
			if (!TestEqual(TEXT("The instance root is described"), Tree.Entities.Num(), 1))
			{
				return;
			}
			const FSceneGraphEntityDescription& Root = Tree.Entities[0];
			const FString EntitiesProperty = verse::entity::GetOwnedEntitiesPropertyFName().ToString();
			const FSceneGraphOverrideEntry* AddEntry = Root.Overrides.FindByPredicate([Added](const FSceneGraphOverrideEntry& Entry) { return Entry.SubObject == Added; });
			if (!TestNotNull(TEXT("The added entity is reported"), AddEntry))
			{
				return;
			}
			TestEqual(TEXT("The entry is an Add"), AddEntry->Operation, ESceneGraphOverrideOperation::Add);
			TestFalse(TEXT("The Add is the change itself"), AddEntry->bIntermediate);
			TestEqual(TEXT("The entry is pathed under the entities property by the entity's exported reference"), AddEntry->PropertyPath, EntitiesProperty + TEXT(".") + FObjectPropertyBase::GetExportPath(Added));
			TestEqual(TEXT("The top-level property is the entities property"), AddEntry->TopLevelProperty, EntitiesProperty);
			TestTrue(TEXT("The entities property itself is intermediate"), Root.Overrides.ContainsByPredicate(
				[&EntitiesProperty](const FSceneGraphOverrideEntry& Entry) { return Entry.PropertyPath == EntitiesProperty && Entry.bIntermediate; }));
			// The override system never records a node for an always-overridden property, so none may be reported as a change.
			const FString AlwaysOverriddenProperty = verse::entity::GetSaveOwnedEntitiesAsExternalFilesFName().ToString();
			TestFalse(TEXT("An always-overridden property without a recorded change is not listed"), Root.Overrides.ContainsByPredicate(
				[&AlwaysOverriddenProperty](const FSceneGraphOverrideEntry& Entry) { return Entry.PropertyPath == AlwaysOverriddenProperty; }));
		});

		It(TEXT("Keeps entries on their own object and does not list a removed component"), [this]()
		{
			const FStructProperty* StructProperty = nullptr;
			const FProperty* MemberProperty = nullptr;
			UClass* ComponentClass = FindComponentClassWithEditableStructMember(StructProperty, MemberProperty);
			ExpectNoException();
			if (!TestNotNull(TEXT("The text display component has an editable struct member"), ComponentClass))
			{
				return;
			}

			const FSceneGraphPrefabInfo Created = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Created.Prefab); };
			ExpectNoException();
			if (!Created.Prefab || !Created.RootEntity)
			{
				return;
			}
			FSceneGraphPrefabInfo Prefab;
			RaisedErrors->CaptureErrorsIn([this, &Created, &Prefab, ComponentClass]()
			{
				Subsystem->AddComponent(Created.RootEntity, ComponentClass);
				Subsystem->ApplyPrefabEdits(Created.Prefab);
				Prefab = Subsystem->GetPrefab(Created.Prefab);
			});
			ExpectNoException();
			if (!Prefab.GeneratedClass)
			{
				return;
			}
			UBaseEntity* Instance = PlaceScratchEntity(Prefab.GeneratedClass);
			ON_SCOPE_EXIT { DeleteScratchEntity(Instance); };
			ExpectNoException();
			if (!Instance)
			{
				return;
			}
			TArray<FSceneGraphEntityComponentInfo> Components;
			RaisedErrors->CaptureErrorsIn([this, &Components, Instance]() { Components = Subsystem->GetComponents(Instance); });
			ExpectNoException();
			const FSceneGraphEntityComponentInfo* ComponentInfo = Components.FindByPredicate(
				[ComponentClass](const FSceneGraphEntityComponentInfo& Candidate) { return Candidate.ComponentClass.Get() == ComponentClass; });
			if (!TestNotNull(TEXT("The instance carries the prefab's component"), ComponentInfo))
			{
				return;
			}
			UObject* Component = ComponentInfo->Component.Get();

			// Overriding the struct records it as Modified with every member below it, so the component has entries to check.
			FPropertyVisitorPath StructPath;
			StructPath.Push(FPropertyVisitorInfo(StructProperty));
			FOverridableManager::Get().OverrideProperty(Component, StructPath);

			FSceneGraphWorldTree Tree;
			RaisedErrors->CaptureErrorsIn([this, &Tree, Instance]() { Tree = Subsystem->DescribeWorld(Instance, /*MaxDepth=*/ 0); });
			ExpectNoException();
			if (!TestEqual(TEXT("The instance root is described"), Tree.Entities.Num(), 1))
			{
				return;
			}
			const FSceneGraphEntityDescription& Root = Tree.Entities[0];
			const FSceneGraphComponentDescription* Described = Root.Components.FindByPredicate(
				[Component](const FSceneGraphComponentDescription& Candidate) { return Candidate.Component.Component.Get() == Component; });
			if (!TestNotNull(TEXT("The instance root describes the component"), Described))
			{
				return;
			}
			const FString StructName = StructProperty->GetName();
			TestTrue(TEXT("The overridden struct is reported as an intermediate"), Described->Overrides.ContainsByPredicate(
				[&StructName](const FSceneGraphOverrideEntry& Entry) { return Entry.PropertyPath == StructName && Entry.bIntermediate; }));
			TestTrue(TEXT("The struct's members are reported below it"), Described->Overrides.ContainsByPredicate(
				[&StructName](const FSceneGraphOverrideEntry& Entry) { return Entry.PropertyPath.StartsWith(StructName + TEXT(".")) && !Entry.bIntermediate; }));
			TestTrue(TEXT("Every entry on the root is recorded on the root"), !Root.Overrides.ContainsByPredicate(
				[Instance](const FSceneGraphOverrideEntry& Entry) { return Entry.Object.Get() != Instance; }));
			for (const FSceneGraphComponentDescription& ComponentDescription : Root.Components)
			{
				const UObject* Owner = ComponentDescription.Component.Component.Get();
				TestTrue(TEXT("Every entry on a component is recorded on that component"), !ComponentDescription.Overrides.ContainsByPredicate(
					[Owner](const FSceneGraphOverrideEntry& Entry) { return Entry.Object.Get() != Owner; }));
			}

			// Removing the prefab's component from the instance records a Remove the visitor cannot reach: only the
			// components property reports that something below it changed.
			FSceneGraphWorldTree AfterRemoval;
			RaisedErrors->CaptureErrorsIn([this, &AfterRemoval, Instance, ComponentClass]()
			{
				Subsystem->RemoveComponent(Instance, ComponentClass);
				AfterRemoval = Subsystem->DescribeWorld(Instance, /*MaxDepth=*/ 0);
			});
			ExpectNoException();
			if (!TestEqual(TEXT("The instance root is described after the removal"), AfterRemoval.Entities.Num(), 1))
			{
				return;
			}
			const FString ComponentsProperty = verse::entity::GetComponentsPropertyFName().ToString();
			TestFalse(TEXT("No Remove entry is listed"), AfterRemoval.Entities[0].Overrides.ContainsByPredicate(
				[](const FSceneGraphOverrideEntry& Entry) { return Entry.Operation == ESceneGraphOverrideOperation::Remove; }));
			TestTrue(TEXT("The components property reports a change below it"), AfterRemoval.Entities[0].Overrides.ContainsByPredicate(
				[&ComponentsProperty](const FSceneGraphOverrideEntry& Entry) { return Entry.PropertyPath == ComponentsProperty && Entry.bIntermediate; }));
		});

		It(TEXT("Reports a plain entity's transform component as an Add under the components property, naming the component"), [this]()
		{
			UBaseEntity* Entity = PlaceScratchEntity(verse::entity::StaticClass());
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}
			TArray<FSceneGraphEntityComponentInfo> Components;
			RaisedErrors->CaptureErrorsIn([this, &Components, Entity]() { Components = Subsystem->GetComponents(Entity); });
			ExpectNoException();
			if (!TestEqual(TEXT("The placed entity carries its transform component"), Components.Num(), 1))
			{
				return;
			}
			const UObject* Transform = Components[0].Component.Get();

			FSceneGraphWorldTree Tree;
			RaisedErrors->CaptureErrorsIn([this, &Tree, Entity]() { Tree = Subsystem->DescribeWorld(Entity, /*MaxDepth=*/ 0); });
			ExpectNoException();
			if (!TestEqual(TEXT("The entity is described"), Tree.Entities.Num(), 1))
			{
				return;
			}
			const FString ComponentsProperty = verse::entity::GetComponentsPropertyFName().ToString();
			const FSceneGraphOverrideEntry* AddEntry = Tree.Entities[0].Overrides.FindByPredicate(
				[Transform](const FSceneGraphOverrideEntry& Entry) { return Entry.SubObject == Transform; });
			if (!TestNotNull(TEXT("The added component is reported"), AddEntry))
			{
				return;
			}
			TestEqual(TEXT("The entry is an Add"), AddEntry->Operation, ESceneGraphOverrideOperation::Add);
			TestEqual(TEXT("The entry is pathed under the components property by the component's exported reference"), AddEntry->PropertyPath, ComponentsProperty + TEXT(".") + FObjectPropertyBase::GetExportPath(Transform));
			TestTrue(TEXT("The Add is counted"), Tree.NumOverriddenProperties >= 1);
		});
	});

	Describe(TEXT("DescribeArchetypeGraph"), [this]()
	{
		It(TEXT("Describes a prefab's contents from its root entity, each object owned by the prefab's default object"), [this]()
		{
			const FSceneGraphPrefabInfo Created = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Created.Prefab); };
			ExpectNoException();
			if (!Created.Prefab || !Created.RootEntity)
			{
				return;
			}
			FSceneGraphEntityInfo Child;
			RaisedErrors->CaptureErrorsIn([this, &Child, &Created]()
			{
				Child = Subsystem->CreateEntity(verse::entity::StaticClass(), FTransform::Identity, TEXT("ArchetypeChild"), Created.RootEntity);
			});
			ExpectNoException();
			if (!Child.Entity)
			{
				return;
			}

			FSceneGraphArchetypeReport Report;
			RaisedErrors->CaptureErrorsIn([this, &Report, &Created]() { Report = Subsystem->DescribeArchetypeGraph(Created.RootEntity); });
			ExpectNoException();
			TestEqual(TEXT("The root and the child are visited"), Report.NumEntitiesVisited, 2);
			const FSceneGraphArchetypeObject* RootRecord = Report.Objects.FindByPredicate(
				[&Created](const FSceneGraphArchetypeObject& Record) { return Record.Object.Get() == Created.RootEntity.Get(); });
			const FSceneGraphArchetypeObject* ChildRecord = Report.Objects.FindByPredicate(
				[&Child](const FSceneGraphArchetypeObject& Record) { return Record.Object.Get() == Child.Entity.Get(); });
			if (!TestNotNull(TEXT("The root has a record"), RootRecord) || !TestNotNull(TEXT("The child has a record"), ChildRecord))
			{
				return;
			}
			TestTrue(TEXT("The root is the prefab's class default object"), RootRecord->bIsClassDefaultObject);
			TestSamePtr(TEXT("The root's class is the prefab's"), RootRecord->ClassPrefab.Get(), Created.Prefab.Get());
			TestSamePtr(TEXT("The child is owned by the root"), ChildRecord->OwningClassDefaultObject.Get(), static_cast<UObject*>(Created.RootEntity.Get()));
			TestSamePtr(TEXT("The child's owning prefab is the prefab"), ChildRecord->OwningPrefab.Get(), Created.Prefab.Get());
			TestFalse(TEXT("The child has a path inside the default object"), ChildRecord->PathWithinOwningClassDefaultObject.IsEmpty());
			TestSamePtr(TEXT("The child's parent is the root"), ChildRecord->ParentEntity.Get(), Created.RootEntity.Get());
		});
	});

	Describe(TEXT("DescribePrefabPackingContext"), [this]()
	{
		It(TEXT("Lists the derived prefab and the placed instances, flagging the derived and the nested ones"), [this]()
		{
			const FSceneGraphPrefabInfo Base = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Base.Prefab); };
			ExpectNoException();
			if (!Base.Prefab || !Base.GeneratedClass || !Base.RootEntity)
			{
				return;
			}
			FSceneGraphPrefabInfo Derived;
			ON_SCOPE_EXIT { DeleteScratchPrefab(Derived.Prefab); };
			const FString AssetName = UniqueAssetName();
			RaisedErrors->CaptureErrorsIn([this, &Derived, &AssetName, &Base]() { Derived = Subsystem->CreatePrefab(PrefabScratchFolder, AssetName, Base.GeneratedClass); });
			ExpectNoException();
			if (!Derived.Prefab || !Derived.GeneratedClass)
			{
				return;
			}
			UBaseEntity* Instance = PlaceScratchEntity(Base.GeneratedClass);
			ON_SCOPE_EXIT { DeleteScratchEntity(Instance); };
			UBaseEntity* DerivedInstance = PlaceScratchEntity(Derived.GeneratedClass);
			ON_SCOPE_EXIT { DeleteScratchEntity(DerivedInstance); };
			ExpectNoException();
			if (!Instance || !DerivedInstance)
			{
				return;
			}
			// Deleting the instance takes the nested placement with it.
			UBaseEntity* Nested = PlaceScratchEntity(Base.GeneratedClass, Instance);
			ExpectNoException();
			if (!Nested)
			{
				return;
			}

			FSceneGraphPrefabPackingContext Context;
			RaisedErrors->CaptureErrorsIn([this, &Context, &Base]() { Context = Subsystem->DescribePrefabPackingContext(Base.Prefab); });
			ExpectNoException();
			TestSamePtr(TEXT("The context names the prefab"), Context.Prefab.Prefab.Get(), Base.Prefab.Get());
			TestTrue(TEXT("The prefab's package is loaded"), Context.Package.bLoaded);
			TestFalse(TEXT("A chain ending at the native entity class is not unresolved"), Context.CoverageGaps.Contains(ESceneGraphCoverageGap::ParentClassUnresolved));
			const FSceneGraphDerivedPrefab* DerivedEntry = Context.DerivedPrefabs.FindByPredicate(
				[&Derived](const FSceneGraphDerivedPrefab& Entry) { return Entry.PrefabPath == FSoftObjectPath(Derived.Prefab.Get()); });
			if (TestNotNull(TEXT("The derived prefab is listed"), DerivedEntry))
			{
				TestEqual(TEXT("It derives directly"), DerivedEntry->InheritanceDepth, 1);
				TestEqual(TEXT("Its parent class is the prefab's class"), DerivedEntry->ParentClassPath.ToString(), Base.GeneratedClass->GetPathName());
			}
			TestTrue(TEXT("The derived count covers it"), Context.NumDerivedPrefabs >= 1);
			TestEqual(TEXT("The three placements are counted"), Context.NumLoadedPlacements, 3);
			auto FindPlacement = [&Context](UBaseEntity* Entity)
			{
				return Context.LoadedPlacements.FindByPredicate([Entity](const FSceneGraphPackingPlacement& Placement) { return Placement.Entity.Entity.Get() == Entity; });
			};
			const FSceneGraphPackingPlacement* Plain = FindPlacement(Instance);
			const FSceneGraphPackingPlacement* OfDerived = FindPlacement(DerivedInstance);
			const FSceneGraphPackingPlacement* Inner = FindPlacement(Nested);
			if (!TestNotNull(TEXT("The instance is listed"), Plain) || !TestNotNull(TEXT("The derived instance is listed"), OfDerived) ||
				!TestNotNull(TEXT("The nested placement is listed"), Inner))
			{
				return;
			}
			TestSamePtr(TEXT("The instance's archetype is the prefab's default object"), Plain->Archetype.Get(), static_cast<UObject*>(Base.RootEntity.Get()));
			TestFalse(TEXT("The instance is of the exact class"), Plain->bDerivedClass);
			TestFalse(TEXT("The instance is not nested"), Plain->bNestedInPrefab);
			TestTrue(TEXT("The derived instance is flagged derived"), OfDerived->bDerivedClass);
			TestTrue(TEXT("The nested placement is flagged nested"), Inner->bNestedInPrefab);
			TestFalse(TEXT("The nested placement's package is known"), Inner->Package.PackageName.IsEmpty());
		});

		It(TEXT("Returns the counts alone with a zero cap"), [this]()
		{
			const FSceneGraphPrefabInfo Base = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Base.Prefab); };
			ExpectNoException();
			if (!Base.Prefab || !Base.GeneratedClass)
			{
				return;
			}
			UBaseEntity* Instance = PlaceScratchEntity(Base.GeneratedClass);
			ON_SCOPE_EXIT { DeleteScratchEntity(Instance); };
			ExpectNoException();
			if (!Instance)
			{
				return;
			}
			FSceneGraphPrefabPackingContext Context;
			RaisedErrors->CaptureErrorsIn([this, &Context, &Base]() { Context = Subsystem->DescribePrefabPackingContext(Base.Prefab, /*MaxResults=*/ 0); });
			ExpectNoException();
			TestEqual(TEXT("The placement is counted"), Context.NumLoadedPlacements, 1);
			TestTrue(TEXT("No placement is listed"), Context.LoadedPlacements.IsEmpty());
			TestTrue(TEXT("No derived prefab is listed"), Context.DerivedPrefabs.IsEmpty());
			TestTrue(TEXT("No referencer is listed"), Context.ReferencerPackages.IsEmpty());
		});

		It(TEXT("Refuses a null prefab"), [this]()
		{
			ExpectRaise(TEXT("No prefab"), [this]() { Subsystem->DescribePrefabPackingContext(nullptr); });
		});
	});

	Describe(TEXT("Inspection helpers"), [this]()
	{
		It(TEXT("Reads the Verse metadata saved on the asset in each of its states"), [this]()
		{
			const FSceneGraphPrefabInfo Created = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Created.Prefab); };
			ExpectNoException();
			if (!Created.Prefab)
			{
				return;
			}
			auto Metadata = [&Created](const FAssetData& Data)
			{
				FSceneGraphPrefabDescription PrefabDescription;
				UE::SceneGraphScripting::ReadPrefabVerseData(Created.Prefab, Data, PrefabDescription);
				return PrefabDescription;
			};
			auto AssetWithTags = [](FAssetDataTagMap Tags)
			{
				return FAssetData(TEXT("/Temp/SceneGraphInspection"), TEXT("/Temp"), TEXT("SceneGraphInspection"), UEntityPrefab::StaticClass()->GetClassPathName(), MoveTemp(Tags));
			};
			const FSceneGraphPrefabDescription MissingEntry = Metadata(FAssetData());
			TestTrue(TEXT("A missing registry entry is a gap, not a read"),
				!MissingEntry.bVerseDataFromLastSave && MissingEntry.CoverageGaps.Contains(ESceneGraphCoverageGap::VerseRegistryEntryUnavailable));
			const FSceneGraphPrefabDescription MissingTag = Metadata(AssetWithTags({}));
			TestTrue(TEXT("An entry without the tag is a gap"),
				!MissingTag.bVerseDataFromLastSave && MissingTag.CoverageGaps.Contains(ESceneGraphCoverageGap::MissingVerseMetadata));
			FAssetDataTagMap Tags;
			Tags.Add(EntityPrefabMetaData::Name_EntityPrefabMetaDataAssetRegistryTag.Resolve(), TEXT("not a struct"));
			const FSceneGraphPrefabDescription Malformed = Metadata(AssetWithTags(Tags));
			TestTrue(TEXT("Malformed metadata is a gap"),
				!Malformed.bVerseDataFromLastSave && Malformed.CoverageGaps.Contains(ESceneGraphCoverageGap::InvalidVerseMetadata));
			Tags.FindChecked(EntityPrefabMetaData::Name_EntityPrefabMetaDataAssetRegistryTag.Resolve()) = TEXT("(bIsConcrete=True)");
			const FSceneGraphPrefabDescription Valid = Metadata(AssetWithTags(Tags));
			TestTrue(TEXT("Valid metadata is read"), Valid.bVerseDataFromLastSave && Valid.bIsConcrete);
			TestTrue(TEXT("Valid metadata leaves no gap"), Valid.CoverageGaps.IsEmpty());
			Tags.FindChecked(EntityPrefabMetaData::Name_EntityPrefabMetaDataAssetRegistryTag.Resolve()) = TEXT("(bIsConcrete=True) trailing");
			TestFalse(TEXT("Trailing text is not valid metadata"), Metadata(AssetWithTags(Tags)).bVerseDataFromLastSave);
		});

		It(TEXT("Discloses partial findings when a walk left entities out"), [this]()
		{
			const FSceneGraphPrefabInfo Created = CreateScratchPrefab();
			ON_SCOPE_EXIT { DeleteScratchPrefab(Created.Prefab); };
			ExpectNoException();
			if (!Created.Prefab || !Created.GeneratedClass)
			{
				return;
			}
			auto HasPartialFinding = [](const FSceneGraphPrefabDescription& PrefabDescription)
			{
				return PrefabDescription.Findings.ContainsByPredicate([](const FSceneGraphFinding& Finding) { return Finding.Code == TEXT("FindingsPartialDueToTruncation"); });
			};

			// Depth limited: the child is counted but not returned.
			verse::entity* Root = NewObject<verse::entity>();
			verse::entity* Child = NewObject<verse::entity>(Root);
			if (!TestTrue(TEXT("The child is attached"), Root->AddEntitiesNative({ Child })))
			{
				return;
			}
			UE::SceneGraphScripting::FWalkOptions Options;
			Options.MaxDepth = 0;
			FSceneGraphPrefabDescription DepthLimited;
			DepthLimited.Prefab.Prefab = Created.Prefab;
			DepthLimited.NumEntitiesExpanded = 2;
			UE::SceneGraphScripting::FWalkCounters Counters;
			UE::SceneGraphScripting::WalkEntityTree(Root, nullptr, {}, Root->GetPackage(), Options, DepthLimited.Entities, Counters);
			DepthLimited.NumEntitiesReturned = DepthLimited.Entities.Num();
			UE::SceneGraphScripting::AppendCoverageGaps(DepthLimited.CoverageGaps, Counters.CoverageGaps);
			UE::SceneGraphScripting::LintPrefabDescription(Created.Prefab, DepthLimited);
			TestTrue(TEXT("A depth-limited walk discloses partial findings"), HasPartialFinding(DepthLimited));

			// Nested contents omitted: a placement of the prefab inside another placement of it, walked as a world.
			UClass* FixtureClass = Created.GeneratedClass.Get();
			verse::entity* Placement = NewObject<verse::entity>(GetTransientPackage(), FixtureClass);
			verse::entity* NestedPlacement = NewObject<verse::entity>(Placement, FixtureClass);
			verse::entity* Interior = NewObject<verse::entity>(NestedPlacement);
			if (!TestTrue(TEXT("The nested placement is attached"), Placement->AddEntitiesNative({ NestedPlacement }) && NestedPlacement->AddEntitiesNative({ Interior })))
			{
				return;
			}
			Options = {};
			Options.bWorld = true;
			Counters = {};
			FSceneGraphPrefabDescription NestedLimited;
			NestedLimited.Prefab.Prefab = Created.Prefab;
			NestedLimited.NumEntitiesExpanded = 3;
			UE::SceneGraphScripting::WalkEntityTree(Placement, nullptr, {}, Placement->GetPackage(), Options, NestedLimited.Entities, Counters);
			NestedLimited.NumEntitiesReturned = NestedLimited.Entities.Num();
			UE::SceneGraphScripting::AppendCoverageGaps(NestedLimited.CoverageGaps, Counters.CoverageGaps);
			UE::SceneGraphScripting::LintPrefabDescription(Created.Prefab, NestedLimited);
			TestTrue(TEXT("A walk that skipped nested contents discloses partial findings"), HasPartialFinding(NestedLimited));
		});
	});

	Describe(TEXT("Prefab package guard"), [this]()
	{
		It(TEXT("Reports a generated class without a blueprint as another prefab's object, unless the class is cooked"), [this]()
		{
			UPackage* Package = CreatePackage(*FString::Printf(TEXT("/Temp/%s"), *UniqueAssetName()));
			if (Package == nullptr)
			{
				AddError(TEXT("Could not create the scratch package"));
				return;
			}
			// Not transient: the guard leaves transient objects out.
			UBlueprintGeneratedClass* GeneratedClass = NewObject<UBlueprintGeneratedClass>(Package, TEXT("PackageGuardSpecClass_C"));
			if (GeneratedClass == nullptr)
			{
				AddError(TEXT("Could not create the scratch class"));
				return;
			}
			ON_SCOPE_EXIT
			{
				GeneratedClass->MarkAsGarbage();
				Package->SetDirtyFlag(false);
			};
			const FName OwnerName(TEXT("PackageGuardSpecOwner"));

			const TArray<FString> WithoutBlueprint = UEntityPrefab::FindOtherPrefabObjectsInPackage(Package->GetFName(), OwnerName);
			TestTrue(TEXT("A class whose blueprint is gone is reported"), WithoutBlueprint.Num() == 1 && WithoutBlueprint[0] == GeneratedClass->GetName());

			GeneratedClass->bCooked = true;
			const TArray<FString> Cooked = UEntityPrefab::FindOtherPrefabObjectsInPackage(Package->GetFName(), OwnerName);
			TestTrue(TEXT("A cooked class, which never has a blueprint, is not reported"), Cooked.IsEmpty());
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
