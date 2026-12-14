// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Component.h"
#include "Components/AssetComponentHelpers.h"
#include "Containers/Set.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "DataStorage/Features.h"
#include "Editor.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementVisibilityColumns.h"
#include "Elements/Framework/TypedElementHandle.h"
#include "Elements/Framework/TypedElementRegistry.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementWorldInterface.h"
#include "Engine/Level.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityNameHelpers.h"
#include "EntityPrefab.h"
#include "EntityTypedElementSupport.h"
#include "Factories/TedsEditorHierarchyFactory.h"
#include "FileHelpers.h"
#include "GameFramework/Actor.h"
#include "Interfaces/IPluginManager.h"
#include "LevelEditorSubsystem.h"
#include "LevelEntity.h"
#include "Math/Rotator.h"
#include "Math/Transform.h"
#include "MeshEntityComponent.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "SceneGraph/SceneGraphEditorSubsystem.h"
#include "SceneGraph/Scripting/SceneGraphScripting.h"
#include "SceneGraph/Scripting/SceneGraphScriptingArchetypes.h"
#include "SceneGraph/Scripting/SceneGraphScriptingOverrides.h"
#include "SceneGraph/Scripting/SceneGraphScriptingVerseAccess.h"
#include "SceneGraphUtil.h"
#include "SimulationEntity.h"
#include "SphereLightEntityComponent.h"
#include "SpotLightEntityComponent.h"
#include "TagComponent.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Tests/SceneGraphEditorSubsystemTestUtils.h"
#include "Tests/TestAssetSandbox.h"
#include "TransformEntityComponent.h"
#include "UObject/OverridableManager.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/Package.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseAccessSpecifier.h"

#if WITH_DEV_AUTOMATION_TESTS

BEGIN_DEFINE_SPEC(
	FSceneGraphEditorSubsystemEntitySpec,
	TEXT("AIAssistant.Toolsets.SceneGraph.Entity"),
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
		// Keep ErrorMessage out of the failure text: the expected message above would swallow the failure.
		if (!TestTrue(TEXT("The raised error contains the expected text"), Raised.Contains(ErrorMessage)))
		{
			AddInfo(FString::Printf(TEXT("Expected '%s' in '%s'"), *ErrorMessage, *Raised));
		}
		RaisedErrors = MakeUnique<UE::SceneGraphEditorSubsystem::Tests::FRaisedErrors>();
		return Raised;
	}

	// Creates a scratch entity (a transform component is auto-added) and returns it, null on failure.
	// The caller asserts via ExpectNoException and cleans up with DeleteScratchEntity.
	UBaseEntity* CreateScratchEntity()
	{
		check(RaisedErrors.IsValid());
		FSceneGraphEntityInfo Created;
		RaisedErrors->CaptureErrorsIn([this, &Created]()
		{
			Created = Subsystem->CreateEntity(
				verse::entity::StaticClass(), FTransform::Identity, TEXT("ToolsetPropTest"));
		});
		return Created.Entity;
	}

	void DeleteScratchEntity(UBaseEntity* Entity)
	{
		check(RaisedErrors.IsValid());
		if (!Entity)
		{
			return;
		}
		RaisedErrors->CaptureErrorsIn([this, Entity]() { Subsystem->DeleteEntity(Entity); });
	}

	ULevel* GetEditorPersistentLevel()
	{
		UWorld* World = UE::SceneGraphScripting::FindEditorWorld();
		return World ? World->PersistentLevel : nullptr;
	}

	// Creates an empty Verse prefab asset and returns its template root entity, the generated class's
	// default object that the prefab's contents hang off. Null if the asset could not be created. The
	// caller cleans up with DeleteScratchPrefab.
	UBaseEntity* CreateScratchPrefab(UEntityPrefab*& OutPrefab)
	{
		// FKismetEditorUtilities::CreateBlueprint asserts (fatally) on a name already present in the
		// package, so give every run its own asset.
		const FString AssetName = FString::Printf(
			TEXT("SceneGraphEditorSubsystemSpecPrefab_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
		OutPrefab = UE::SceneGraphUtil::CreateEmptyPrefab(
			AssetName, FString::Printf(TEXT("/Temp/SceneGraphEditorSubsystemSpec/%s"), *AssetName));
		return OutPrefab && OutPrefab->GeneratedClass
			? Cast<UBaseEntity>(OutPrefab->GeneratedClass->GetDefaultObject())
			: nullptr;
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

	// Creates an entity under Parent and returns it, null on failure. The caller asserts via ExpectNoException.
	UBaseEntity* CreateChildEntity(UBaseEntity* Parent, const TCHAR* Name)
	{
		check(RaisedErrors.IsValid());
		FSceneGraphEntityInfo Created;
		RaisedErrors->CaptureErrorsIn([this, &Created, Parent, Name]()
		{
			Created = Subsystem->CreateEntity(verse::entity::StaticClass(), FTransform::Identity, Name, Parent);
		});
		return Created.Entity;
	}

	// The first component of Entity (CreateEntity auto-adds a transform component), null when it has none.
	UObject* GetFirstComponent(UBaseEntity* Entity)
	{
		check(RaisedErrors.IsValid());
		TArray<FSceneGraphEntityComponentInfo> Components;
		RaisedErrors->CaptureErrorsIn([this, &Components, Entity]() { Components = Subsystem->GetComponents(Entity); });
		return Components.IsEmpty() ? nullptr : Components[0].Component.Get();
	}

	// Where an object is stored. The home file is the level's or the prefab's.
	enum class EStorage : uint8
	{
		HomeFile,
		TopOfExternalFile,
		InsideExternalFile,
	};

	// Checks one entity of a DescribeWorld or DescribePrefab result against where it is stored.
	void TestEntityStorage(const FString& What, const FSceneGraphEntityDescription& Entity, EStorage Storage, const UPackage* StoragePackage)
	{
		TestTrue(*(What + TEXT(": in an external package")), Entity.bInExternalPackage == (Storage != EStorage::HomeFile));
		TestTrue(*(What + TEXT(": top entity of an external package")), Entity.bIsTopEntityOfExternalPackage == (Storage == EStorage::TopOfExternalFile));
		TestEqual(*(What + TEXT(": package")), Entity.PackageName, GetNameSafe(StoragePackage));
	}

	// Checks what DescribeArchetypeChain reports for Object against where it is stored.
	void TestArchetypeStorage(const FString& What, UObject* Object, EStorage Storage, const UPackage* StoragePackage, const UPackage* HomePackage)
	{
		check(RaisedErrors.IsValid());
		if (Object == nullptr)
		{
			AddError(What + TEXT(": no object to describe"));
			return;
		}
		FSceneGraphArchetypeReport Report;
		RaisedErrors->CaptureErrorsIn([this, &Report, Object]() { Report = Subsystem->DescribeArchetypeChain(Object); });
		ExpectNoException();
		if (!TestTrue(*(What + TEXT(": the archetype chain starts with it")), !Report.Objects.IsEmpty()))
		{
			return;
		}
		const FSceneGraphArchetypeObject& Record = Report.Objects[0];
		TestTrue(*(What + TEXT(": in an external package, per the archetype chain")), Record.bInExternalPackage == (Storage != EStorage::HomeFile));
		TestTrue(*(What + TEXT(": top object of an external package")), Record.bIsTopObjectOfExternalPackage == (Storage == EStorage::TopOfExternalFile));
		TestEqual(*(What + TEXT(": storage package")), Record.StoragePackageName, GetNameSafe(StoragePackage));
		TestEqual(*(What + TEXT(": outer package")), Record.OuterPackageName, GetNameSafe(HomePackage));
	}

	// SaveEntities refuses Entity. The text names the entity so one spec can expect several refusals.
	void ExpectSaveRefused(UBaseEntity* Entity)
	{
		ExpectRaise(FString::Printf(TEXT("'%s' has no file of its own"), *Entity->GetPathName()), [this, Entity]() { Subsystem->SaveEntities({ Entity }); });
	}

private:
	TUniquePtr<UE::SceneGraphEditorSubsystem::Tests::FRaisedErrors> RaisedErrors;
	TUniquePtr<UE::SceneGraphEditorSubsystem::Tests::FScopedLevelDirtyFlag> LevelDirtyFlag;
	USceneGraphEditorSubsystem* Subsystem = nullptr;

END_DEFINE_SPEC(FSceneGraphEditorSubsystemEntitySpec)

void FSceneGraphEditorSubsystemEntitySpec::Define()
{
	BeforeEach([this]()
	{
		Subsystem = UE::SceneGraphEditorSubsystem::Tests::GetSubsystem();
		check(Subsystem);
		RaisedErrors = MakeUnique<UE::SceneGraphEditorSubsystem::Tests::FRaisedErrors>();
		LevelDirtyFlag = MakeUnique<UE::SceneGraphEditorSubsystem::Tests::FScopedLevelDirtyFlag>();
	});

	AfterEach([this]()
	{
		LevelDirtyFlag.Reset();
		if (RaisedErrors.IsValid())
		{
			ExpectNoException();
		}
	});

	Describe(TEXT("ListEntities"), [this]()
	{
		It(TEXT("Returns without error on a level with no Scene Graph"), [this]()
		{
			FSceneGraphEntityList Result;
			RaisedErrors->CaptureErrorsIn([this, &Result]() { Result = Subsystem->ListEntities(); });
			ExpectNoException();  // empty is a valid result; absence of a Scene Graph is not an error
		});

		It(TEXT("Returns empty for a name filter that matches nothing"), [this]()
		{
			FSceneGraphEntityList Result;
			RaisedErrors->CaptureErrorsIn([this, &Result]()
			{
				Result = Subsystem->ListEntities(/*RootEntity=*/ nullptr, TEXT("NoSuchEntity_ZZZ"));
			});
			ExpectNoException();
			TestTrue(TEXT("No matches yields empty"), Result.Entities.IsEmpty());
		});

		It(TEXT("Counts matches past MaxResults"), [this]()
		{
			UBaseEntity* First = CreateScratchEntity();
			UBaseEntity* Second = CreateScratchEntity();
			ON_SCOPE_EXIT
			{
				DeleteScratchEntity(First);
				DeleteScratchEntity(Second);
			};
			ExpectNoException();
			if (!First || !Second)
			{
				return;
			}

			// Both scratch entities share the name prefix CreateScratchEntity gives, so the filter matches at least two.
			FSceneGraphEntityList Result;
			RaisedErrors->CaptureErrorsIn([this, &Result]()
			{
				Result = Subsystem->ListEntities(/*RootEntity=*/ nullptr, TEXT("ToolsetPropTest"), /*InstanceOfPrefabFilter=*/ nullptr, /*bRecursive=*/ true, /*MaxResults=*/ 1);
			});
			ExpectNoException();
			TestEqual(TEXT("One entity is returned"), Result.Entities.Num(), 1);
			TestTrue(TEXT("Every match is still counted"), Result.NumMatchingEntities >= 2);
		});

		It(TEXT("Raises on a class-default root that is not a prefab template"), [this]()
		{
			UBaseEntity* DefaultEntity = Cast<UBaseEntity>(verse::entity::StaticClass()->GetDefaultObject());
			if (!DefaultEntity)
			{
				return;
			}
			FSceneGraphEntityList Result;
			ExpectRaise(TEXT("class-default"), [this, &Result, DefaultEntity]() { Result = Subsystem->ListEntities(DefaultEntity); });
			TestTrue(TEXT("No entities are returned"), Result.Entities.IsEmpty());
		});
	});

	Describe(TEXT("DescribeWorld"), [this]()
	{
		It(TEXT("Walks every loaded level and reaches a created entity with its position"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!TestNotNull(TEXT("Scratch entity created"), Entity))
			{
				return;
			}

			FSceneGraphWorldTree Tree;
			RaisedErrors->CaptureErrorsIn([this, &Tree]() { Tree = Subsystem->DescribeWorld(); });
			ExpectNoException();
			TestFalse(TEXT("At least one level has a scene graph"), Tree.Levels.IsEmpty());
			TestEqual(TEXT("The returned count is reported"), Tree.NumEntitiesReturned, Tree.Entities.Num());

			const FSceneGraphEntityDescription* Found = Tree.Entities.FindByPredicate(
				[Entity](const FSceneGraphEntityDescription& Candidate) { return Candidate.Entity.Entity == Entity; });
			if (!TestNotNull(TEXT("The created entity is in the tree"), Found))
			{
				return;
			}
			TestEqual(TEXT("The entity is authored in the level"), Found->Origin, ESceneGraphEntityOrigin::AuthoredHere);
			TestTrue(TEXT("The entity hangs off a level root"), Found->ParentId >= 0 && Found->Depth >= 1);
			TestTrue(TEXT("The entity has the transform component CreateEntity adds"), Found->bHasTransformComponent);
			TestTrue(TEXT("The entity's position in the world is reported"), Found->bHasGlobalTransform);
			TestTrue(TEXT("Every root is the first of its level"), Tree.Entities[0].ParentId == INDEX_NONE && Tree.Entities[0].Depth == 0);
		});

		It(TEXT("Lists the level roots with their counts at a zero entity budget, and a root reaches a created entity through ListEntities"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!TestNotNull(TEXT("Scratch entity created"), Entity))
			{
				return;
			}

			FSceneGraphWorldTree Tree;
			RaisedErrors->CaptureErrorsIn([this, &Tree]() { Tree = Subsystem->DescribeWorld(nullptr, /*MaxDepth=*/ -1, /*MaxEntities=*/ 0); });
			ExpectNoException();
			TestTrue(TEXT("No entities are returned"), Tree.Entities.IsEmpty());
			TestFalse(TEXT("At least one level has a scene graph"), Tree.Levels.IsEmpty());
			// The expanded counts come from a separate full traversal, so the entity budget does not shrink them.
			TestTrue(TEXT("The world is still counted"), Tree.NumEntitiesExpanded >= 2);
			TestTrue(TEXT("The walk reports its truncation"), Tree.bTruncated);

			bool bReachedThroughRoot = false;
			for (const FSceneGraphWorldLevelInfo& Info : Tree.Levels)
			{
				TestNotNull(TEXT("Root handle is set"), Info.Root.Entity.Get());
				TestFalse(TEXT("Root unique name is set"), Info.Root.UniqueName.IsEmpty());
				TestNotNull(TEXT("Root class is set"), Info.Root.EntityClass.Get());

				TArray<FSceneGraphEntityInfo> Found;
				RaisedErrors->CaptureErrorsIn([this, &Info, &Found]() { Found = Subsystem->ListEntities(Info.Root.Entity, TEXT("ToolsetPropTest")).Entities; });
				ExpectNoException();
				const bool bContainsEntity = Found.ContainsByPredicate(
					[Entity](const FSceneGraphEntityInfo& EntityInfo) { return EntityInfo.Entity == Entity; });
				if (bContainsEntity)
				{
					bReachedThroughRoot = true;
					const ULevel* PersistentLevel = GetEditorPersistentLevel();
					TestEqual(TEXT("LevelPackage is the persistent level's package"), Info.LevelPackage, PersistentLevel ? GetNameSafe(PersistentLevel->GetPackage()) : FString());
					// The root itself and the scratch entity, at least
					TestTrue(TEXT("Expanded count covers the root and the created entity"), Info.NumEntitiesExpanded >= 2);
					TestTrue(TEXT("Child count covers the created entity"), Info.NumChildren >= 1);
				}
			}
			TestTrue(TEXT("A reported root reaches the created entity through ListEntities"), bReachedThroughRoot);
		});

		It(TEXT("Walks the subtree under a given root, which becomes entity zero"), [this]()
		{
			UBaseEntity* Parent = CreateScratchEntity();
			// Deleting the parent also deletes the child.
			ON_SCOPE_EXIT { DeleteScratchEntity(Parent); };
			ExpectNoException();
			if (!Parent)
			{
				return;
			}
			FSceneGraphEntityInfo Child;
			RaisedErrors->CaptureErrorsIn([this, &Child, Parent]()
			{
				Child = Subsystem->CreateEntity(verse::entity::StaticClass(), FTransform::Identity, TEXT("ToolsetTreeChild"), Parent);
			});
			ExpectNoException();
			if (!Child.Entity)
			{
				return;
			}

			FSceneGraphWorldTree Tree;
			RaisedErrors->CaptureErrorsIn([this, &Tree, Parent]() { Tree = Subsystem->DescribeWorld(Parent); });
			ExpectNoException();
			if (!TestEqual(TEXT("The parent and its child are the only entities"), Tree.Entities.Num(), 2))
			{
				return;
			}
			TestSamePtr(TEXT("The root is the given entity"), Tree.Entities[0].Entity.Entity.Get(), Parent);
			TestEqual(TEXT("The given root has no parent in the report"), Tree.Entities[0].ParentId, INDEX_NONE);
			TestSamePtr(TEXT("The child is the second entity"), Tree.Entities[1].Entity.Entity.Get(), Child.Entity.Get());
			TestEqual(TEXT("The child hangs off the root"), Tree.Entities[1].ParentId, 0);
			TestEqual(TEXT("The child is one level down"), Tree.Entities[1].Depth, 1);
			TestEqual(TEXT("One level is reported for the subtree"), Tree.Levels.Num(), 1);
		});

		It(TEXT("Marks a placed prefab instance as an instance root of its prefab"), [this]()
		{
			UEntityPrefab* Prefab = nullptr;
			UBaseEntity* TemplateRoot = CreateScratchPrefab(Prefab);
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab); };
			TestNotNull(TEXT("Scratch prefab has a template root entity"), TemplateRoot);
			if (!TemplateRoot)
			{
				return;
			}

			FSceneGraphEntityInfo Instance;
			RaisedErrors->CaptureErrorsIn([this, &Instance, Prefab]()
			{
				Instance = Subsystem->CreateEntity(Prefab->GeneratedClass.Get(), FTransform::Identity, TEXT("ToolsetTreeInstance"));
			});
			ON_SCOPE_EXIT { DeleteScratchEntity(Instance.Entity); };
			ExpectNoException();
			if (!Instance.Entity)
			{
				return;
			}

			FSceneGraphWorldTree Tree;
			RaisedErrors->CaptureErrorsIn([this, &Tree, &Instance]() { Tree = Subsystem->DescribeWorld(Instance.Entity); });
			ExpectNoException();
			if (!TestTrue(TEXT("The instance is returned"), !Tree.Entities.IsEmpty()))
			{
				return;
			}
			TestTrue(TEXT("The instance is an instance root"), Tree.Entities[0].bIsPrefabInstanceRoot);
			TestSamePtr(TEXT("The instance names its prefab"), Tree.Entities[0].InstanceOfPrefab.Get(), Prefab);
			TestEqual(TEXT("The instance comes from a prefab"), Tree.Entities[0].Origin, ESceneGraphEntityOrigin::NestedPrefabInstance);
			TestEqual(TEXT("The returned instance root is counted"), Tree.NumPrefabInstanceRoots, 1);
			TestEqual(TEXT("The prefab is counted once"), Tree.NumDistinctPrefabs, 1);
		});

		It(TEXT("Stops at MaxDepth, marking the entity whose children were left out"), [this]()
		{
			UBaseEntity* Parent = CreateScratchEntity();
			// Deleting the parent also deletes the child.
			ON_SCOPE_EXIT { DeleteScratchEntity(Parent); };
			ExpectNoException();
			if (!Parent)
			{
				return;
			}
			FSceneGraphEntityInfo Child;
			RaisedErrors->CaptureErrorsIn([this, &Child, Parent]()
			{
				Child = Subsystem->CreateEntity(verse::entity::StaticClass(), FTransform::Identity, TEXT("ToolsetDepthChild"), Parent);
			});
			ExpectNoException();
			if (!Child.Entity)
			{
				return;
			}

			FSceneGraphWorldTree Tree;
			RaisedErrors->CaptureErrorsIn([this, &Tree, Parent]() { Tree = Subsystem->DescribeWorld(Parent, /*MaxDepth=*/ 0); });
			ExpectNoException();
			if (!TestEqual(TEXT("Only the root is returned"), Tree.Entities.Num(), 1))
			{
				return;
			}
			TestEqual(TEXT("The root still counts its child"), Tree.Entities[0].NumChildren, 1);
			TestEqual(TEXT("MaxDepth is the reason on the entity"), Tree.Entities[0].ChildrenOmitted, ESceneGraphChildrenOmission::MaxDepth);
			TestEqual(TEXT("The expanded count ignores the depth limit"), Tree.NumEntitiesExpanded, 2);
		});

		It(TEXT("Reports a placed instance's local changes on its components, counting them with or without the lists"), [this]()
		{
			UEntityPrefab* Prefab = nullptr;
			UBaseEntity* TemplateRoot = CreateScratchPrefab(Prefab);
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab); };
			TestNotNull(TEXT("Scratch prefab has a template root entity"), TemplateRoot);
			if (!TemplateRoot)
			{
				return;
			}
			FSceneGraphEntityInfo TemplateChild;
			RaisedErrors->CaptureErrorsIn([this, &TemplateChild, TemplateRoot]()
			{
				TemplateChild = Subsystem->CreateEntity(verse::entity::StaticClass(), FTransform::Identity, TEXT("ToolsetOverrideChild"), TemplateRoot);
			});
			ExpectNoException();
			if (!TemplateChild.Entity)
			{
				return;
			}

			FSceneGraphEntityInfo Instance;
			RaisedErrors->CaptureErrorsIn([this, &Instance, Prefab]()
			{
				Instance = Subsystem->CreateEntity(Prefab->GeneratedClass.Get(), FTransform::Identity, TEXT("ToolsetOverrideInstance"));
			});
			ON_SCOPE_EXIT { DeleteScratchEntity(Instance.Entity); };
			ExpectNoException();
			if (!Instance.Entity)
			{
				return;
			}

			// Moving the instance's copy of the child records a transform change against the prefab's archetype.
			FSceneGraphEntityList InstanceChildren;
			RaisedErrors->CaptureErrorsIn([this, &InstanceChildren, &Instance]()
			{
				InstanceChildren = Subsystem->ListEntities(Instance.Entity, TEXT(""), /*InstanceOfPrefabFilter=*/ nullptr, /*bRecursive=*/ false);
				if (!InstanceChildren.Entities.IsEmpty())
				{
					Subsystem->SetEntityTransform(InstanceChildren.Entities[0].Entity, FTransform(FVector(100.f, 200.f, 300.f)));
				}
			});
			ExpectNoException();
			if (!TestEqual(TEXT("The instance carries the prefab's child"), InstanceChildren.Entities.Num(), 1))
			{
				return;
			}

			FSceneGraphWorldTree WithLists;
			FSceneGraphWorldTree WithoutLists;
			RaisedErrors->CaptureErrorsIn([this, &WithLists, &WithoutLists, &Instance]()
			{
				WithLists = Subsystem->DescribeWorld(Instance.Entity);
				WithoutLists = Subsystem->DescribeWorld(Instance.Entity, /*MaxDepth=*/ -1, /*MaxEntities=*/ 5000, /*bIncludeOverrides=*/ false);
			});
			ExpectNoException();
			if (!TestEqual(TEXT("The instance and its child are returned"), WithLists.Entities.Num(), 2) ||
				!TestEqual(TEXT("The same two entities are returned without the lists"), WithoutLists.Entities.Num(), 2))
			{
				return;
			}
			const FSceneGraphComponentDescription* Moved = WithLists.Entities[1].Components.FindByPredicate(
				[](const FSceneGraphComponentDescription& Candidate) { return !Candidate.Overrides.IsEmpty(); });
			if (!TestNotNull(TEXT("The moved child has a component with recorded overrides"), Moved))
			{
				return;
			}
			TestNotEqual(TEXT("The component reports an overridden state"), Moved->OverriddenState, FString(TEXT("NoOverrides")));
			TestTrue(TEXT("The change is counted"), WithLists.NumOverriddenProperties >= 1);
			TestEqual(TEXT("The count does not depend on the lists"), WithoutLists.NumOverriddenProperties, WithLists.NumOverriddenProperties);
			for (const FSceneGraphComponentDescription& Component : WithoutLists.Entities[1].Components)
			{
				TestTrue(TEXT("No override list is returned when not asked"), Component.Overrides.IsEmpty());
			}
		});

		It(TEXT("Returns property values and subobjects only when asked, counting subobjects either way"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			FSceneGraphWorldTree Summary;
			FSceneGraphWorldTree Detailed;
			RaisedErrors->CaptureErrorsIn([this, &Summary, &Detailed, Entity]()
			{
				Summary = Subsystem->DescribeWorld(Entity);
				Detailed = Subsystem->DescribeWorld(Entity, /*MaxDepth=*/ -1, /*MaxEntities=*/ 5000, /*bIncludeOverrides=*/ true,
					/*bDescendIntoNestedInstances=*/ true, /*bIncludeProperties=*/ true, /*bIncludeSubobjects=*/ true);
			});
			ExpectNoException();
			if (!TestEqual(TEXT("The summary returns the entity"), Summary.Entities.Num(), 1) ||
				!TestEqual(TEXT("The detailed walk returns the entity"), Detailed.Entities.Num(), 1))
			{
				return;
			}
			const FSceneGraphEntityDescription& SummaryEntity = Summary.Entities[0];
			const FSceneGraphEntityDescription& DetailedEntity = Detailed.Entities[0];
			if (!TestEqual(TEXT("The summary describes the transform component"), SummaryEntity.Components.Num(), 1) ||
				!TestEqual(TEXT("The detailed walk describes the transform component"), DetailedEntity.Components.Num(), 1))
			{
				return;
			}
			TestTrue(TEXT("Properties are left out by default"), SummaryEntity.Components[0].Properties.IsEmpty());
			TestFalse(TEXT("The transform component's properties are returned when asked"), DetailedEntity.Components[0].Properties.IsEmpty());
			TestTrue(TEXT("A property is named by the key ObjectToolset accepts, not by its storage name"), DetailedEntity.Components[0].Properties.ContainsByPredicate(
				[](const FSceneGraphPropertyValue& Property) { return Property.Name.Equals(TEXT("localTransform"), ESearchCase::CaseSensitive); }));
			TestTrue(TEXT("Subobjects are left out by default"), SummaryEntity.Subobjects.IsEmpty() && SummaryEntity.Components[0].Subobjects.IsEmpty());
			TestEqual(TEXT("Subobjects are counted either way"), SummaryEntity.NumSubobjects, DetailedEntity.NumSubobjects);
			TestEqual(TEXT("Every counted entity subobject is listed when asked"), DetailedEntity.Subobjects.Num(), DetailedEntity.NumSubobjects);
			TestEqual(TEXT("Every counted component subobject is listed when asked"), DetailedEntity.Components[0].Subobjects.Num(), DetailedEntity.Components[0].NumSubobjects);
			TestEqual(TEXT("The object tally is the same either way"), Summary.NumObjectsTotal, Detailed.NumObjectsTotal);
		});

		It(TEXT("Raises on a root that is not placed in the loaded editor scene"), [this]()
		{
			// A prefab's template root belongs to the asset, not to a level: DescribePrefab is the tool for it.
			UEntityPrefab* Prefab = nullptr;
			UBaseEntity* TemplateRoot = CreateScratchPrefab(Prefab);
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab); };
			TestNotNull(TEXT("Scratch prefab has a template root entity"), TemplateRoot);
			if (!TemplateRoot)
			{
				return;
			}

			FSceneGraphWorldTree Tree;
			ExpectRaise(TEXT("is not an entity in the loaded editor scene"), [this, &Tree, TemplateRoot]()
			{
				Tree = Subsystem->DescribeWorld(TemplateRoot);
			});
			TestTrue(TEXT("No entities are returned"), Tree.Entities.IsEmpty());
		});
	});

	Describe(TEXT("GetComponents"), [this]()
	{
		It(TEXT("Raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]() { Subsystem->GetComponents(nullptr); });
		});
	});

	Describe(TEXT("GetEntityForComponent"), [this]()
	{
		It(TEXT("Returns the entity a component is attached to"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}
			TArray<FSceneGraphEntityComponentInfo> Components;
			RaisedErrors->CaptureErrorsIn([this, &Components, Entity]() { Components = Subsystem->GetComponents(Entity); });
			ExpectNoException();
			if (!TestFalse(TEXT("The scratch entity carries a component"), Components.IsEmpty()))
			{
				return;
			}
			UBaseComponent* Component = Components[0].Component.Get();
			FSceneGraphEntityInfo Info;
			RaisedErrors->CaptureErrorsIn([this, &Info, Component]() { Info = Subsystem->GetEntityForComponent(Component); });
			ExpectNoException();
			TestSamePtr(TEXT("The component's entity is returned"), Info.Entity.Get(), Entity);
		});

		It(TEXT("Raises on a null component"), [this]()
		{
			ExpectRaise(TEXT("No component was provided"), [this]() { Subsystem->GetEntityForComponent(nullptr); });
		});
	});

	Describe(TEXT("ListComponentClasses"), [this]()
	{
		It(TEXT("Lists concrete component classes, including the built-in transform component"), [this]()
		{
			FSceneGraphClassList List;
			RaisedErrors->CaptureErrorsIn([this, &List]() { List = Subsystem->ListComponentClasses(); });
			ExpectNoException();
			const TArray<FSceneGraphEntityClassInfo>& Classes = List.Classes;
			TestFalse(TEXT("Some component classes are listed"), Classes.IsEmpty());
			TestTrue(TEXT("The transform component class is listed"),
				Classes.ContainsByPredicate([](const FSceneGraphEntityClassInfo& ClassInfo) { return ClassInfo.ClassPath.ToString().Contains(TEXT("transform")); }));
			for (const FSceneGraphEntityClassInfo& ClassInfo : Classes)
			{
				TestTrue(TEXT("ClassPath is set"), ClassInfo.ClassPath.IsValid());
				TestFalse(TEXT("ClassName is set"), ClassInfo.ClassName.IsEmpty());
			}
		});

		It(TEXT("Excludes the verse::component base class itself"), [this]()
		{
			// Excluded because it is `class<abstract>` in Verse, unlike the concrete verse::entity base.
			const FString BasePath = verse::component::StaticClass()->GetPathName();
			TArray<FSceneGraphEntityClassInfo> Classes;
			RaisedErrors->CaptureErrorsIn([this, &Classes]() { Classes = Subsystem->ListComponentClasses().Classes; });
			ExpectNoException();
			TestFalse(TEXT("Base class is not listed"),
				Classes.ContainsByPredicate([&BasePath](const FSceneGraphEntityClassInfo& ClassInfo) { return ClassInfo.ClassPath.ToString() == BasePath; }));
		});

		It(TEXT("Omits engine-internal classes the editor hides"), [this]()
		{
			// tag_component is @hide_in_editor; AddComponent refuses it, so the list must not offer it either.
			const FString HiddenPath = verse::tag_component::StaticClass()->GetPathName();
			TArray<FSceneGraphEntityClassInfo> Classes;
			RaisedErrors->CaptureErrorsIn([this, &Classes]() { Classes = Subsystem->ListComponentClasses().Classes; });
			ExpectNoException();
			TestFalse(TEXT("Some component classes are listed"), Classes.IsEmpty());
			TestFalse(TEXT("tag_component is not listed"),
				Classes.ContainsByPredicate([&HiddenPath](const FSceneGraphEntityClassInfo& ClassInfo) { return ClassInfo.ClassPath.ToString() == HiddenPath; }));
		});

		It(TEXT("Returns empty for a name filter that matches nothing"), [this]()
		{
			TArray<FSceneGraphEntityClassInfo> Classes;
			RaisedErrors->CaptureErrorsIn([this, &Classes]() { Classes = Subsystem->ListComponentClasses(TEXT("NoSuchClass_ZZZ")).Classes; });
			ExpectNoException();
			TestTrue(TEXT("No matches yields empty"), Classes.IsEmpty());
		});

		It(TEXT("Narrows results by name filter"), [this]()
		{
			TArray<FSceneGraphEntityClassInfo> Filtered;
			RaisedErrors->CaptureErrorsIn([this, &Filtered]() { Filtered = Subsystem->ListComponentClasses(TEXT("transform")).Classes; });
			ExpectNoException();
			TestFalse(TEXT("Transform filter still finds the transform component"), Filtered.IsEmpty());
			for (const FSceneGraphEntityClassInfo& ClassInfo : Filtered)
			{
				TestTrue(TEXT("Every result matches the filter"), ClassInfo.ClassName.Contains(TEXT("transform")));
			}
		});
	});

	Describe(TEXT("ListAssetComponentTypes"), [this]()
	{
		It(TEXT("Lists each asset component base class once, with every asset class registered for it"), [this]()
		{
			TArray<FAssetComponentType> Types;
			RaisedErrors->CaptureErrorsIn([this, &Types]() { Types = Subsystem->ListAssetComponentTypes(); });
			ExpectNoException();
			TSet<FString> BaseClassPaths;
			for (const FAssetComponentType& Type : Types)
			{
				TestTrue(TEXT("BaseComponentClass is set"), Type.BaseComponentClass.IsValid());
				TestFalse(TEXT("Some asset classes are listed"), Type.AssetClasses.IsEmpty());
				bool bAlreadyListed = false;
				BaseClassPaths.Add(Type.BaseComponentClass.ToString(), &bAlreadyListed);
				TestFalse(TEXT("The base class is listed once"), bAlreadyListed);
			}

			// The mesh component is registered once per mesh asset class, which must still read as one entry.
			if (!FAssetComponentHelpers::IsAssetComponentBaseClass(verse::mesh_component::StaticClass()))
			{
				AddInfo(TEXT("mesh_component is not registered as an asset component here; skipping the merge check."));
				return;
			}
			const FAssetComponentType* MeshType = Types.FindByPredicate([](const FAssetComponentType& Type)
			{
				return Type.BaseComponentClass == FSoftClassPath(verse::mesh_component::StaticClass());
			});
			if (TestNotNull(TEXT("mesh_component is listed"), MeshType))
			{
				TestTrue(TEXT("Static meshes are listed"), MeshType->AssetClasses.Contains(FSoftClassPath(UStaticMesh::StaticClass())));
				TestTrue(TEXT("Skeletal meshes are listed"), MeshType->AssetClasses.Contains(FSoftClassPath(USkeletalMesh::StaticClass())));
			}
		});
	});

	Describe(TEXT("IsSceneGraphEnabled"), [this]()
	{
		It(TEXT("Reports the Scene Graph setting of the plugin that holds the content"), [this]()
		{
			for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPluginsWithContent())
			{
				const FString ContentPath = Plugin->GetMountedAssetPath() / TEXT("Maps/Level");
				bool bEnabled = false;
				RaisedErrors->CaptureErrorsIn([this, &ContentPath, &bEnabled]() { bEnabled = Subsystem->IsSceneGraphEnabled(ContentPath); });
				TestEqual(*FString::Printf(TEXT("%s follows its plugin"), *ContentPath), bEnabled, Plugin->IsSceneGraphEnabled());
			}
			ExpectNoException();
		});

		It(TEXT("Reports false for content outside any plugin"), [this]()
		{
			bool bEnabled = true;
			RaisedErrors->CaptureErrorsIn([this, &bEnabled]() { bEnabled = Subsystem->IsSceneGraphEnabled(TEXT("/Temp/SceneGraphEditorSubsystemSpec/Level")); });
			ExpectNoException();
			TestFalse(TEXT("Temp content has no Scene Graph"), bEnabled);
		});

		It(TEXT("Checks the plugin of the current editor level when no path is given"), [this]()
		{
			const UWorld* World = UE::SceneGraphScripting::FindEditorWorld();
			if (!World)
			{
				AddInfo(TEXT("No editor world is open; skipping the current level check."));
				return;
			}
			const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPluginFromPath(World->GetPackage()->GetName());
			bool bEnabled = false;
			RaisedErrors->CaptureErrorsIn([this, &bEnabled]() { bEnabled = Subsystem->IsSceneGraphEnabled(); });
			ExpectNoException();
			TestEqual(TEXT("Follows the level's plugin"), bEnabled, Plugin.IsValid() && Plugin->IsSceneGraphEnabled());
		});
	});

	Describe(TEXT("ListEntityClasses"), [this]()
	{
		It(TEXT("Returns without error and lists well-formed entries"), [this]()
		{
			// A bare editor may have few concrete entity subclasses loaded, so non-empty is not asserted;
			// what's pinned is that it doesn't error and every entry is well-formed.
			FSceneGraphClassList List;
			RaisedErrors->CaptureErrorsIn([this, &List]() { List = Subsystem->ListEntityClasses(); });
			ExpectNoException();
			for (const FSceneGraphEntityClassInfo& ClassInfo : List.Classes)
			{
				TestTrue(TEXT("ClassPath is set"), ClassInfo.ClassPath.IsValid());
				TestFalse(TEXT("ClassName is set"), ClassInfo.ClassName.IsEmpty());
			}
		});

		It(TEXT("Includes the verse::entity base class itself"), [this]()
		{
			// Unlike a bare component, a bare entity is a usable container, so it is offered.
			const FString BasePath = verse::entity::StaticClass()->GetPathName();
			TArray<FSceneGraphEntityClassInfo> Classes;
			RaisedErrors->CaptureErrorsIn([this, &Classes]() { Classes = Subsystem->ListEntityClasses().Classes; });
			ExpectNoException();
			TestTrue(TEXT("Base class is listed"),
				Classes.ContainsByPredicate([&BasePath](const FSceneGraphEntityClassInfo& ClassInfo) { return ClassInfo.ClassPath.ToString() == BasePath; }));
		});

		It(TEXT("Omits engine-internal classes the editor hides"), [this]()
		{
			// level_entity is @hide_in_editor; CreateEntity refuses it, so the list must not offer it either.
			const FString RootPath = verse::level_entity::StaticClass()->GetPathName();
			TArray<FSceneGraphEntityClassInfo> Classes;
			RaisedErrors->CaptureErrorsIn([this, &Classes]() { Classes = Subsystem->ListEntityClasses().Classes; });
			ExpectNoException();
			TestFalse(TEXT("Some entity classes are listed"), Classes.IsEmpty());
			TestFalse(TEXT("level_entity is not listed"),
				Classes.ContainsByPredicate([&RootPath](const FSceneGraphEntityClassInfo& ClassInfo) { return ClassInfo.ClassPath.ToString() == RootPath; }));
		});

		It(TEXT("Counts matches past MaxResults"), [this]()
		{
			// verse::entity itself is always offered, so a zero cap always drops at least one match.
			FSceneGraphClassList Capped;
			RaisedErrors->CaptureErrorsIn([this, &Capped]() { Capped = Subsystem->ListEntityClasses(TEXT(""), /*MaxResults=*/ 0); });
			ExpectNoException();
			TestTrue(TEXT("No classes are returned"), Capped.Classes.IsEmpty());
			TestTrue(TEXT("Every match is still counted"), Capped.NumMatchingClasses >= 1);
		});
	});

	// The caller's argument conversion (the registry's reference converter, or Python's) resolves and
	// type-checks the entity/class handles before a tool runs, so what stays reachable in-tool is the
	// null-handle and null-class guards (the engine create/attach paths check()-crash on those) plus the
	// offered-class gate. The success round-trip lives in "Lifecycle round-trip".
	Describe(TEXT("CreateEntity"), [this]()
	{
		It(TEXT("Raises on a null entity class"), [this]()
		{
			ExpectRaise(TEXT("No entity class was provided"), [this]()
			{
				Subsystem->CreateEntity(nullptr, FTransform::Identity, FString());
			});
		});

		It(TEXT("Raises on an engine-internal entity class"), [this]()
		{
			ExpectRaise(TEXT("engine-internal entity class"), [this]()
			{
				Subsystem->CreateEntity(
					verse::level_entity::StaticClass(), FTransform::Identity, FString());
			});
		});

		It(TEXT("Places an entity created under a parent at the given world transform"), [this]()
		{
			UBaseEntity* Parent = CreateScratchEntity();
			// Deleting the parent also deletes the child.
			ON_SCOPE_EXIT
			{
				DeleteScratchEntity(Parent);
			};
			ExpectNoException();
			if (!Parent)
			{
				return;
			}

			// Rotated and scaled, so a transform applied relative to the parent lands somewhere else.
			const FTransform ParentTransform(FRotator(0.f, 90.f, 0.f), FVector(1000.f, 2000.f, 300.f), FVector(2.f));
			const FTransform ChildWorldTransform(FVector(1000.f, 2000.f, 600.f));
			FTransform ChildTransformAfter;
			RaisedErrors->CaptureErrorsIn([this, Parent, &ParentTransform, &ChildWorldTransform, &ChildTransformAfter]()
			{
				Subsystem->SetEntityTransform(Parent, ParentTransform);
				const FSceneGraphEntityInfo Child = Subsystem->CreateEntity(
					verse::entity::StaticClass(), ChildWorldTransform, TEXT("ToolsetPropTestChild"), Parent);
				ChildTransformAfter = Subsystem->GetEntityTransform(Child.Entity);
			});
			ExpectNoException();
			TestTrue(TEXT("The world location is the one asked for"),
				ChildTransformAfter.GetLocation().Equals(ChildWorldTransform.GetLocation()));
			TestTrue(TEXT("The world rotation is the one asked for"),
				ChildTransformAfter.GetRotation().Equals(ChildWorldTransform.GetRotation()));
			TestTrue(TEXT("The world scale is the one asked for"),
				ChildTransformAfter.GetScale3D().Equals(ChildWorldTransform.GetScale3D()));
		});

		It(TEXT("Creates, then moves an entity under a parent with local transforms"), [this]()
		{
			UBaseEntity* Parent = CreateScratchEntity();
			// Deleting the parent also deletes the child.
			ON_SCOPE_EXIT
			{
				DeleteScratchEntity(Parent);
			};
			ExpectNoException();
			if (!Parent)
			{
				return;
			}

			// Rotated and scaled, so a transform applied in world space lands somewhere else.
			const FTransform ParentTransform(FRotator(0.f, 90.f, 0.f), FVector(1000.f, 2000.f, 300.f), FVector(2.f));
			const FTransform CreatedLocalTransform(FRotator(0.f, 45.f, 0.f), FVector(100.f, 0.f, 50.f), FVector(0.5f));
			const FTransform MovedLocalTransform(FRotator(0.f, -30.f, 0.f), FVector(0.f, 200.f, 0.f), FVector(3.f));
			FTransform CreatedLocalAfter;
			FTransform CreatedWorldAfter;
			FTransform MovedLocalAfter;
			FTransform MovedWorldAfter;
			RaisedErrors->CaptureErrorsIn([this, Parent, &ParentTransform, &CreatedLocalTransform, &MovedLocalTransform, &CreatedLocalAfter, &CreatedWorldAfter, &MovedLocalAfter, &MovedWorldAfter]()
			{
				Subsystem->SetEntityTransform(Parent, ParentTransform);
				const FSceneGraphEntityInfo Child = Subsystem->CreateEntity(
					verse::entity::StaticClass(), CreatedLocalTransform, TEXT("ToolsetPropTestChild"), Parent, /*bWorldSpace=*/ false);
				CreatedLocalAfter = Subsystem->GetEntityTransform(Child.Entity, /*bWorldSpace=*/ false);
				CreatedWorldAfter = Subsystem->GetEntityTransform(Child.Entity);
				Subsystem->SetEntityTransform(Child.Entity, MovedLocalTransform, /*bWorldSpace=*/ false);
				MovedLocalAfter = Subsystem->GetEntityTransform(Child.Entity, /*bWorldSpace=*/ false);
				MovedWorldAfter = Subsystem->GetEntityTransform(Child.Entity);
			});
			ExpectNoException();
			TestTrue(TEXT("The created local transform is the one asked for"), CreatedLocalAfter.Equals(CreatedLocalTransform));
			TestTrue(TEXT("The created world transform is the local one under the parent"), CreatedWorldAfter.Equals(CreatedLocalTransform * ParentTransform));
			TestTrue(TEXT("The moved local transform is the one asked for"), MovedLocalAfter.Equals(MovedLocalTransform));
			TestTrue(TEXT("The moved world transform is the local one under the parent"), MovedWorldAfter.Equals(MovedLocalTransform * ParentTransform));
		});

		It(TEXT("Creates and deletes a transient entity without dirtying the level"), [this]()
		{
			ULevel* Level = GetEditorPersistentLevel();
			if (Level == nullptr)
			{
				AddError(TEXT("The editor world has no persistent level"));
				return;
			}
			UPackage* LevelPackage = Level->GetPackage();
			const bool bLevelWasDirty = LevelPackage->IsDirty();
			LevelPackage->SetDirtyFlag(false);
			ON_SCOPE_EXIT { LevelPackage->SetDirtyFlag(bLevelWasDirty); };

			FSceneGraphEntityInfo Created;
			RaisedErrors->CaptureErrorsIn([this, &Created]()
			{
				Created = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("ToolsetTransient"), nullptr, /*bWorldSpace=*/ true, /*bTransient=*/ true);
			});
			ExpectNoException();
			UBaseEntity* Entity = Created.Entity;
			if (Entity == nullptr)
			{
				AddError(TEXT("The transient entity was not created"));
				return;
			}
			TestTrue(TEXT("The entity is transient"), Entity->HasAnyFlags(RF_Transient));
			TestNull(TEXT("The entity has no package of its own"), Entity->GetExternalPackage());
			TestFalse(TEXT("The level is clean after the create"), LevelPackage->IsDirty());

			DeleteScratchEntity(Entity);
			ExpectNoException();
			TestFalse(TEXT("The level is clean after the delete"), LevelPackage->IsDirty());
		});

		It(TEXT("Raises on a saved entity under a transient parent, and deletes a transient one without dirtying a saved parent"), [this]()
		{
			UBaseEntity* SavedParent = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(SavedParent); };
			ExpectNoException();
			if (SavedParent == nullptr)
			{
				AddError(TEXT("The saved parent was not created"));
				return;
			}
			// The parent's own package is an external file where the level stores entities that way, the level's otherwise.
			UPackage* ParentPackage = SavedParent->GetPackage();
			const bool bParentPackageWasDirty = ParentPackage->IsDirty();
			ParentPackage->SetDirtyFlag(false);
			ON_SCOPE_EXIT { ParentPackage->SetDirtyFlag(bParentPackageWasDirty); };

			FSceneGraphEntityInfo TransientChild;
			FSceneGraphEntityInfo Grandchild;
			RaisedErrors->CaptureErrorsIn([this, &TransientChild, &Grandchild, SavedParent]()
			{
				TransientChild = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("ToolsetTransientChild"), SavedParent, /*bWorldSpace=*/ true, /*bTransient=*/ true);
				Grandchild = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("ToolsetTransientGrandchild"), TransientChild.Entity, /*bWorldSpace=*/ true, /*bTransient=*/ true);
			});
			ExpectNoException();
			UBaseEntity* TransientChildEntity = TransientChild.Entity;
			if (TransientChildEntity == nullptr || Grandchild.Entity == nullptr)
			{
				AddError(TEXT("The transient child or its own child was not created"));
				return;
			}
			TestFalse(TEXT("The saved parent's package is clean after the creates"), ParentPackage->IsDirty());

			ExpectRaise(TEXT("Cannot create a saved entity under"), [this, TransientChildEntity]()
			{
				Subsystem->CreateEntity(verse::entity::StaticClass(), FTransform::Identity, TEXT("ToolsetSavedGrandchild"), TransientChildEntity);
			});

			DeleteScratchEntity(TransientChildEntity);
			ExpectNoException();
			TestFalse(TEXT("The saved parent's package is clean after the delete"), ParentPackage->IsDirty());
		});

		It(TEXT("Raises on a transient entity inside a prefab"), [this]()
		{
			UEntityPrefab* Prefab = nullptr;
			UBaseEntity* Root = CreateScratchPrefab(Prefab);
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab); };
			if (Root == nullptr)
			{
				AddError(TEXT("The scratch prefab was not created"));
				return;
			}

			ExpectRaise(TEXT("A transient entity cannot be created inside a prefab"), [this, Root]()
			{
				Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("ToolsetTransient"), Root, /*bWorldSpace=*/ true, /*bTransient=*/ true);
			});
		});

		It(TEXT("Makes a legal Verse identifier from a requested name that is not one"), [this]()
		{
			FSceneGraphEntityInfo Created;
			RaisedErrors->CaptureErrorsIn([this, &Created]()
			{
				Created = Subsystem->CreateEntity(verse::entity::StaticClass(), FTransform::Identity, TEXT("My Entity!"));
			});
			ON_SCOPE_EXIT { DeleteScratchEntity(Created.Entity); };
			ExpectNoException();

			const verse::entity* VerseEntity = Cast<verse::entity>(Created.Entity);
			if (!TestNotNull(TEXT("An entity was created"), VerseEntity))
			{
				return;
			}

			const FString BaseName = UE::EntityNameHelpers::GetEntityNameWithoutGuid(VerseEntity->GetFName()).ToString();
			TestEqual(TEXT("Illegal characters are dropped and spaces become underscores"), BaseName, FString(TEXT("My_Entity")));
		});

		It(TEXT("Reports the requested name as Name and keeps the generated id in UniqueName"), [this]()
		{
			// Unique per run, so a sibling left by an earlier one cannot make the engine number the name.
			const FString RequestedName = FString::Printf(
				TEXT("ToolsetNamed_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));

			FSceneGraphEntityInfo Created;
			RaisedErrors->CaptureErrorsIn([this, &Created, &RequestedName]()
			{
				Created = Subsystem->CreateEntity(verse::entity::StaticClass(), FTransform::Identity, RequestedName);
			});
			ON_SCOPE_EXIT { DeleteScratchEntity(Created.Entity); };
			ExpectNoException();

			TestEqual(TEXT("Name is the requested name"), Created.Name, RequestedName);
			TestTrue(TEXT("UniqueName is Name followed by the generated id"),
				Created.UniqueName.StartsWith(Created.Name + TEXT("_"), ESearchCase::CaseSensitive));
		});

		It(TEXT("Gives a duplicate a legal name when the source's name is not one"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			verse::entity* VerseEntity = Cast<verse::entity>(Entity);
			if (!TestNotNull(TEXT("The scratch entity is a Verse entity"), VerseEntity))
			{
				return;
			}

			// Stands in for content saved before entity names were validated: a direct rename skips the checks.
			const FName LegacyName = MakeUniversallyUniqueObjectName(VerseEntity->GetOuter(), TEXT("Legacy Name"));
			if (!TestTrue(TEXT("The legacy name can be forced"), VerseEntity->Rename(*LegacyName.ToString(), nullptr, REN_DontCreateRedirectors)))
			{
				return;
			}

			verse::entity* Duplicate = UE::SceneGraphUtil::DuplicateEntity(VerseEntity);
			ON_SCOPE_EXIT { DeleteScratchEntity(Duplicate); };

			const FString BaseName = UE::EntityNameHelpers::GetEntityNameWithoutGuid(Duplicate->GetFName()).ToString();
			TestTrue(*FString::Printf(TEXT("The duplicate's name '%s' is a legal entity name"), *BaseName),
				UE::EntityNameHelpers::IsValidEntityName(BaseName));
		});

		It(TEXT("Gives a duplicate a legal name on the runtime path, when the source's name is not one"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			verse::entity* VerseEntity = Cast<verse::entity>(Entity);
			if (!TestNotNull(TEXT("The scratch entity is a Verse entity"), VerseEntity))
			{
				return;
			}

			// A transient entity is duplicated the way builds without the editor duplicate every entity: its name is
			// kept rather than replaced by a new universally unique one.
			const FName LegacyName = MakeUniversallyUniqueObjectName(VerseEntity->GetOuter(), TEXT("Legacy Name"));
			if (!TestTrue(TEXT("The legacy name can be forced"), VerseEntity->Rename(*LegacyName.ToString(), nullptr, REN_DontCreateRedirectors)))
			{
				return;
			}
			VerseEntity->SetFlags(RF_Transient);

			verse::entity* Duplicate = UE::SceneGraphUtil::DuplicateEntity(VerseEntity);
			ON_SCOPE_EXIT { DeleteScratchEntity(Duplicate); };

			TestTrue(TEXT("The duplicate is transient too"), Duplicate->HasAnyFlags(RF_Transient));
			const FString FullName = Duplicate->GetFName().ToString();
			TestTrue(*FString::Printf(TEXT("The duplicate's name '%s' is a legal entity name"), *FullName),
				UE::EntityNameHelpers::IsValidEntityName(FullName));
		});
	});

	Describe(TEXT("AddComponent"), [this]()
	{
		It(TEXT("Raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]()
			{
				Subsystem->AddComponent(nullptr, verse::component::StaticClass());
			});
		});

		It(TEXT("Raises on a null component class"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			ExpectRaise(TEXT("No component class was provided"), [this, Entity]() { Subsystem->AddComponent(Entity, nullptr); });

			DeleteScratchEntity(Entity);
			ExpectNoException();
		});

		It(TEXT("Raises on an engine-internal component class"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			// tag_component is @hide_in_editor, so ListComponentClasses omits it and AddComponent must refuse it.
			ExpectRaise(TEXT("engine-internal component class"), [this, Entity]()
			{
				Subsystem->AddComponent(Entity, verse::tag_component::StaticClass());
			});

			DeleteScratchEntity(Entity);
			ExpectNoException();
		});

		It(TEXT("Raises on a superseded component class"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			// Faked on a live class: reinstancing only ever flags a transient REINST_ duplicate, so there is
			// nothing a spec can recompile to produce one. Same technique as VerseTagsTest's retired tag.
			TArray<FSceneGraphEntityComponentInfo> Components;
			RaisedErrors->CaptureErrorsIn([this, &Components, Entity]() { Components = Subsystem->GetComponents(Entity); });
			ExpectNoException();
			TestFalse(TEXT("Entity has an auto-added component to fake"), Components.IsEmpty());
			if (UClass* AutoAddedClass = Components.IsEmpty() ? nullptr : Components[0].ComponentClass.Get())
			{
				const EClassFlags SavedFlags = AutoAddedClass->ClassFlags;
				// Hidden as well, which is how a dead Verse class really arrives.
				// That makes this an ordering test: swapping the first two arms reports the wrong reason.
				AutoAddedClass->ClassFlags |= CLASS_NewerVersionExists | CLASS_Hidden;
				ON_SCOPE_EXIT { AutoAddedClass->ClassFlags = SavedFlags; };

				ExpectRaise(TEXT("superseded by a newer compiled version"), [this, Entity, AutoAddedClass]() { Subsystem->AddComponent(Entity, AutoAddedClass); });
			}

			DeleteScratchEntity(Entity);
			ExpectNoException();
		});

		It(TEXT("Raises on a Blueprint skeleton component class"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			// Faked through IsClassABlueprintSkeleton's fallback branch (RF_Transient +
			// CLASS_CompiledFromBlueprint): authoring a real prefab just to reach its SKEL_ class would pull
			// the asset registry and the Kismet compiler into a spec that only needs the gate to fire. Faked
			// on the live class because a stand-in would fail the verse::component cast before ever reaching
			// the gate; the window is one call that raises before touching the engine.
			TArray<FSceneGraphEntityComponentInfo> Components;
			RaisedErrors->CaptureErrorsIn([this, &Components, Entity]() { Components = Subsystem->GetComponents(Entity); });
			ExpectNoException();
			TestFalse(TEXT("Entity has an auto-added component to fake"), Components.IsEmpty());
			if (UClass* AutoAddedClass = Components.IsEmpty() ? nullptr : Components[0].ComponentClass.Get())
			{
				const EClassFlags SavedFlags = AutoAddedClass->ClassFlags;
				const bool bWasTransient = AutoAddedClass->HasAnyFlags(RF_Transient);
				AutoAddedClass->ClassFlags |= CLASS_CompiledFromBlueprint;
				AutoAddedClass->SetFlags(RF_Transient);
				ON_SCOPE_EXIT
				{
					AutoAddedClass->ClassFlags = SavedFlags;
					if (!bWasTransient)
					{
						AutoAddedClass->ClearFlags(RF_Transient);
					}
				};

				ExpectRaise(TEXT("is a Blueprint skeleton"), [this, Entity, AutoAddedClass]() { Subsystem->AddComponent(Entity, AutoAddedClass); });
			}

			DeleteScratchEntity(Entity);
			ExpectNoException();
		});

		It(TEXT("Raises when a component of that type already exists"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			// CreateEntity auto-adds a transform component; re-adding its class must be refused.
			TArray<FSceneGraphEntityComponentInfo> Components;
			RaisedErrors->CaptureErrorsIn([this, &Components, Entity]() { Components = Subsystem->GetComponents(Entity); });
			ExpectNoException();
			if (!Components.IsEmpty() && Components[0].ComponentClass)
			{
				ExpectRaise(TEXT("already exists"), [this, Entity, &Components]() { Subsystem->AddComponent(Entity, Components[0].ComponentClass); });
			}

			DeleteScratchEntity(Entity);
			ExpectNoException();
		});

		It(TEXT("Raises, naming the holder and the key type, when a sibling class already holds the component key type"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			// Sphere and spot lights are siblings under light_component, their shared key type.
			FSceneGraphEntityComponentInfo Sphere;
			RaisedErrors->CaptureErrorsIn([this, &Sphere, Entity]() { Sphere = Subsystem->AddComponent(Entity, verse::sphere_light_component::StaticClass()); });
			ExpectNoException();
			if (!TestNotNull(TEXT("The sphere light is attached"), Sphere.Component.Get()))
			{
				return;
			}

			const int32 NumComponentsBefore = Subsystem->GetComponents(Entity).Num();
			FSceneGraphEntityComponentInfo Spot;
			const FString Raised = ExpectRaise(verse::light_component::StaticClass()->GetPathName(), [this, &Spot, Entity]()
			{
				Spot = Subsystem->AddComponent(Entity, verse::spot_light_component::StaticClass());
			});
			TestTrue(TEXT("The error names the existing component"), Raised.Contains(Sphere.Component->GetPathName()));
			TestNull(TEXT("No component is returned"), Spot.Component.Get());
			TestEqual(TEXT("The entity's components are unchanged"), Subsystem->GetComponents(Entity).Num(), NumComponentsBefore);
		});
	});

	Describe(TEXT("DeleteEntity"), [this]()
	{
		It(TEXT("Raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]() { Subsystem->DeleteEntity(nullptr); });
		});

		It(TEXT("Raises on the level's own root entity"), [this]()
		{
			// The scratch entity is only here to force the level's ALevelEntity actor into existence.
			UBaseEntity* Scratch = CreateScratchEntity();
			ExpectNoException();
			if (!Scratch)
			{
				return;
			}

			ULevel* Level = GetEditorPersistentLevel();
			ALevelEntity* LevelEntityActor = Level ? ALevelEntity::GetLevelEntityActor(Level) : nullptr;
			if (TestNotNull(TEXT("Level entity actor exists"), LevelEntityActor))
			{
				// Safe despite targeting the live editor world's root: the handle comes from GetLevelEntity(),
				// exactly the identity the guard's first clause tests, so the refusal cannot depend on world state.
				ExpectRaise(TEXT("the engine created and owns"), [this, LevelEntityActor]()
				{
					Subsystem->DeleteEntity(LevelEntityActor->GetLevelEntity());
				});
			}

			DeleteScratchEntity(Scratch);
			ExpectNoException();
		});

		It(TEXT("Raises on a nested level entity"), [this]()
		{
			// UEntityElementWorldInterface::CanDeleteElement refuses every level_entity, not just the
			// level's own root, so the subsystem matches the editor rather than only catching the root.
			ULevel* Level = GetEditorPersistentLevel();
			if (!TestNotNull(TEXT("Editor persistent level"), Level))
			{
				return;
			}
			ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(Level);
			if (!TestNotNull(TEXT("Level entity actor exists"), LevelEntityActor))
			{
				return;
			}

			verse::entity* Nested = UE::SceneGraphUtil::CreateEntity(
				UE::SceneGraphUtil::FCreateEntityParams(Level, verse::level_entity::StaticClass())
					.SetParentEntity(LevelEntityActor->GetLevelEntity())
					.SetEntityName(FName("ToolsetNestedLevelEntityTest")));

			ExpectRaise(TEXT("the engine created and owns"), [this, Nested]() { Subsystem->DeleteEntity(Nested); });

			// Refused by design, so the subsystem cannot clean this up; go through the engine.
			if (IsValid(Nested))
			{
				LevelEntityActor->DestroyEntity(Nested);
			}
		});

		It(TEXT("Raises on a prefab's root mounted in the level, which the editor's delete refuses too"), [this]()
		{
			// Edit-in-place mounts the prefab's class default object under a wrapper entity, and asserts on
			// step-out if it left, so no delete path may detach it.
			verse::entity* Wrapper = Cast<verse::entity>(CreateScratchEntity());
			ExpectNoException();
			UEntityPrefab* Prefab = nullptr;
			verse::entity* PrefabRoot = Cast<verse::entity>(CreateScratchPrefab(Prefab));
			ON_SCOPE_EXIT
			{
				DeleteScratchPrefab(Prefab);
				DeleteScratchEntity(Wrapper);
			};
			if (!TestNotNull(TEXT("Wrapper entity"), Wrapper) || !TestNotNull(TEXT("Prefab root"), PrefabRoot)
				|| !TestTrue(TEXT("Prefab root mounted"), UE::SceneGraphAPI::AddEntity(Wrapper, PrefabRoot)))
			{
				return;
			}

			ExpectRaise(TEXT("it is a prefab's root entity"), [this, PrefabRoot]() { Subsystem->DeleteEntity(PrefabRoot); });

			const FTypedElementHandle Handle = UE::EntityTypedElementSupport::AcquireTypedElementHandle(PrefabRoot, /*bAllowCreate*/ true);
			TTypedElement<ITypedElementWorldInterface> RootElement = UTypedElementRegistry::GetInstance()->GetElement<ITypedElementWorldInterface>(Handle);
			if (TestTrue(TEXT("Prefab root world element"), RootElement.IsSet()))
			{
				TestFalse(TEXT("CanDeleteElement(prefab root)"), RootElement.CanDeleteElement());
				TestFalse(TEXT("DeleteElement(prefab root)"), RootElement.DeleteElement(Wrapper->GetWorld(), nullptr, FTypedElementDeletionOptions()));
			}
			TestTrue(TEXT("Prefab root is still under its wrapper"), PrefabRoot->GetParentNative() == Wrapper);

			// Unmount the way edit-in-place does; the class default object is detached, not destroyed.
			ALevelEntity::GetLevelEntityActorChecked(Wrapper)->DestroyEntity(PrefabRoot);
		});

		It(TEXT("Deletes a root the engine does not own"), [this]()
		{
			// A nested simulation_entity: IsRootEntity() is true, but it is not a level_entity, not its
			// level's own root and not a top root in the world, so the guard must let it through. This is
			// the placed-simulation-prefab shape: a prefab's root is a simulation_entity subclass whose
			// class is generated per asset, so the base class reaches the same fall-through with no asset
			// to author. Built through the engine, since CreateEntity refuses a hidden class.
			ULevel* Level = GetEditorPersistentLevel();
			if (!TestNotNull(TEXT("Editor persistent level"), Level))
			{
				return;
			}
			ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(Level);
			if (!TestNotNull(TEXT("Level entity actor exists"), LevelEntityActor))
			{
				return;
			}

			// Parent explicitly: the level constructor for FCreateEntityParams leaves ParentEntity null, and
			// a parentless root is exactly what IsTopRootEntityInWorld refuses.
			verse::entity* NestedRoot = UE::SceneGraphUtil::CreateEntity(
				UE::SceneGraphUtil::FCreateEntityParams(Level, verse::simulation_entity::StaticClass())
					.SetParentEntity(LevelEntityActor->GetLevelEntity())
					.SetEntityName(FName("ToolsetNestedRootTest")));
			TestTrue(TEXT("Constructed entity is a root"), NestedRoot->IsRootEntity());

			// Positive control: without it, an unrelated regression that hides the entity from ListEntities
			// would satisfy the post-delete check below and the spec would pass having deleted nothing.
			TArray<FSceneGraphEntityInfo> Before;
			RaisedErrors->CaptureErrorsIn([this, &Before]()
			{
				Before = Subsystem->ListEntities(nullptr, TEXT("ToolsetNestedRootTest")).Entities;
			});
			ExpectNoException();
			TestFalse(TEXT("Root is findable before delete"), Before.IsEmpty());

			RaisedErrors->CaptureErrorsIn([this, NestedRoot]() { Subsystem->DeleteEntity(NestedRoot); });
			const bool bDeleted = RaisedErrors->GetErrors().IsEmpty();
			ExpectNoException();

			TArray<FSceneGraphEntityInfo> Found;
			RaisedErrors->CaptureErrorsIn([this, &Found]()
			{
				Found = Subsystem->ListEntities(nullptr, TEXT("ToolsetNestedRootTest")).Entities;
			});
			ExpectNoException();
			// Filtered by the unique test name, so emptiness means gone without touching the freed pointer.
			TestTrue(TEXT("Root gone after delete"), Found.IsEmpty());

			// This one was built outside a transaction, so undo cannot reclaim it: clean up by hand rather
			// than leaving a root parented under the editor world for the rest of the session.
			if (!bDeleted && IsValid(NestedRoot))
			{
				LevelEntityActor->DestroyEntity(NestedRoot);
			}
		});
	});

	Describe(TEXT("RemoveComponent"), [this]()
	{
		It(TEXT("Raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]()
			{
				Subsystem->RemoveComponent(nullptr, verse::component::StaticClass());
			});
		});
	});

	// End-to-end create -> list -> delete round-trip, feasible because DeleteEntity gives a clean
	// teardown. Pins DeleteEntity's success path plus CreateEntity / ListEntities on real content.
	// AddComponent / RemoveComponent SUCCESS is left to live in-editor validation: CreateEntity auto-adds
	// only a transform_component, and pinning a removable component here would mean betting on a
	// hard-coded concrete component class plus its remove/re-add semantics. Their guards are covered above.
	Describe(TEXT("Lifecycle round-trip"), [this]()
	{
		It(TEXT("create -> list -> delete -> gone"), [this]()
		{
			FSceneGraphEntityInfo Created;
			RaisedErrors->CaptureErrorsIn([this, &Created]()
			{
				Created = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("ToolsetRoundTripTest"));
			});
			ExpectNoException();
			UBaseEntity* const CreatedEntity = Created.Entity;
			if (!TestNotNull(TEXT("Entity created"), CreatedEntity))
			{
				return;  // nothing to clean up
			}

			// Appears in a name-filtered list.
			{
				TArray<FSceneGraphEntityInfo> Found;
				RaisedErrors->CaptureErrorsIn([this, &Found]() { Found = Subsystem->ListEntities(nullptr, TEXT("ToolsetRoundTripTest")).Entities; });
				ExpectNoException();
				TestTrue(TEXT("Created entity is listed"),
					Found.ContainsByPredicate([CreatedEntity](const FSceneGraphEntityInfo& EntityInfo) { return EntityInfo.Entity == CreatedEntity; }));
			}

			// Delete and confirm it's gone (always runs, so it cleans up even if the assert above failed).
			RaisedErrors->CaptureErrorsIn([this, CreatedEntity]() { Subsystem->DeleteEntity(CreatedEntity); });
			ExpectNoException();
			{
				TArray<FSceneGraphEntityInfo> Found;
				RaisedErrors->CaptureErrorsIn([this, &Found]() { Found = Subsystem->ListEntities(nullptr, TEXT("ToolsetRoundTripTest")).Entities; });
				ExpectNoException();
				// Filtered by the unique test name, so emptiness means gone without comparing against the now-freed CreatedEntity pointer.
				TestTrue(TEXT("Entity gone after delete"), Found.IsEmpty());
			}
		});
	});

	Describe(TEXT("Entity transform"), [this]()
	{
		It(TEXT("GetEntityTransform raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]() { Subsystem->GetEntityTransform(nullptr); });
		});

		It(TEXT("Round-trips an entity's world transform through set then get"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			const FTransform Target(FRotator(0.f, 90.f, 0.f), FVector(100.f, 200.f, 300.f), FVector(2.f, 2.f, 2.f));

			RaisedErrors->CaptureErrorsIn([this, Entity, &Target]() { Subsystem->SetEntityTransform(Entity, Target); });
			ExpectNoException();

			FTransform ReadBack;
			RaisedErrors->CaptureErrorsIn([this, &ReadBack, Entity]() { ReadBack = Subsystem->GetEntityTransform(Entity); });
			ExpectNoException();
			TestTrue(TEXT("GetEntityTransform location matches the set value"),
				ReadBack.GetLocation().Equals(Target.GetLocation()));

			DeleteScratchEntity(Entity);
			ExpectNoException();
		});
	});

	Describe(TEXT("GetEntityBounds"), [this]()
	{
		It(TEXT("Raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]() { Subsystem->GetEntityBounds(nullptr); });
		});

		It(TEXT("Reports no bounds for an entity without geometry"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ExpectNoException();
			if (!Entity)
			{
				return;
			}
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };

			FSceneGraphEntityBounds Bounds;
			RaisedErrors->CaptureErrorsIn([this, &Bounds, Entity]() { Bounds = Subsystem->GetEntityBounds(Entity); });
			ExpectNoException();
			TestFalse(TEXT("No bounds"), Bounds.bHasBounds);
			TestTrue(TEXT("Zero box"), Bounds.Min.IsZero() && Bounds.Max.IsZero() && Bounds.Extent.IsZero());
		});

		It(TEXT("Falls back to the transform location when asked"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ExpectNoException();
			if (!Entity)
			{
				return;
			}
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };

			const FVector Location(100.0, 200.0, 300.0);
			FSceneGraphEntityBounds Bounds;
			RaisedErrors->CaptureErrorsIn([this, &Bounds, Entity, &Location]()
			{
				Subsystem->SetEntityTransform(Entity, FTransform(Location));
				Bounds = Subsystem->GetEntityBounds(Entity, true, true);
			});
			ExpectNoException();
			TestTrue(TEXT("Has bounds"), Bounds.bHasBounds);
			TestTrue(TEXT("Min is the location"), Bounds.Min.Equals(Location));
			TestTrue(TEXT("Max is the location"), Bounds.Max.Equals(Location));
			TestTrue(TEXT("Zero extent"), Bounds.Extent.IsZero());
		});

		It(TEXT("Bounds a sphere light by its attenuation radius around the entity"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ExpectNoException();
			if (!Entity)
			{
				return;
			}
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };

			// A sphere light's box is its attenuation radius, 1000 by default, around its entity.
			const FVector Location(100.0, 200.0, 300.0);
			const FVector Radius(1000.0, 1000.0, 1000.0);
			FSceneGraphEntityBounds Bounds;
			RaisedErrors->CaptureErrorsIn([this, &Bounds, Entity, &Location]()
			{
				Subsystem->SetEntityTransform(Entity, FTransform(Location));
				Subsystem->AddComponent(Entity, verse::sphere_light_component::StaticClass());
				Bounds = Subsystem->GetEntityBounds(Entity, false);
			});
			ExpectNoException();
			TestTrue(TEXT("Has bounds"), Bounds.bHasBounds);
			TestTrue(TEXT("Min"), Bounds.Min.Equals(Location - Radius));
			TestTrue(TEXT("Max"), Bounds.Max.Equals(Location + Radius));
			TestTrue(TEXT("Center"), Bounds.Center.Equals(Location));
			TestTrue(TEXT("Extent"), Bounds.Extent.Equals(Radius));
		});

		It(TEXT("Includes a child's geometry only with descendants, following the parent's transform"), [this]()
		{
			UBaseEntity* Parent = CreateScratchEntity();
			ExpectNoException();
			if (!Parent)
			{
				return;
			}
			ON_SCOPE_EXIT { DeleteScratchEntity(Parent); };

			const FVector ParentLocation(1000.0, 0.0, 0.0);
			const FVector ChildOffset(0.0, 500.0, 0.0);
			FSceneGraphEntityBounds OwnBounds;
			FSceneGraphEntityBounds SubtreeBounds;
			FSceneGraphEntityBounds MovedBounds;
			RaisedErrors->CaptureErrorsIn([this, &OwnBounds, &SubtreeBounds, &MovedBounds, Parent, &ParentLocation, &ChildOffset]()
			{
				Subsystem->SetEntityTransform(Parent, FTransform(ParentLocation));
				const FSceneGraphEntityInfo Child = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform(ParentLocation + ChildOffset), TEXT("BoundsChild"), Parent);
				Subsystem->AddComponent(Child.Entity, verse::sphere_light_component::StaticClass());
				OwnBounds = Subsystem->GetEntityBounds(Parent, false);
				SubtreeBounds = Subsystem->GetEntityBounds(Parent, true);
				Subsystem->SetEntityTransform(Parent, FTransform(ParentLocation * 2.0));
				MovedBounds = Subsystem->GetEntityBounds(Parent, true);
			});
			ExpectNoException();
			TestFalse(TEXT("The parent alone has no geometry"), OwnBounds.bHasBounds);
			TestTrue(TEXT("The subtree has the child's geometry"), SubtreeBounds.bHasBounds);
			TestTrue(TEXT("Centered on the child"), SubtreeBounds.Center.Equals(ParentLocation + ChildOffset));
			TestTrue(TEXT("The child's box follows the moved parent"), MovedBounds.Center.Equals(ParentLocation * 2.0 + ChildOffset));
		});

		It(TEXT("Reports prefab contents relative to the prefab root"), [this]()
		{
			UEntityPrefab* Prefab = nullptr;
			UBaseEntity* Root = CreateScratchPrefab(Prefab);
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab); };
			if (!TestNotNull(TEXT("Scratch prefab"), Root))
			{
				return;
			}

			const FVector RelativeLocation(10.0, 20.0, 30.0);
			FSceneGraphEntityBounds Bounds;
			RaisedErrors->CaptureErrorsIn([this, &Bounds, Root, &RelativeLocation]()
			{
				const FSceneGraphEntityInfo Child = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform(RelativeLocation), TEXT("BoundsChild"), Root);
				Bounds = Subsystem->GetEntityBounds(Child.Entity, true, true);
			});
			ExpectNoException();
			TestTrue(TEXT("Has bounds"), Bounds.bHasBounds);
			TestTrue(TEXT("At the relative location"), Bounds.Min.Equals(RelativeLocation));
		});
	});

	Describe(TEXT("ReparentEntity"), [this]()
	{
		It(TEXT("Raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]() { Subsystem->ReparentEntity(nullptr); });
		});

		It(TEXT("Moves an entity under a new parent, then back out to the root"), [this]()
		{
			UBaseEntity* Moved = CreateScratchEntity();
			UBaseEntity* NewParent = CreateScratchEntity();
			// Moved first: deleting the parent would cascade to it.
			ON_SCOPE_EXIT
			{
				DeleteScratchEntity(Moved);
				DeleteScratchEntity(NewParent);
			};
			ExpectNoException();
			TestNotNull(TEXT("The entity to move was created"), Moved);
			TestNotNull(TEXT("The new parent was created"), NewParent);
			if (!Moved || !NewParent)
			{
				return;
			}

			FSceneGraphEntityInfo Result;
			RaisedErrors->CaptureErrorsIn([this, &Result, Moved, NewParent]() { Result = Subsystem->ReparentEntity(Moved, NewParent); });
			ExpectNoException();
			TestTrue(TEXT("The same entity is returned, so the move kept its identity"), Result.Entity == Moved);

			TArray<FSceneGraphEntityInfo> Children;
			RaisedErrors->CaptureErrorsIn([this, &Children, NewParent]()
			{
				Children = Subsystem->ListEntities(NewParent, TEXT(""), /*InstanceOfPrefabFilter=*/ nullptr, /*bRecursive=*/ false).Entities;
			});
			ExpectNoException();
			TestTrue(TEXT("The entity is a child of the new parent"),
				Children.ContainsByPredicate([Moved](const FSceneGraphEntityInfo& EntityInfo) { return EntityInfo.Entity == Moved; }));

			// Omitting the parent moves it to the top of its own hierarchy, here the level's root.
			RaisedErrors->CaptureErrorsIn([this, Moved]() { Subsystem->ReparentEntity(Moved); });
			ExpectNoException();

			RaisedErrors->CaptureErrorsIn([this, &Children, NewParent]()
			{
				Children = Subsystem->ListEntities(NewParent, TEXT(""), /*InstanceOfPrefabFilter=*/ nullptr, /*bRecursive=*/ false).Entities;
			});
			ExpectNoException();
			TestFalse(TEXT("The entity is no longer a child of that parent"),
				Children.ContainsByPredicate([Moved](const FSceneGraphEntityInfo& EntityInfo) { return EntityInfo.Entity == Moved; }));
		});

		It(TEXT("Keeps the entity's world transform, as the outliner does"), [this]()
		{
			UBaseEntity* Moved = CreateScratchEntity();
			UBaseEntity* NewParent = CreateScratchEntity();
			ON_SCOPE_EXIT
			{
				DeleteScratchEntity(Moved);
				DeleteScratchEntity(NewParent);
			};
			ExpectNoException();
			if (!Moved || !NewParent)
			{
				return;
			}

			RaisedErrors->CaptureErrorsIn([this, NewParent]()
			{
				Subsystem->SetEntityTransform(NewParent, FTransform(FVector(0.f, 0.f, 500.f)));
			});
			ExpectNoException();

			FTransform WorldAfter;
			RaisedErrors->CaptureErrorsIn([this, Moved, NewParent, &WorldAfter]()
			{
				Subsystem->ReparentEntity(Moved, NewParent);
				WorldAfter = Subsystem->GetEntityTransform(Moved);
			});
			ExpectNoException();
			TestTrue(TEXT("The world location is unchanged"), WorldAfter.GetLocation().Equals(FVector::ZeroVector));
		});

		It(TEXT("Raises when the entity is already a child of the target"), [this]()
		{
			UBaseEntity* Moved = CreateScratchEntity();
			UBaseEntity* NewParent = CreateScratchEntity();
			ON_SCOPE_EXIT
			{
				DeleteScratchEntity(Moved);
				DeleteScratchEntity(NewParent);
			};
			ExpectNoException();
			TestNotNull(TEXT("The entity to move was created"), Moved);
			TestNotNull(TEXT("The new parent was created"), NewParent);
			if (!Moved || !NewParent)
			{
				return;
			}

			RaisedErrors->CaptureErrorsIn([this, Moved, NewParent]() { Subsystem->ReparentEntity(Moved, NewParent); });
			ExpectNoException();

			ExpectRaise(TEXT("is already a child of"), [this, Moved, NewParent]() { Subsystem->ReparentEntity(Moved, NewParent); });

			RaisedErrors->CaptureErrorsIn([this, Moved]() { Subsystem->ReparentEntity(Moved); });
			ExpectNoException();
		});

		It(TEXT("Raises on a move that would make the hierarchy circular"), [this]()
		{
			UBaseEntity* Parent = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Parent); };
			ExpectNoException();
			if (!TestNotNull(TEXT("The parent entity was created"), Parent))
			{
				return;
			}

			// Under itself, and under its own descendant: both refused by the engine's parenting check.
			ExpectRaise(TEXT("Cannot move"), [this, Parent]() { Subsystem->ReparentEntity(Parent, Parent); });

			FSceneGraphEntityInfo Child;
			RaisedErrors->CaptureErrorsIn([this, &Child, Parent]()
			{
				Child = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("ToolsetReparentChild"), Parent);
			});
			ExpectNoException();
			if (!Child.Entity)
			{
				return;
			}

			ExpectRaise(TEXT("Cannot move"), [this, Parent, &Child]() { Subsystem->ReparentEntity(Parent, Child.Entity); });
		});

		It(TEXT("Raises on the level's own root entity"), [this]()
		{
			// The scratch entity is only here to force the level's ALevelEntity actor into existence.
			UBaseEntity* Scratch = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Scratch); };
			ExpectNoException();
			if (!Scratch)
			{
				return;
			}

			ULevel* Level = GetEditorPersistentLevel();
			ALevelEntity* LevelEntityActor = Level ? ALevelEntity::GetLevelEntityActor(Level) : nullptr;
			if (!TestNotNull(TEXT("Level entity actor exists"), LevelEntityActor))
			{
				return;
			}

			// Safe on the live editor world's root: the refusal is decided before anything is mutated.
			ExpectRaise(TEXT("the engine created and owns"), [this, LevelEntityActor, Scratch]()
			{
				Subsystem->ReparentEntity(LevelEntityActor->GetLevelEntity(), Scratch);
			});
		});

		It(TEXT("Raises on a saved entity moved under a transient parent, and moves a transient one"), [this]()
		{
			UBaseEntity* Saved = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Saved); };
			FSceneGraphEntityInfo TransientParent;
			FSceneGraphEntityInfo TransientMoved;
			RaisedErrors->CaptureErrorsIn([this, &TransientParent, &TransientMoved]()
			{
				TransientParent = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("ToolsetTransientParent"), nullptr, /*bWorldSpace=*/ true, /*bTransient=*/ true);
				TransientMoved = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("ToolsetTransientMoved"), nullptr, /*bWorldSpace=*/ true, /*bTransient=*/ true);
			});
			UBaseEntity* TransientParentEntity = TransientParent.Entity;
			UBaseEntity* TransientMovedEntity = TransientMoved.Entity;
			ON_SCOPE_EXIT
			{
				DeleteScratchEntity(TransientMovedEntity);
				DeleteScratchEntity(TransientParentEntity);
			};
			ExpectNoException();
			if (Saved == nullptr || TransientParentEntity == nullptr || TransientMovedEntity == nullptr)
			{
				AddError(TEXT("The saved entity or a transient entity was not created"));
				return;
			}

			ExpectRaise(TEXT("Cannot move a saved entity"), [this, Saved, TransientParentEntity]()
			{
				Subsystem->ReparentEntity(Saved, TransientParentEntity);
			});

			RaisedErrors->CaptureErrorsIn([this, TransientMovedEntity, TransientParentEntity]()
			{
				Subsystem->ReparentEntity(TransientMovedEntity, TransientParentEntity);
			});
			ExpectNoException();
			const verse::entity* MovedVerseEntity = Cast<verse::entity>(TransientMovedEntity);
			if (MovedVerseEntity == nullptr)
			{
				AddError(TEXT("The moved entity is not a Verse entity"));
				return;
			}
			TestTrue(TEXT("The transient entity is under the transient parent"), MovedVerseEntity->GetParentNative() == TransientParentEntity);
		});
	});

	Describe(TEXT("RenameEntity"), [this]()
	{
		It(TEXT("Raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]() { Subsystem->RenameEntity(nullptr, TEXT("Name")); });
		});

		It(TEXT("Raises on an empty name"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			ExpectRaise(TEXT("A new name is required"), [this, Entity]() { Subsystem->RenameEntity(Entity, TEXT("")); });
		});

		It(TEXT("Raises on a name an object name cannot hold"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			ExpectRaise(TEXT("is not a valid entity name"), [this, Entity]() { Subsystem->RenameEntity(Entity, TEXT("Bad/Name")); });
		});

		// Entity names become Verse field names and One File Per Entity package path segments, so they must be
		// legal Verse identifiers. A lone "_" is refused too, even though "_" plus the entity's unique suffix is legal.
		const TCHAR* InvalidNames[] = { TEXT("My Entity"), TEXT("My:Entity"), TEXT("My+Entity"), TEXT("My-Entity"), TEXT("1Entity"), TEXT("_") };
		for (const TCHAR* InvalidName : InvalidNames)
		{
			It(FString::Printf(TEXT("Raises on a name that is not a legal Verse identifier: '%s'"), InvalidName), [this, InvalidName]()
			{
				UBaseEntity* Entity = CreateScratchEntity();
				ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
				ExpectNoException();
				if (!Entity)
				{
					return;
				}

				ExpectRaise(TEXT("is not a valid entity name"), [this, Entity, InvalidName]() { Subsystem->RenameEntity(Entity, InvalidName); });
			});
		}

		It(TEXT("Leaves the name unchanged when the new name is rejected"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			verse::entity* VerseEntity = Cast<verse::entity>(Entity);
			if (!TestNotNull(TEXT("The scratch entity is a Verse entity"), VerseEntity))
			{
				return;
			}

			const FName NameBefore = VerseEntity->GetFName();
			FText Error;
			TestFalse(TEXT("SceneGraphUtil::RenameEntity refuses an illegal name"),
				UE::SceneGraphUtil::RenameEntity(VerseEntity, TEXT("Bad Name"), &Error));
			TestFalse(TEXT("The refusal gives a reason"), Error.IsEmpty());
			TestEqual(TEXT("The entity keeps its name"), VerseEntity->GetFName(), NameBefore);
		});

		It(TEXT("Trims whitespace around a new name"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			// Surrounding spaces go, as the rename widget trims them.
			const FString NewName = FString::Printf(
				TEXT("ToolsetTrimmed_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));

			FSceneGraphEntityInfo Result;
			RaisedErrors->CaptureErrorsIn([this, &Result, Entity, &NewName]()
			{
				Result = Subsystem->RenameEntity(Entity, FString::Printf(TEXT("  %s  "), *NewName));
			});
			ExpectNoException();
			TestTrue(TEXT("The reported name starts with the trimmed name"), Result.UniqueName.StartsWith(NewName));
		});

		It(TEXT("Renames an entity, keeping its uniquifying suffix"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}

			// Unique per run, so the search below cannot match a leftover from an earlier one.
			const FString NewName = FString::Printf(
				TEXT("ToolsetRenamed_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));

			FSceneGraphEntityInfo Result;
			RaisedErrors->CaptureErrorsIn([this, &Result, Entity, &NewName]() { Result = Subsystem->RenameEntity(Entity, NewName); });
			ExpectNoException();
			TestTrue(TEXT("The same entity is returned, so the rename kept its identity"), Result.Entity == Entity);
			TestTrue(TEXT("The reported name starts with the requested name"), Result.UniqueName.StartsWith(NewName));
			TestTrue(TEXT("The reported name is not the requested name alone"), Result.UniqueName != NewName);

			TArray<FSceneGraphEntityInfo> Found;
			RaisedErrors->CaptureErrorsIn([this, &Found, &NewName]()
			{
				Found = Subsystem->ListEntities(nullptr, NewName).Entities;
			});
			ExpectNoException();
			TestFalse(TEXT("The entity is findable under its new name"), Found.IsEmpty());

			// A second rename must reuse the suffix rather than mint a new one, which is what makes
			// the suffix stable enough to be worth re-appending at all.
			const FString SecondName = NewName + TEXT("Again");
			FSceneGraphEntityInfo SecondResult;
			RaisedErrors->CaptureErrorsIn([this, &SecondResult, Entity, &SecondName]()
			{
				SecondResult = Subsystem->RenameEntity(Entity, SecondName);
			});
			ExpectNoException();
			TestEqual(TEXT("The entity keeps the suffix it already had"),
				SecondResult.UniqueName.RightChop(SecondName.Len()),
				Result.UniqueName.RightChop(NewName.Len()));
		});

		It(TEXT("Raises on the reserved name None"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!TestNotNull(TEXT("The entity to rename was created"), Entity))
			{
				return;
			}

			ExpectRaise(TEXT("reserved name"), [this, Entity]() { Subsystem->RenameEntity(Entity, TEXT("none")); });
		});

		It(TEXT("Raises on a name too long for an object name"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!TestNotNull(TEXT("The entity to rename was created"), Entity))
			{
				return;
			}

			// Refused before the engine sees it: storing an over-long name asserts, and the engine
			// rename's dry run does not catch it.
			ExpectRaise(TEXT("must be shorter than"), [this, Entity]()
			{
				Subsystem->RenameEntity(Entity, FString::ChrN(NAME_SIZE, TEXT('A')));
			});
		});

		It(TEXT("Raises on the level's own root entity"), [this]()
		{
			UBaseEntity* Scratch = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Scratch); };
			ExpectNoException();
			if (!Scratch)
			{
				return;
			}

			ULevel* Level = GetEditorPersistentLevel();
			ALevelEntity* LevelEntityActor = Level ? ALevelEntity::GetLevelEntityActor(Level) : nullptr;
			if (!TestNotNull(TEXT("Level entity actor exists"), LevelEntityActor))
			{
				return;
			}

			ExpectRaise(TEXT("the engine created and owns"), [this, LevelEntityActor]()
			{
				Subsystem->RenameEntity(LevelEntityActor->GetLevelEntity(), TEXT("NotTheRoot"));
			});
		});
	});

	Describe(TEXT("SaveEntities"), [this]()
	{
		It(TEXT("Raises on an empty list"), [this]()
		{
			ExpectRaise(TEXT("No entities were provided"), [this]() { Subsystem->SaveEntities({}); });
		});

		It(TEXT("Raises on a null entity"), [this]()
		{
			ExpectRaise(TEXT("No entity was provided"), [this]() { Subsystem->SaveEntities({ nullptr }); });
		});

		It(TEXT("Refuses the entities of a prefab, and both describe tools tell where each prefab entity is stored"), [this]()
		{
			UEntityPrefab* Prefab = nullptr;
			UBaseEntity* Root = CreateScratchPrefab(Prefab);
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab); };
			TestNotNull(TEXT("Scratch prefab has a template root entity"), Root);
			if (Root == nullptr)
			{
				return;
			}

			verse::entity* RootEntity = Cast<verse::entity>(Root);
			UBaseEntity* Child = CreateChildEntity(Root, TEXT("ToolsetPrefabChild"));
			ExpectNoException();
			if (Child == nullptr || RootEntity == nullptr || Prefab == nullptr)
			{
				AddError(TEXT("The prefab child was not created"));
				return;
			}
			const UPackage* PrefabPackage = Prefab->GetPackage();

			// Case: prefab root and child stored in the prefab's file. Neither can be saved alone.
			ExpectSaveRefused(Root);
			ExpectSaveRefused(Child);
			FSceneGraphPrefabDescription PrefabDescription;
			RaisedErrors->CaptureErrorsIn([this, &PrefabDescription, Prefab]() { PrefabDescription = Subsystem->DescribePrefab(Prefab); });
			ExpectNoException();
			if (!TestEqual(TEXT("The prefab root and its child are described"), PrefabDescription.Entities.Num(), 2))
			{
				return;
			}
			TestEntityStorage(TEXT("Prefab root"), PrefabDescription.Entities[0], EStorage::HomeFile, PrefabPackage);
			TestEntityStorage(TEXT("Prefab child"), PrefabDescription.Entities[1], EStorage::HomeFile, PrefabPackage);
			TestEqual(TEXT("No prefab entity is counted"), PrefabDescription.NumEntitiesInExternalPackages, 0);
			TestArchetypeStorage(TEXT("Prefab child"), Child, EStorage::HomeFile, PrefabPackage, PrefabPackage);

			// Case: prefab child with its own file, once the root saves its entities as external files.
			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(RootEntity, true);
			ON_SCOPE_EXIT { UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(RootEntity, false); };
			RaisedErrors->CaptureErrorsIn([this, &PrefabDescription, Prefab]() { PrefabDescription = Subsystem->DescribePrefab(Prefab); });
			ExpectNoException();
			if (!TestEqual(TEXT("The prefab root and its external child are described"), PrefabDescription.Entities.Num(), 2))
			{
				return;
			}
			TestEntityStorage(TEXT("Prefab root with an external child"), PrefabDescription.Entities[0], EStorage::HomeFile, PrefabPackage);
			TestEntityStorage(TEXT("External prefab child"), PrefabDescription.Entities[1], EStorage::TopOfExternalFile, Child->GetPackage());
			TestEqual(TEXT("Only the external prefab child is counted"), PrefabDescription.NumEntitiesInExternalPackages, 1);
			TestArchetypeStorage(TEXT("External prefab child"), Child, EStorage::TopOfExternalFile, Child->GetPackage(), PrefabPackage);
		});

		It(TEXT("Saves only an entity with its own file, and both describe tools tell where each entity and component is stored"), [this]()
		{
			ULevelEditorSubsystem* LevelEditorSubsystem = GEditor->GetEditorSubsystem<ULevelEditorSubsystem>();
			ULevel* OriginalLevel = GetEditorPersistentLevel();
			const FString OriginalLevelPath = OriginalLevel ? OriginalLevel->GetPackage()->GetName() : FString();

			// The entity's file sits beside its level's, so the level needs a writable place on disk.
			FTestAssetSandbox Sandbox(TEXT("SceneGraphEditorSubsystemSpec"));
			ON_SCOPE_EXIT
			{
				// The sandbox cannot delete a level that is still open, and a /Temp level has no file to load back.
				if (OriginalLevelPath.IsEmpty() || FPackageName::IsTempPackage(OriginalLevelPath))
				{
					UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap=*/ false);
				}
				else
				{
					LevelEditorSubsystem->LoadLevel(OriginalLevelPath);
				}
			};
			if (!TestTrue(TEXT("Level created"), LevelEditorSubsystem->NewLevel(Sandbox.Folder() / FTestAssetSandbox::UniqueName(TEXT("SaveEntitiesLevel")))))
			{
				return;
			}

			ULevel* Level = GetEditorPersistentLevel();
			if (Level == nullptr)
			{
				AddError(TEXT("The new level has no persistent level"));
				return;
			}

			const UPackage* LevelPackage = Level->GetPackage();

			// Case: entity, child and component stored in the level's file. Neither entity can be saved alone.
			UBaseEntity* InlineEntity = CreateScratchEntity();
			UBaseEntity* InlineChild = InlineEntity ? CreateChildEntity(InlineEntity, TEXT("ToolsetInlineChild")) : nullptr;
			ExpectNoException();
			if (InlineEntity == nullptr || InlineChild == nullptr)
			{
				AddError(TEXT("The entities of the level's file were not created"));
				return;
			}
			FSceneGraphWorldTree Tree;
			RaisedErrors->CaptureErrorsIn([this, &Tree, InlineEntity]() { Tree = Subsystem->DescribeWorld(InlineEntity); });
			ExpectNoException();
			if (!TestEqual(TEXT("The entity in the level's file and its child are described"), Tree.Entities.Num(), 2))
			{
				return;
			}
			TestEntityStorage(TEXT("Entity in the level's file"), Tree.Entities[0], EStorage::HomeFile, LevelPackage);
			TestEntityStorage(TEXT("Child of an entity in the level's file"), Tree.Entities[1], EStorage::HomeFile, LevelPackage);
			TestEqual(TEXT("No entity in the level's file is counted"), Tree.NumEntitiesInExternalPackages, 0);
			TestArchetypeStorage(TEXT("Entity in the level's file"), InlineEntity, EStorage::HomeFile, LevelPackage, LevelPackage);
			TestArchetypeStorage(TEXT("Child of an entity in the level's file"), InlineChild, EStorage::HomeFile, LevelPackage, LevelPackage);
			TestArchetypeStorage(TEXT("Component of an entity in the level's file"), GetFirstComponent(InlineEntity), EStorage::HomeFile, LevelPackage, LevelPackage);
			ExpectSaveRefused(InlineEntity);
			ExpectSaveRefused(InlineChild);
			DeleteScratchEntity(InlineEntity);
			ExpectNoException();

			// Case: entity with its own file, once the level saves its entities as external files. It can be saved alone.
			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(ALevelEntity::GetOrCreateLevelEntityActor(Level)->GetLevelEntity(), true);

			UBaseEntity* Scratch = CreateScratchEntity();
			ExpectNoException();
			if (Scratch == nullptr)
			{
				return;
			}
			TestTrue(TEXT("Entity package starts dirty (never saved)"), Scratch->GetPackage()->IsDirty());

			RaisedErrors->CaptureErrorsIn([this, Scratch]() { Subsystem->SaveEntities({ Scratch }); });
			ExpectNoException();
			TestFalse(TEXT("Entity package no longer dirty after saving"), Scratch->GetPackage()->IsDirty());

			// Case: child and component stored inside that entity's file. The child cannot be saved alone.
			UBaseEntity* NestedEntity = CreateChildEntity(Scratch, TEXT("ToolsetNestedTest"));
			ExpectNoException();
			if (NestedEntity == nullptr)
			{
				AddError(TEXT("The nested entity was not created"));
				return;
			}
			const UPackage* ScratchPackage = Scratch->GetPackage();
			ExpectSaveRefused(NestedEntity);
			RaisedErrors->CaptureErrorsIn([this, &Tree, Scratch]() { Tree = Subsystem->DescribeWorld(Scratch); });
			ExpectNoException();
			if (!TestEqual(TEXT("The entity and its nested child are described"), Tree.Entities.Num(), 2))
			{
				return;
			}
			TestEntityStorage(TEXT("Entity with its own file"), Tree.Entities[0], EStorage::TopOfExternalFile, ScratchPackage);
			TestEntityStorage(TEXT("Entity nested in that file"), Tree.Entities[1], EStorage::InsideExternalFile, ScratchPackage);
			TestEqual(TEXT("Both entities are counted"), Tree.NumEntitiesInExternalPackages, 2);
			TestArchetypeStorage(TEXT("Entity with its own file"), Scratch, EStorage::TopOfExternalFile, ScratchPackage, LevelPackage);
			TestArchetypeStorage(TEXT("Entity nested in that file"), NestedEntity, EStorage::InsideExternalFile, ScratchPackage, LevelPackage);
			TestArchetypeStorage(TEXT("Component of the entity with its own file"), GetFirstComponent(Scratch), EStorage::InsideExternalFile, ScratchPackage, LevelPackage);
		});
	});

	Describe(TEXT("Selection"), [this]()
	{
		It(TEXT("SelectEntities and GetSelectedEntities round-trip an entity and its component created in the same frame, and leave actors out"), [this]()
		{
			ULevelEditorSubsystem* LevelEditorSubsystem = GEditor->GetEditorSubsystem<ULevelEditorSubsystem>();
			UWorld* World = UE::SceneGraphScripting::FindEditorWorld();
			UTypedElementSelectionSet* SelectionSet = LevelEditorSubsystem ? LevelEditorSubsystem->GetSelectionSet() : nullptr;
			if (SelectionSet == nullptr || World == nullptr)
			{
				AddInfo(TEXT("Skipping: no level editor is open."));
				return;
			}

			const FTypedElementSelectionSetState OriginalSelection = SelectionSet->GetCurrentSelectionState();
			UBaseEntity* Entity = CreateScratchEntity();
			AActor* Actor = World->SpawnActor<AActor>(AActor::StaticClass());
			ON_SCOPE_EXIT
			{
				SelectionSet->RestoreSelectionState(OriginalSelection);
				DeleteScratchEntity(Entity);
				if (Actor != nullptr)
				{
					Actor->Destroy();
				}
			};
			ExpectNoException();
			UObject* Component = Entity ? GetFirstComponent(Entity) : nullptr;
			if (Entity == nullptr || Component == nullptr || Actor == nullptr)
			{
				AddError(TEXT("The entity, its component or the scratch actor was not created"));
				return;
			}

			TArray<UObject*> Selected;
			auto SelectAndRead = [this, &Selected](const TArray<UObject*>& Objects)
			{
				RaisedErrors->CaptureErrorsIn([this, &Selected, &Objects]()
				{
					Subsystem->SelectEntities(Objects);
					Selected = Subsystem->GetSelectedEntities();
				});
				ExpectNoException();
			};

			SelectAndRead({ Entity });
			TestTrue(TEXT("The entity alone is selected"), Selected.Num() == 1 && Selected[0] == Entity);
			SelectAndRead({ Component });
			TestTrue(TEXT("The component alone is selected"), Selected.Num() == 1 && Selected[0] == Component);
			SelectAndRead({ Entity, Component });
			TestTrue(TEXT("The entity and the component are selected together"), Selected.Num() == 2 && Selected.Contains(Entity) && Selected.Contains(Component));

			// The text names the refused object so the spec can expect both refusals.
			ExpectRaise(FString::Printf(TEXT("'%s' is not an entity"), *Actor->GetPathName()), [this, Entity, Actor]() { Subsystem->SelectEntities({ Entity, Actor }); });
			// A class default entity is in no level.
			UObject* DefaultEntity = verse::entity::StaticClass()->GetDefaultObject();
			ExpectRaise(FString::Printf(TEXT("'%s' is not an entity"), *GetPathNameSafe(DefaultEntity)), [this, DefaultEntity]() { Subsystem->SelectEntities({ DefaultEntity }); });
			GEditor->SelectActor(Actor, /*bInSelected=*/ true, /*bNotify=*/ false);
			TestTrue(TEXT("The scratch actor is selected"), Actor->IsSelected());
			RaisedErrors->CaptureErrorsIn([this, &Selected]() { Selected = Subsystem->GetSelectedEntities(); });
			TestTrue(TEXT("Refused calls keep the selection, and a selected actor is left out"), Selected.Num() == 2 && Selected.Contains(Entity) && Selected.Contains(Component));

			SelectAndRead({});
			TestTrue(TEXT("No objects clears the selection"), Selected.IsEmpty());
		});

		It(TEXT("SelectEntities and GetSelectedEntities reach the editor a prefab is open in, and each editor refuses the other's entities"), [this]()
		{
			if (UE::SceneGraphScripting::FindEditorWorld() == nullptr)
			{
				AddInfo(TEXT("Skipping: no level editor is open."));
				return;
			}

			UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
			UEntityPrefab* Prefab = nullptr;
			UBaseEntity* Root = CreateScratchPrefab(Prefab);
			UBaseEntity* LevelEntity = CreateScratchEntity();
			ON_SCOPE_EXIT
			{
				if (AssetEditorSubsystem != nullptr && Prefab != nullptr)
				{
					AssetEditorSubsystem->CloseAllEditorsForAsset(Prefab);
				}
				DeleteScratchEntity(LevelEntity);
				DeleteScratchPrefab(Prefab);
			};
			FSceneGraphEntityInfo Child;
			if (Root != nullptr)
			{
				RaisedErrors->CaptureErrorsIn([this, &Child, Root]() { Child = Subsystem->CreateEntity(verse::entity::StaticClass(), FTransform::Identity, TEXT("PrefabChild"), Root); });
			}
			ExpectNoException();
			UBaseEntity* ChildEntity = Child.Entity;
			if (AssetEditorSubsystem == nullptr || Prefab == nullptr || ChildEntity == nullptr || LevelEntity == nullptr)
			{
				AddError(TEXT("The scratch prefab, its child entity or the level entity was not created"));
				return;
			}

			ExpectRaise(FString::Printf(TEXT("'%s' is not open in an asset editor"), *Prefab->GetPathName()), [this, Prefab]() { Subsystem->GetSelectedEntities(Prefab); });

			AssetEditorSubsystem->OpenEditorForAsset(Prefab);
			TArray<UObject*> Selected;
			RaisedErrors->CaptureErrorsIn([this, &Selected, ChildEntity, Prefab]()
			{
				Subsystem->SelectEntities({ ChildEntity }, Prefab);
				Selected = Subsystem->GetSelectedEntities(Prefab);
			});
			ExpectNoException();
			TestTrue(TEXT("The prefab's entity is selected in the prefab editor"), Selected.Num() == 1 && Selected[0] == ChildEntity);

			ExpectRaise(FString::Printf(TEXT("'%s' is not an entity or an entity component shown in the editor of"), *LevelEntity->GetPathName()), [this, ChildEntity, LevelEntity, Prefab]() { Subsystem->SelectEntities({ ChildEntity, LevelEntity }, Prefab); });
			ExpectRaise(FString::Printf(TEXT("'%s' is not an entity or an entity component placed in a level"), *ChildEntity->GetPathName()), [this, ChildEntity]() { Subsystem->SelectEntities({ ChildEntity }); });
			RaisedErrors->CaptureErrorsIn([this, &Selected, Prefab]() { Selected = Subsystem->GetSelectedEntities(Prefab); });
			TestTrue(TEXT("Refused calls keep the prefab editor's selection"), Selected.Num() == 1 && Selected[0] == ChildEntity);

			RaisedErrors->CaptureErrorsIn([this, &Selected, Prefab]()
			{
				Subsystem->SelectEntities({}, Prefab);
				Selected = Subsystem->GetSelectedEntities(Prefab);
			});
			ExpectNoException();
			TestTrue(TEXT("No objects clears the prefab editor's selection"), Selected.IsEmpty());
		});
	});

	Describe(TEXT("Editor visibility"), [this]()
	{
		LatentIt(TEXT("Both tools refuse an entity created this tick, then SetEntitiesVisibleInEditor hides an entity with the entity below it and undo shows them again"), [this](const FDoneDelegate& Done)
		{
			using namespace UE::Editor::DataStorage;

			UWorld* World = UE::SceneGraphScripting::FindEditorWorld();
			const ICoreProvider* Storage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
			const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
			if (World == nullptr || Storage == nullptr || Compatibility == nullptr)
			{
				AddInfo(TEXT("Skipping: no level editor is open."));
				Done.Execute();
				return;
			}

			UBaseEntity* Parent = CreateScratchEntity();
			UBaseEntity* Child = Parent != nullptr ? CreateChildEntity(Parent, TEXT("VisibilityChild")) : nullptr;
			ExpectNoException();
			if (Parent == nullptr || Child == nullptr)
			{
				AddError(TEXT("The parent entity or its child was not created"));
				DeleteScratchEntity(Parent);
				Done.Execute();
				return;
			}

			// A class default entity is in no world.
			UBaseEntity* DefaultEntity = Cast<UBaseEntity>(verse::entity::StaticClass()->GetDefaultObject());
			ExpectRaise(FString::Printf(TEXT("'%s' is not an entity shown in an editor"), *GetPathNameSafe(DefaultEntity)), [this, DefaultEntity]() { Subsystem->IsEntityVisibleInEditor(DefaultEntity); });

			// An entity created this tick gets its columns on a later one, so both tools refuse it instead of answering without state.
			const RowHandle NewParentRow = Compatibility->FindRowWithCompatibleObjectExplicit(Parent);
			if (!Storage->IsRowAssigned(NewParentRow) || !Storage->HasColumns<FTypedElementWorldColumn>(NewParentRow))
			{
				const FString Refusal = FString::Printf(TEXT("'%s' was created in this editor tick"), *Parent->GetPathName());
				ExpectRaise(Refusal, [this, Parent]() { Subsystem->IsEntityVisibleInEditor(Parent); });
				ExpectRaise(Refusal, [this, Parent]() { Subsystem->SetEntitiesVisibleInEditor({ Parent }, false); });
			}

			// The rest runs on the first tick where the child and a component have their columns and sit below the parent's row.
			// The spec timeout fails a run where that never comes.
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this, Done, WeakParent = TWeakObjectPtr<UBaseEntity>(Parent), WeakChild = TWeakObjectPtr<UBaseEntity>(Child)](float DeltaTime)
			{
				const ICoreProvider* LiveStorage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
				const ICompatibilityProvider* LiveCompatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
				UBaseEntity* LiveParent = WeakParent.Get();
				UBaseEntity* LiveChild = WeakChild.Get();
				const UObject* Component = LiveParent != nullptr ? GetFirstComponent(LiveParent) : nullptr;
				if (LiveStorage == nullptr || LiveCompatibility == nullptr || LiveParent == nullptr || LiveChild == nullptr || Component == nullptr)
				{
					AddError(TEXT("The scratch entities, their component or the editor data storage went away before the rows got their columns"));
					DeleteScratchEntity(LiveParent);
					Done.Execute();
					return false;
				}
				const FHierarchyHandle Hierarchy = LiveStorage->FindHierarchyByName(UTedsEditorHierarchyFactory::EditorObjectHierarchyName);
				const RowHandle ParentRow = LiveCompatibility->FindRowWithCompatibleObjectExplicit(LiveParent);
				const RowHandle ChildRow = LiveCompatibility->FindRowWithCompatibleObjectExplicit(LiveChild);
				const RowHandle ComponentRow = LiveCompatibility->FindRowWithCompatibleObjectExplicit(Component);
				if (!LiveStorage->IsRowAssigned(ParentRow) ||
					!LiveStorage->HasColumns<FTypedElementWorldColumn>(ParentRow) ||
					!LiveStorage->IsRowAssigned(ChildRow) ||
					!LiveStorage->HasColumns<FTypedElementWorldColumn>(ChildRow) ||
					!LiveStorage->IsRowAssigned(ComponentRow) ||
					LiveStorage->GetParentRow(Hierarchy, ChildRow) != ParentRow ||
					LiveStorage->GetParentRow(Hierarchy, ComponentRow) != ParentRow)
				{
					return true;
				}

				auto IsVisible = [this](UBaseEntity* Entity)
				{
					bool bIsVisible = false;
					RaisedErrors->CaptureErrorsIn([this, &bIsVisible, Entity]() { bIsVisible = Subsystem->IsEntityVisibleInEditor(Entity); });
					return bIsVisible;
				};
				auto IsRowHidden = [](const ICoreProvider& InStorage, RowHandle Row)
				{
					const FVisibleInEditorColumn* VisibilityColumn = InStorage.GetColumn<FVisibleInEditorColumn>(Row);
					return VisibilityColumn != nullptr && !VisibilityColumn->bIsVisibleInEditor;
				};
				TestTrue(TEXT("A new entity, its child and its component are visible"), IsVisible(LiveParent) && IsVisible(LiveChild) && !IsRowHidden(*LiveStorage, ComponentRow));
				RaisedErrors->CaptureErrorsIn([this, LiveParent]() { Subsystem->SetEntitiesVisibleInEditor({ LiveParent }, false); });
				ExpectNoException();
				const bool bHidden = TestTrue(TEXT("Hiding the parent hides it and its child"), !IsVisible(LiveParent) && !IsVisible(LiveChild));
				TestTrue(TEXT("Hiding the parent hides its component in the same call"), IsRowHidden(*LiveStorage, ComponentRow));
				// A hide that changed nothing stored no transaction, so an undo would revert an earlier one.
				if (bHidden)
				{
					TestTrue(TEXT("Undo succeeded"), GEditor->UndoTransaction());
					TestTrue(TEXT("Undo shows the parent, its child and its component again"), IsVisible(LiveParent) && IsVisible(LiveChild) && !IsRowHidden(*LiveStorage, ComponentRow));
				}
				DeleteScratchEntity(LiveParent);
				Done.Execute();
				return false;
			}));
		});
	});

	Describe(TEXT("Prefab template"), [this]()
	{
		It(TEXT("Lists a prefab's contents from its template root"), [this]()
		{
			UEntityPrefab* Prefab = nullptr;
			UBaseEntity* Root = CreateScratchPrefab(Prefab);
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab); };
			TestNotNull(TEXT("Scratch prefab has a template root entity"), Root);
			if (!Root)
			{
				return;
			}

			TArray<FSceneGraphEntityInfo> Contents;
			RaisedErrors->CaptureErrorsIn([this, &Contents, Root]() { Contents = Subsystem->ListEntities(Root).Entities; });
			ExpectNoException();  // an empty prefab lists nothing, and that is not an error
		});

		It(TEXT("Creates, transforms, then deletes an entity inside a prefab template"), [this]()
		{
			UEntityPrefab* Prefab = nullptr;
			UBaseEntity* Root = CreateScratchPrefab(Prefab);
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab); };
			TestNotNull(TEXT("Scratch prefab has a template root entity"), Root);
			if (!Root)
			{
				return;
			}

			FSceneGraphEntityInfo Child;
			RaisedErrors->CaptureErrorsIn([this, &Child, Root]()
			{
				Child = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("TemplateChild"), Root);
			});
			ExpectNoException();
			TestNotNull(TEXT("CreateEntity returns the new template entity"), Child.Entity.Get());
			if (!Child.Entity)
			{
				return;
			}

			// The prefab root is the frame of reference: a template belongs to no world.
			const FTransform Target(FRotator::ZeroRotator, FVector(10.f, 20.f, 30.f), FVector::OneVector);
			RaisedErrors->CaptureErrorsIn([this, &Child, &Target]() { Subsystem->SetEntityTransform(Child.Entity, Target); });
			ExpectNoException();

			FTransform ReadBack;
			RaisedErrors->CaptureErrorsIn([this, &ReadBack, &Child]() { ReadBack = Subsystem->GetEntityTransform(Child.Entity); });
			ExpectNoException();
			TestTrue(TEXT("Template transform round-trips"), ReadBack.GetLocation().Equals(Target.GetLocation()));

			RaisedErrors->CaptureErrorsIn([this, &Child]() { Subsystem->DeleteEntity(Child.Entity); });
			ExpectNoException();
		});

		It(TEXT("Refuses to delete a prefab's root entity"), [this]()
		{
			UEntityPrefab* Prefab = nullptr;
			UBaseEntity* Root = CreateScratchPrefab(Prefab);
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab); };
			TestNotNull(TEXT("Scratch prefab has a template root entity"), Root);
			if (!Root)
			{
				return;
			}

			ExpectRaise(TEXT("prefab's root entity"), [this, Root]() { Subsystem->DeleteEntity(Root); });
		});

		It(TEXT("Refuses to move or rename a prefab's root entity"), [this]()
		{
			UEntityPrefab* Prefab = nullptr;
			UBaseEntity* Root = CreateScratchPrefab(Prefab);
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab); };
			TestNotNull(TEXT("Scratch prefab has a template root entity"), Root);
			if (!Root)
			{
				return;
			}

			FSceneGraphEntityInfo Child;
			RaisedErrors->CaptureErrorsIn([this, &Child, Root]()
			{
				Child = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("TemplateChild"), Root);
			});
			ExpectNoException();
			if (!Child.Entity)
			{
				return;
			}

			ExpectRaise(TEXT("prefab's root entity"), [this, Root, &Child]() { Subsystem->ReparentEntity(Root, Child.Entity); });
			ExpectRaise(TEXT("prefab's root entity"), [this, Root]() { Subsystem->RenameEntity(Root, TEXT("NotTheRoot")); });
		});

		It(TEXT("Moves an entity between parents inside a prefab template"), [this]()
		{
			UEntityPrefab* Prefab = nullptr;
			UBaseEntity* Root = CreateScratchPrefab(Prefab);
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab); };
			TestNotNull(TEXT("Scratch prefab has a template root entity"), Root);
			if (!Root)
			{
				return;
			}

			FSceneGraphEntityInfo First;
			FSceneGraphEntityInfo Second;
			RaisedErrors->CaptureErrorsIn([this, &First, Root, &Second]()
			{
				First = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("TemplateFirst"), Root);
				Second = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("TemplateSecond"), Root);
			});
			ExpectNoException();
			if (!First.Entity || !Second.Entity)
			{
				return;
			}

			// Both sides are in the same world, so the cross-world check has to let this through.
			RaisedErrors->CaptureErrorsIn([this, &Second, &First]() { Subsystem->ReparentEntity(Second.Entity, First.Entity); });
			ExpectNoException();

			TArray<FSceneGraphEntityInfo> Children;
			RaisedErrors->CaptureErrorsIn([this, &Children, &First]()
			{
				Children = Subsystem->ListEntities(First.Entity, TEXT(""), /*InstanceOfPrefabFilter=*/ nullptr, /*bRecursive=*/ false).Entities;
			});
			ExpectNoException();
			TestTrue(TEXT("The entity is a child of the other template entity"),
				Children.ContainsByPredicate([&Second](const FSceneGraphEntityInfo& EntityInfo) { return EntityInfo.Entity == Second.Entity; }));

			// Omitting the parent inside a template resolves to the template root. The generic parent
			// walk cannot find it, since a template root does not report itself a root entity.
			RaisedErrors->CaptureErrorsIn([this, &Second]() { Subsystem->ReparentEntity(Second.Entity); });
			ExpectNoException();

			RaisedErrors->CaptureErrorsIn([this, &Children, Root]()
			{
				Children = Subsystem->ListEntities(Root, TEXT(""), /*InstanceOfPrefabFilter=*/ nullptr, /*bRecursive=*/ false).Entities;
			});
			ExpectNoException();
			TestTrue(TEXT("The entity is back under the template root"),
				Children.ContainsByPredicate([&Second](const FSceneGraphEntityInfo& EntityInfo) { return EntityInfo.Entity == Second.Entity; }));
		});

		It(TEXT("Renames an entity inside a prefab template"), [this]()
		{
			UEntityPrefab* Prefab = nullptr;
			UBaseEntity* Root = CreateScratchPrefab(Prefab);
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab); };
			TestNotNull(TEXT("Scratch prefab has a template root entity"), Root);
			if (!Root)
			{
				return;
			}

			FSceneGraphEntityInfo Child;
			RaisedErrors->CaptureErrorsIn([this, &Child, Root]()
			{
				Child = Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("TemplateChild"), Root);
			});
			ExpectNoException();
			if (!Child.Entity)
			{
				return;
			}

			// A template child's archetype is a plain class default, not another prefab's subobject, so
			// the inherited-member guard has to let this through.
			const FString NewName = FString::Printf(
				TEXT("TemplateRenamed%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));

			FSceneGraphEntityInfo Result;
			RaisedErrors->CaptureErrorsIn([this, &Result, &Child, &NewName]() { Result = Subsystem->RenameEntity(Child.Entity, NewName); });
			ExpectNoException();
			TestTrue(TEXT("The reported name starts with the requested name"), Result.UniqueName.StartsWith(NewName));
		});

		It(TEXT("Refuses a class-default entity that is not a prefab template"), [this]()
		{
			// The editability guard admits a prefab's template hierarchy and nothing else: a native
			// verse::entity CDO is still process-wide class state.
			UBaseEntity* DefaultEntity = Cast<UBaseEntity>(verse::entity::StaticClass()->GetDefaultObject());
			if (!DefaultEntity)
			{
				return;
			}
			ExpectRaise(TEXT("class-default"), [this, DefaultEntity]()
			{
				Subsystem->CreateEntity(
					verse::entity::StaticClass(), FTransform::Identity, TEXT("Rejected"), DefaultEntity);
			});
		});
	});

	Describe(TEXT("DescribeArchetypeChain"), [this]()
	{
		It(TEXT("Follows a transient object to its class default object without touching either"), [this]()
		{
			UObject* Object = NewObject<USceneGraphEditorSubsystemTestSubobject>();
			UObject* Archetype = Object->GetArchetype();
			const bool bWasDirty = Object->GetPackage()->IsDirty();
			FOverridableManager* Manager = FOverridableManager::TryGet();
			const bool bWasTracked = Manager && Manager->IsEnabled(Object);

			FSceneGraphArchetypeReport Report;
			RaisedErrors->CaptureErrorsIn([this, &Report, Object]() { Report = Subsystem->DescribeArchetypeChain(Object); });
			ExpectNoException();
			if (!TestEqual(TEXT("One source is reported"), Report.Sources.Num(), 1))
			{
				return;
			}
			const FSceneGraphArchetypeSource& Source = Report.Sources[0];
			TestSamePtr(TEXT("The source is the object"), Source.Object.Get(), Object);
			TestEqual(TEXT("An object under no entity is a plain object"), Source.Role, ESceneGraphArchetypeSourceRole::Object);
			TestEqual(TEXT("The chain ends at an object without an archetype"), Source.ChainEnd, ESceneGraphArchetypeChainEnd::NoArchetype);
			TestEqual(TEXT("No chain is incomplete"), Report.NumIncompleteChains, 0);
			TestFalse(TEXT("Nothing is truncated"), Report.bTruncated);
			if (!TestTrue(TEXT("The chain reaches past the object"), Source.Chain.Num() > 1))
			{
				return;
			}
			const FSceneGraphArchetypeObject& Record = Report.Objects[Source.Chain[0]];
			const FSceneGraphArchetypeObject& ArchetypeRecord = Report.Objects[Source.Chain[1]];
			TestSamePtr(TEXT("The second record is the archetype"), ArchetypeRecord.Object.Get(), Archetype);
			TestTrue(TEXT("The archetype is a class default object"), ArchetypeRecord.bIsClassDefaultObject);
			TestEqual(TEXT("The first record links to the second"), Record.ArchetypeId, ArchetypeRecord.Id);
			TestNull(TEXT("A transient object has no owning class default object"), Record.OwningClassDefaultObject.Get());
			TestSamePtr(TEXT("Inspection leaves the archetype alone"), Object->GetArchetype(), Archetype);
			TestEqual(TEXT("Inspection leaves the package dirty state alone"), Object->GetPackage()->IsDirty(), bWasDirty);
			TestEqual(TEXT("Inspection does not enable override tracking"), Manager && Manager->IsEnabled(Object), bWasTracked);
		});

		It(TEXT("Stops at MaxChainDepth and keeps the archetype's identity"), [this]()
		{
			UObject* Object = NewObject<USceneGraphEditorSubsystemTestSubobject>();
			FSceneGraphArchetypeReport Report;
			RaisedErrors->CaptureErrorsIn([this, &Report, Object]() { Report = Subsystem->DescribeArchetypeChain(Object, /*MaxChainDepth=*/ 1); });
			ExpectNoException();
			if (!TestEqual(TEXT("One source is reported"), Report.Sources.Num(), 1) || !TestEqual(TEXT("One record is kept"), Report.Objects.Num(), 1))
			{
				return;
			}
			TestEqual(TEXT("The chain holds the object alone"), Report.Sources[0].Chain.Num(), 1);
			TestEqual(TEXT("The chain ends at the depth cap"), Report.Sources[0].ChainEnd, ESceneGraphArchetypeChainEnd::MaxChainDepth);
			TestTrue(TEXT("The cap is reported"), Report.bTruncated);
			TestEqual(TEXT("The capped chain counts as incomplete"), Report.NumIncompleteChains, 1);
			TestSamePtr(TEXT("The unlisted archetype is still named"), Report.Objects[0].Archetype.Get(), Object->GetArchetype());
			TestEqual(TEXT("No record id is made up for it"), Report.Objects[0].ArchetypeId, INDEX_NONE);
		});

		It(TEXT("Reports a placed entity's component under that entity"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}
			TArray<FSceneGraphEntityComponentInfo> Components;
			RaisedErrors->CaptureErrorsIn([this, &Components, Entity]() { Components = Subsystem->GetComponents(Entity); });
			ExpectNoException();
			if (!TestEqual(TEXT("The scratch entity carries its transform component"), Components.Num(), 1))
			{
				return;
			}
			UObject* Component = Components[0].Component.Get();
			FSceneGraphArchetypeReport Report;
			RaisedErrors->CaptureErrorsIn([this, &Report, Component]() { Report = Subsystem->DescribeArchetypeChain(Component); });
			ExpectNoException();
			if (!TestEqual(TEXT("One source is reported"), Report.Sources.Num(), 1) || !TestTrue(TEXT("The chain is not empty"), Report.Sources[0].Chain.Num() > 0))
			{
				return;
			}
			TestEqual(TEXT("The source is a component"), Report.Sources[0].Role, ESceneGraphArchetypeSourceRole::Component);
			TestSamePtr(TEXT("The source is under its entity"), Report.Sources[0].Entity.Get(), Entity);
			TestTrue(TEXT("The record is a transform component"), Report.Objects[Report.Sources[0].Chain[0]].bIsTransformComponent);
		});

		It(TEXT("Refuses a null object and a non-positive depth"), [this]()
		{
			ExpectRaise(TEXT("No object"), [this]() { Subsystem->DescribeArchetypeChain(nullptr); });
			UObject* Object = NewObject<USceneGraphEditorSubsystemTestSubobject>();
			ExpectRaise(TEXT("MaxChainDepth"), [this, Object]() { Subsystem->DescribeArchetypeChain(Object, /*MaxChainDepth=*/ 0); });
		});

		It(TEXT("Does not report a package as in an external package or as the top object of one"), [this]()
		{
			UPackage* Package = GetTransientPackage();
			TestArchetypeStorage(TEXT("Package"), Package, EStorage::HomeFile, Package, Package);
		});
	});

	Describe(TEXT("Archetype graph builder"), [this]()
	{
		It(TEXT("Records a shared class default object once, with a chain per object"), [this]()
		{
			UObject* ObjectA = NewObject<USceneGraphEditorSubsystemTestSubobject>();
			UObject* ObjectB = NewObject<USceneGraphEditorSubsystemTestSubobject>();
			FSceneGraphArchetypeReport Report;
			UE::SceneGraphScripting::FArchetypeGraphBuilder Builder{ Report, 100, 64, true, false };
			Builder.AddSource(ObjectA, nullptr, ESceneGraphArchetypeSourceRole::Object);
			Builder.AddSource(ObjectB, nullptr, ESceneGraphArchetypeSourceRole::Object);
			Builder.Finish();
			if (!TestEqual(TEXT("Each object is its own source"), Report.Sources.Num(), 2))
			{
				return;
			}
			if (!TestTrue(TEXT("Both chains reach an archetype"), Report.Sources[0].Chain.Num() > 1 && Report.Sources[1].Chain.Num() > 1))
			{
				return;
			}
			TestNotEqual(TEXT("The sources keep separate records"), Report.Sources[0].Chain[0], Report.Sources[1].Chain[0]);
			TestEqual(TEXT("The shared archetype has one record"), Report.Sources[0].Chain[1], Report.Sources[1].Chain[1]);
			TestEqual(TEXT("The shared record counts both chains"), Report.Objects[Report.Sources[0].Chain[1]].NumSourceChains, 2);
			TestEqual(TEXT("Both chains are complete"), Report.NumIncompleteChains, 0);
		});

		It(TEXT("Ends a chain at the object cap and at a cycle"), [this]()
		{
			UObject* Object = NewObject<USceneGraphEditorSubsystemTestSubobject>();
			FSceneGraphArchetypeReport Capped;
			UE::SceneGraphScripting::FArchetypeGraphBuilder CapBuilder{ Capped, 1, 64, false, false };
			CapBuilder.AddSource(Object, nullptr, ESceneGraphArchetypeSourceRole::Object);
			CapBuilder.Finish();
			TestEqual(TEXT("One record is kept"), Capped.Objects.Num(), 1);
			if (TestEqual(TEXT("The capped source is reported"), Capped.Sources.Num(), 1))
			{
				TestEqual(TEXT("The chain ends at the object cap"), Capped.Sources[0].ChainEnd, ESceneGraphArchetypeChainEnd::MaxObjects);
			}
			TestTrue(TEXT("The cap is reported"), Capped.bTruncated);

			FSceneGraphArchetypeReport Cyclic;
			UE::SceneGraphScripting::FArchetypeGraphBuilder CycleBuilder{ Cyclic, 100, 64, false, false };
			// A corrupt edge in the builder's own snapshot; the object is never touched.
			const int32 ObjectId = CycleBuilder.Intern(Object);
			CycleBuilder.Archetypes[ObjectId] = Object;
			CycleBuilder.AddSource(Object, nullptr, ESceneGraphArchetypeSourceRole::Object);
			if (TestEqual(TEXT("The cyclic source is reported"), Cyclic.Sources.Num(), 1))
			{
				TestEqual(TEXT("The cycle is detected"), Cyclic.Sources[0].ChainEnd, ESceneGraphArchetypeChainEnd::Cycle);
			}
			TestEqual(TEXT("The cycle counts as incomplete"), Cyclic.NumIncompleteChains, 1);
			TestTrue(TEXT("The cycle is a coverage gap"), Cyclic.CoverageGaps.Contains(ESceneGraphCoverageGap::ArchetypeCycle));
		});

		It(TEXT("Counts only leaf transform overrides on a transform component as placement overrides"), [this]()
		{
			TArray<FSceneGraphOverrideEntry> Entries;
			FSceneGraphOverrideEntry& Local = Entries.AddDefaulted_GetRef();
			Local.PropertyPath = ::Verse::Names::VersePropToUEFName(TEXT("LocalTransformInternal")).ToString() + TEXT(".Translation");
			FSceneGraphOverrideEntry& Origin = Entries.AddDefaulted_GetRef();
			Origin.PropertyPath = ::Verse::Names::VersePropToUEFName(TEXT("Origin")).ToString();
			FSceneGraphOverrideEntry& Intermediate = Entries.AddDefaulted_GetRef();
			Intermediate.PropertyPath = ::Verse::Names::VersePropToUEFName(TEXT("GlobalTransformInternal")).ToString();
			Intermediate.bIntermediate = true;
			TestEqual(TEXT("Only the leaf local transform entry counts"),
				UE::SceneGraphScripting::CountPlacementOverrides(verse::transform_component::StaticClass()->GetDefaultObject(), Entries), 1);
			TestEqual(TEXT("The same paths on another object are not placement"),
				UE::SceneGraphScripting::CountPlacementOverrides(NewObject<USceneGraphEditorSubsystemTestSubobject>(), Entries), 0);
		});

		It(TEXT("Adds nothing for a zero entity budget and says so"), [this]()
		{
			verse::entity* Root = NewObject<verse::entity>();
			FSceneGraphArchetypeReport Report;
			UE::SceneGraphScripting::BuildArchetypeGraph({ Root }, Report, /*MaxEntities=*/ 0, /*MaxObjects=*/ 10, /*MaxChainDepth=*/ 64,
				/*bIncludeComponents=*/ true, /*bIncludeSubobjects=*/ false, /*bIncludeOverrides=*/ false, /*bIncludeProperties=*/ false);
			TestTrue(TEXT("No source is added"), Report.Sources.IsEmpty());
			TestTrue(TEXT("The omission is reported"), Report.bTruncated);
		});
	});

	Describe(TEXT("DescribeArchetypeGraph"), [this]()
	{
		It(TEXT("Describes a placed entity's subtree with a chain for the entity and each component"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}
			FSceneGraphArchetypeReport Report;
			RaisedErrors->CaptureErrorsIn([this, &Report, Entity]() { Report = Subsystem->DescribeArchetypeGraph(Entity); });
			ExpectNoException();
			TestEqual(TEXT("The entity is the one visited"), Report.NumEntitiesVisited, 1);
			TestTrue(TEXT("The entity is a source"), Report.Sources.ContainsByPredicate([Entity](const FSceneGraphArchetypeSource& Source)
			{
				return Source.Object.Get() == Entity && Source.Role == ESceneGraphArchetypeSourceRole::Entity;
			}));
			TestTrue(TEXT("Its transform component is a source under it"), Report.Sources.ContainsByPredicate([Entity](const FSceneGraphArchetypeSource& Source)
			{
				return Source.Entity.Get() == Entity && Source.Role == ESceneGraphArchetypeSourceRole::Component;
			}));
			TestFalse(TEXT("Nothing is truncated"), Report.bTruncated);
		});

		It(TEXT("Visits nothing with a zero entity cap and says so"), [this]()
		{
			UBaseEntity* Entity = CreateScratchEntity();
			ON_SCOPE_EXIT { DeleteScratchEntity(Entity); };
			ExpectNoException();
			if (!Entity)
			{
				return;
			}
			FSceneGraphArchetypeReport Report;
			RaisedErrors->CaptureErrorsIn([this, &Report, Entity]() { Report = Subsystem->DescribeArchetypeGraph(Entity, /*MaxEntities=*/ 0); });
			ExpectNoException();
			TestEqual(TEXT("No entity is visited"), Report.NumEntitiesVisited, 0);
			TestTrue(TEXT("No source is added"), Report.Sources.IsEmpty());
			TestTrue(TEXT("The omission is reported"), Report.bTruncated);
		});

		It(TEXT("Refuses an entity that is neither placed nor a prefab's contents"), [this]()
		{
			UBaseEntity* DefaultEntity = Cast<UBaseEntity>(verse::entity::StaticClass()->GetDefaultObject());
			ExpectRaise(TEXT("neither placed"), [this, DefaultEntity]() { Subsystem->DescribeArchetypeGraph(DefaultEntity); });
		});
	});

	Describe(TEXT("Inspection helpers"), [this]()
	{
		It(TEXT("Resolves inherited field access and tells a local access edit from a whole-object replacement"), [this]()
		{
			// The fixture's class default object supplies the inherited public access; every edit is on a transient instance.
			USceneGraphEditorSubsystemTestSubobject* Object = NewObject<USceneGraphEditorSubsystemTestSubobject>();
			FOverridableManager& Manager = FOverridableManager::Get();
			Manager.Enable(Object);
			FOverriddenPropertySet* Set = Manager.GetOverriddenProperties(Object);
			if (!TestNotNull(TEXT("The fixture has override tracking"), Set))
			{
				return;
			}
			Set->SetWasAdded(false);
			FSceneGraphVerseAccess StoredAccess;
			FSceneGraphFieldAccessInfo Access;
			bool bDeclaredHere = true;
			UE::SceneGraphScripting::DescribeFieldAccess(Object, StoredAccess, bDeclaredHere, Access);
			TestFalse(TEXT("The field presence is inherited"), bDeclaredHere);
			TestTrue(TEXT("Inherited field access resolves"), Access.bResolved);
			TestFalse(TEXT("Inherited public access is not a local edit"), Access.bHasInvalidLocalAccessOverride);
			TestEqual(TEXT("The effective access is the inherited one"), Access.EffectiveReadAccess.Level, FString(TEXT("public")));
			TestEqual(TEXT("The declaration is the archetype"), Access.DeclaringObjectPath, Object->GetArchetype()->GetPathName());

			UE::AccessSpecifier::SetOwningFieldAccessSpecifier(Object, FVerseAccessSpecifier(EVerseAccessLevel::Private));
			UE::SceneGraphScripting::DescribeFieldAccess(Object, StoredAccess, bDeclaredHere, Access);
			TestTrue(TEXT("A changed inherited access value is diagnosed"), Access.bHasInvalidLocalAccessOverride);
			TestEqual(TEXT("The ignored local access leaves the effective access"), Access.EffectiveReadAccess.Level, FString(TEXT("public")));

			UE::AccessSpecifier::SetOwningFieldAccessSpecifier(Object, FVerseAccessSpecifier(EVerseAccessLevel::Public));
			Set->GetRootOverriddenPropertyNode().SetOperation(EOverriddenPropertyOperation::Replace);
			UE::SceneGraphScripting::DescribeFieldAccess(Object, StoredAccess, bDeclaredHere, Access);
			TestFalse(TEXT("A whole-object replacement alone is not an access edit"), Access.bHasInvalidLocalAccessOverride);

			TArray<FSceneGraphPropertyValue> Properties;
			UE::SceneGraphScripting::DescribeProperties(Object, UObject::StaticClass(), Properties);
			const FSceneGraphPropertyValue* Value = Properties.FindByPredicate([](const FSceneGraphPropertyValue& Entry) { return Entry.RawName == TEXT("TestValue"); });
			if (TestNotNull(TEXT("The fixture property is inspectable"), Value))
			{
				TestTrue(TEXT("A whole-object Replace overrides a property without a child entry"), Value->bOverrideStateKnown && Value->bOverridden);
				TestEqual(TEXT("The effective operation is kept"), Value->OverrideOperation, FString(TEXT("Replace")));
			}
			TestEqual(TEXT("The root replacement is inspectable"), UE::SceneGraphScripting::GetRootOverrideOperation(Object), FString(TEXT("Replace")));

			Manager.Disable(Object);
			Properties.Reset();
			UE::SceneGraphScripting::DescribeProperties(Object, UObject::StaticClass(), Properties);
			TestTrue(TEXT("Untracked is explicit, not a known false override"),
				!Properties.IsEmpty() && !Properties[0].bOverrideStateKnown && Properties[0].OverrideOperation == TEXT("NotTracked"));
		});

		It(TEXT("Walks a transient entity tree with handles, transforms and nested subobjects"), [this]()
		{
			verse::entity* Root = NewObject<verse::entity>();
			verse::entity* Child = NewObject<verse::entity>(Root);
			if (!TestTrue(TEXT("The child is attached"), Root->AddEntitiesNative({ Child })))
			{
				return;
			}
			verse::transform_component* Transform = NewObject<verse::transform_component>(Child);
			if (!TestTrue(TEXT("The transform is attached"), Child->AddComponentsNative({ Transform })))
			{
				return;
			}
			UObject* Wrapper = NewObject<USceneGraphEditorSubsystemTestSubobject>(Transform);
			UObject* NestedWrapper = NewObject<USceneGraphEditorSubsystemTestSubobject>(Wrapper);

			UE::SceneGraphScripting::FWalkOptions Options;
			Options.bDescendIntoNestedInstances = true;
			Options.bIncludeProperties = true;
			Options.bIncludeSubobjects = true;
			TArray<FSceneGraphEntityDescription> Entities;
			UE::SceneGraphScripting::FWalkCounters Counters;
			UE::SceneGraphScripting::WalkEntityTree(Root, nullptr, {}, Root->GetPackage(), Options, Entities, Counters);
			if (!TestEqual(TEXT("The tree is the root and the child"), Entities.Num(), 2))
			{
				return;
			}
			TestSamePtr(TEXT("The entity handle is the child"), Entities[1].Entity.Entity.Get(), static_cast<UBaseEntity*>(Child));
			TestSamePtr(TEXT("The parent is kept"), Entities[1].ParentEntity.Get(), static_cast<UBaseEntity*>(Root));
			TestFalse(TEXT("The root has no transform component"), Entities[0].bHasTransformComponent);
			TestTrue(TEXT("The child has its transform component"), Entities[1].bHasTransformComponent);
			TestTrue(TEXT("The local transform is read"), Entities[1].bHasLocalTransform);
			if (!TestEqual(TEXT("The component is described"), Entities[1].Components.Num(), 1))
			{
				return;
			}
			TestSamePtr(TEXT("The component handle is the transform"), Entities[1].Components[0].Component.Component.Get(), static_cast<UBaseComponent*>(Transform));
			TestTrue(TEXT("Nested subobjects carry their identity and outer"), Entities[1].Components[0].Subobjects.ContainsByPredicate(
				[Wrapper, NestedWrapper](const FSceneGraphSubobjectInfo& Info) { return Info.ObjectPath == NestedWrapper->GetPathName() && Info.OuterPath == Wrapper->GetPathName(); }));
			FSceneGraphArchetypeReport Chain;
			RaisedErrors->CaptureErrorsIn([this, &Chain, Transform]() { Chain = Subsystem->DescribeArchetypeChain(Transform); });
			ExpectNoException();
			TestEqual(TEXT("A described component feeds the chain tool"), Chain.Sources.Num(), 1);

			Entities.Reset();
			Counters = {};
			Options.MaxDepth = 0;
			UE::SceneGraphScripting::WalkEntityTree(Root, nullptr, {}, Root->GetPackage(), Options, Entities, Counters);
			TestTrue(TEXT("A depth limit is marked on the entity, not as truncation"),
				Entities.Num() == 1 && Entities[0].ChildrenOmitted == ESceneGraphChildrenOmission::MaxDepth && !Counters.bTruncated);

			Entities.Reset();
			Counters = {};
			Options.MaxDepth = -1;
			Options.MaxEntities = 0;
			UE::SceneGraphScripting::WalkEntityTree(Root, nullptr, {}, Root->GetPackage(), Options, Entities, Counters);
			TestTrue(TEXT("A zero entity budget returns nothing and says so"), Entities.IsEmpty() && Counters.bTruncated);

			UE::SceneGraphScripting::FLevelRoot Selected;
			TestTrue(TEXT("An attached descendant belongs to its root"), UE::SceneGraphScripting::ResolveEditorSubtree({ { nullptr, Root } }, Child, Selected));
			TestFalse(TEXT("A detached entity is outside every root"), UE::SceneGraphScripting::ResolveEditorSubtree({}, Root, Selected));
			TestFalse(TEXT("A class default object is not an editor root"),
				UE::SceneGraphScripting::ResolveEditorSubtree({ { nullptr, Root } }, verse::entity::StaticClass()->GetDefaultObject<verse::entity>(), Selected));
		});

		It(TEXT("Counts placements under a selected root but not a prefab's own default object"), [this]()
		{
			UEntityPrefab* Prefab = nullptr;
			CreateScratchPrefab(Prefab);
			ON_SCOPE_EXIT { DeleteScratchPrefab(Prefab); };
			UClass* FixtureClass = Prefab ? Prefab->GeneratedClass.Get() : nullptr;
			// A plain null test rather than TestNotNull, so the static analyzer can see the dereferences below are safe.
			if (FixtureClass == nullptr)
			{
				AddError(TEXT("The scratch prefab has no generated class."));
				return;
			}
			verse::entity* Placement = NewObject<verse::entity>(GetTransientPackage(), FixtureClass);
			int32 Entities = 0;
			int32 Components = 0;
			int32 Instances = 0;
			TSet<const UEntityPrefab*> DistinctPrefabs;
			TArray<ESceneGraphCoverageGap> Gaps;
			UE::SceneGraphScripting::CountSubtree(Placement, Entities, Components, Instances, &DistinctPrefabs, Gaps);
			TestTrue(TEXT("A selected leaf placement is one instance of one prefab"), Instances == 1 && DistinctPrefabs.Num() == 1);

			verse::entity* NestedPlacement = NewObject<verse::entity>(Placement, FixtureClass);
			verse::entity* Interior = NewObject<verse::entity>(NestedPlacement);
			if (!TestTrue(TEXT("The nested placement is attached"), Placement->AddEntitiesNative({ NestedPlacement }) && NestedPlacement->AddEntitiesNative({ Interior })))
			{
				return;
			}
			Entities = Components = Instances = 0;
			DistinctPrefabs.Reset();
			UE::SceneGraphScripting::CountSubtree(Placement, Entities, Components, Instances, &DistinctPrefabs, Gaps);
			TestEqual(TEXT("The selected root and the nested placement both count"), Instances, 2);
			TestEqual(TEXT("One prefab is instanced"), DistinctPrefabs.Num(), 1);
			Entities = Components = Instances = 0;
			UE::SceneGraphScripting::CountSubtree(FixtureClass->GetDefaultObject<verse::entity>(), Entities, Components, Instances, nullptr, Gaps);
			TestEqual(TEXT("A prefab's own default object is not a placement"), Instances, 0);

			UE::SceneGraphScripting::FWalkOptions Options;
			Options.bWorld = true;
			TArray<FSceneGraphEntityDescription> Described;
			UE::SceneGraphScripting::FWalkCounters Counters;
			UE::SceneGraphScripting::WalkEntityTree(Placement, nullptr, {}, Placement->GetPackage(), Options, Described, Counters);
			TestTrue(TEXT("Nested contents are left out and marked on the nested root"),
				Described.Num() == 2 && Described[1].ChildrenOmitted == ESceneGraphChildrenOmission::NestedPrefabInstance);
			TestEqual(TEXT("The selected root counts as a placement too"), Counters.NumPrefabInstanceRoots, 2);
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
