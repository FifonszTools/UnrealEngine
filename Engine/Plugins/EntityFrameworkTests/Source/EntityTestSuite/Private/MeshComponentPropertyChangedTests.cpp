// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshComponentPropertyChangedTests.h"

#include "EntityTestSuite.test_property_changed_mesh_component.gen.ipp"
#include "Misc/AutomationTest.h"

namespace verse
{
TEST_PROPERTY_CHANGED_MESH_COMPONENT_IMPL()
}

#if WITH_AUTOMATION_WORKER && WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Assets/AssetTypes.h"
#include "AutoRTFM.h"
#include "CoreGlobals.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityMassHelper.h"
#include "EntityTestUtils.h"
#include "ExecutionManager.h"
#include "Mass/EntityView.h"
#include "Materials/Material.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "MeshEntityComponent.h"
#include "MeshEntityComponentImpl.h"
#include "MeshEntityComponentPhysicsImpl.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedCVar.h"
#include "SceneGraphMass/SceneGraphTestFixtures.h"
#include "SceneGraphMassCVarNames.h"
#include "TransformEntityComponent.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"
#include "VerseVM/VVMNames.h"

namespace FMeshComponentPropertyChangedTests
{
	/** Records physics calls from mesh_component so tests can assert property dispatch without depending on Chaos internals. */
	struct FTestPhysicsImpl final : public FMeshEntityComponentPhysicsImpl
	{
		FTestPhysicsImpl(verse::mesh_component& InOwner, TArray<FString>& InLog)
			: FMeshEntityComponentPhysicsImpl(InOwner)
			, Log(InLog)
		{
		}

		virtual void AddToPhysicsScene(const FTransform& InTransform) override
		{
			Log.Add(TEXT("Add"));
		}

		virtual void RemoveFromPhysicsScene() override
		{
			Log.Add(TEXT("Remove"));
		}

		virtual void SetTransform(const FTransform& InTransform) override
		{
		}

		virtual void SetIsCollidable(const bool bInCollidable) override
		{
			Log.Add(FString::Printf(TEXT("Collidable=%d"), bInCollidable));
		}

		virtual void SetIsQueryable(const bool bInQueryable) override
		{
			Log.Add(FString::Printf(TEXT("Queryable=%d"), bInQueryable));
		}

		virtual void SetCanAffectNavigation(const bool bInCanAffectNavigation) override
		{
			Log.Add(FString::Printf(TEXT("Navigation=%d"), bInCanAffectNavigation));
		}

		virtual IPhysicsBodyInstanceOwner* ResolvePhysicsBodyInstanceOwner(Chaos::FConstPhysicsObjectHandle PhysicsObject) override
		{
			return nullptr;
		}

	private:
		TArray<FString>& Log;
	};

	/** Exposes protected mesh_component members so tests can simulate direct property writes and invoke OnPropertyChangedFromVerse. */
	struct FMeshComponentPropertyAccess : public verse::mesh_component
	{
		static void CallOnPropertyChangedFromVerse(verse::mesh_component& InComponent, const char* const InPropertyName)
		{
			(InComponent.*(&FMeshComponentPropertyAccess::OnPropertyChangedFromVerse))(verse::string(InPropertyName));
		}

		static void SetCastShadowDirect(verse::mesh_component& InComponent, const bool bInCastShadow)
		{
			(InComponent.*(&FMeshComponentPropertyAccess::CastShadow)).Set(bInCastShadow, &InComponent);
		}

		static void SetDetailModeDirect(verse::mesh_component& InComponent, const Edetail_mode InDetailMode)
		{
			(InComponent.*(&FMeshComponentPropertyAccess::DetailMode)).Set(InDetailMode, &InComponent);
		}

		static void SetEnabledDirect(verse::mesh_component& InComponent, const bool bInEnabled)
		{
			(InComponent.*(&FMeshComponentPropertyAccess::Enabled)).Set(bInEnabled, &InComponent);
		}

		static void SetCollidableDirect(verse::mesh_component& InComponent, const bool bInCollidable)
		{
			(InComponent.*(&FMeshComponentPropertyAccess::CollidableInternal)).Set(bInCollidable, &InComponent);
		}

		static void SetQueryableDirect(verse::mesh_component& InComponent, const bool bInQueryable)
		{
			(InComponent.*(&FMeshComponentPropertyAccess::QueryableInternal)).Set(bInQueryable, &InComponent);
		}

		static void SetCanAffectNavigationDirect(verse::mesh_component& InComponent, const bool bInCanAffectNavigation)
		{
			(InComponent.*(&FMeshComponentPropertyAccess::CanAffectNavigationInternal)).Set(bInCanAffectNavigation, &InComponent);
		}

		static void SetCustomPrimitiveDataDefaultsDirect(verse::mesh_component& InComponent, const TArray<double>& InDefaults)
		{
			(InComponent.*(&FMeshComponentPropertyAccess::CustomPrimitiveDataDefaultsInternal)).Set(InDefaults, &InComponent);
		}

		static bool IsOverlapConnectorConnected(const verse::mesh_component& InComponent)
		{
			return (InComponent.*(&FMeshComponentPropertyAccess::OverlapUpdateConnector)).IsConnected();
		}

		static FMeshEntityComponentEvent& GetEnabledChangedEvent(verse::mesh_component& InComponent)
		{
			return InComponent.*(&FMeshComponentPropertyAccess::OnEnabledChangedEvent);
		}
	};

	/** Reaches protected IPrimitiveComponent::IsRenderStateDirty on FMeshEntityComponentImpl. */
	struct FMeshRenderImplAccess : public FMeshEntityComponentImpl
	{
		static bool IsDirty(const FMeshEntityComponentImpl& InImpl)
		{
			return (InImpl.*(&FMeshRenderImplAccess::IsRenderStateDirty))();
		}
	};

	/** The runtime custom primitive data store as doubles, for comparing with expected values. */
	static TArray<double> GetRuntimeCustomPrimitiveData(const verse::mesh_component& InComponent)
	{
		TArray<double> Values;
		for (const float Value : InComponent.GetCustomPrimitiveData().Data)
		{
			Values.Add(Value);
		}
		return Values;
	}

	/** Checks two custom primitive data arrays are equal, naming both on failure. */
	static void TestValues(FAutomationTestBase& InTest, const TCHAR* InWhat, const TArray<double>& InActual, const TArray<double>& InExpected)
	{
		if (InActual != InExpected)
		{
			auto Join = [](const TArray<double>& InValues)
			{
				return FString::JoinBy(InValues, TEXT(", "), [](const double InValue) { return FString::SanitizeFloat(InValue); });
			};
			InTest.AddError(FString::Printf(TEXT("%s: expected {%s}, got {%s}"), InWhat, *Join(InExpected), *Join(InActual)));
		}
	}

	static constexpr int32 CpdScalarParameterIndex = 5;
	static constexpr int32 CpdVectorParameterIndex = 8;

	/** A transient material with a scalar and a vector parameter bound to custom primitive data, and an unbound scalar parameter. */
	static UMaterial* BuildCustomPrimitiveDataParameterMaterial()
	{
		UMaterial* Material = NewObject<UMaterial>(
			GetTransientPackage(),
			MakeUniqueObjectName(GetTransientPackage(), UMaterial::StaticClass(), TEXT("MeshCpdParameterTestMaterial")),
			RF_Transient);

		UMaterialExpressionScalarParameter* BoundScalar = NewObject<UMaterialExpressionScalarParameter>(Material);
		BoundScalar->ParameterName = TEXT("CpdScalar");
		BoundScalar->bUseCustomPrimitiveData = true;
		BoundScalar->PrimitiveDataIndex = CpdScalarParameterIndex;

		UMaterialExpressionVectorParameter* BoundVector = NewObject<UMaterialExpressionVectorParameter>(Material);
		BoundVector->ParameterName = TEXT("CpdVector");
		BoundVector->bUseCustomPrimitiveData = true;
		BoundVector->PrimitiveDataIndex = CpdVectorParameterIndex;

		UMaterialExpressionScalarParameter* UnboundScalar = NewObject<UMaterialExpressionScalarParameter>(Material);
		UnboundScalar->ParameterName = TEXT("NotCpdScalar");

		UMaterialEditorOnlyData* EditorOnly = Material->GetEditorOnlyData();
		EditorOnly->ExpressionCollection.Expressions.Add(BoundScalar);
		EditorOnly->ExpressionCollection.Expressions.Add(BoundVector);
		EditorOnly->ExpressionCollection.Expressions.Add(UnboundScalar);
		EditorOnly->BaseColor.Connect(0, BoundVector);
		EditorOnly->Roughness.Connect(0, BoundScalar);
		EditorOnly->Metallic.Connect(0, UnboundScalar);

		Material->PostEditChange();
		return Material;
	}

#if UE_AUTORTFM_ENABLED
	static bool CanRunTransactions()
	{
		bool bIsTransactional = false;
		AutoRTFM::Transact([&bIsTransactional]()
		{
			bIsTransactional = AutoRTFM::IsTransactional();
		});
		return bIsTransactional;
	}
#endif // UE_AUTORTFM_ENABLED

	BEGIN_DEFINE_SPEC(
		FMeshComponentPropertyChangedSpec
		, "SceneGraph.MeshComponent.PropertyChangedFromVerse"
		, EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
		TUniquePtr<FEntityTestHelpers::FEntityTestContext> TestContext;
		TUniquePtr<FScopedCVar<int32>> WorldDetailModeCVar;
		TUniquePtr<FScopedCVar<bool>> MassRenderingCVar;
		TUniquePtr<FScopedCVar<bool>> OverlapSubscriptionGatingCVar;
		UWorld* World = nullptr;
		verse::entity* Entity = nullptr;
		verse::mesh_component* MeshComponent = nullptr;
		FName RegisteredPhysicsFactoryClassName;
		TArray<FString> PhysicsLog;

		bool MakeEntityInScene(UClass* const InComponentClass = nullptr)
		{
			UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, SceneGraphTestFixtures::CubeMeshAssetPath);
			if (!TestNotNull(TEXT("Engine cube loads"), Cube))
			{
				return false;
			}

			Entity = NewObject<verse::entity>(World, NAME_None, RF_Transient);
			verse::transform_component* TransformComponent = NewObject<verse::transform_component>(Entity, NAME_None, RF_Transient);
			UClass* ComponentClass = InComponentClass != nullptr ? InComponentClass : verse::mesh_component::StaticClass();
			MeshComponent = NewObject<verse::mesh_component>(Entity, ComponentClass, NAME_None, RF_Transient);

			verse::mesh* MeshAsset = NewObject<verse::mesh>(MeshComponent, NAME_None, RF_Transient);
			MeshAsset->SetAssetPath(Cube->GetPathName());
			MeshComponent->Mesh.Init(MeshAsset, MeshComponent);

			TArray<TNotNull<verse::component*>, TInlineAllocator<2>> Components;
			Components.Add(TransformComponent);
			Components.Add(MeshComponent);
			Entity->AddComponentsNative(Components);

			FEntityAutomationAccess::NotifyInitialize(Entity, World);
			FEntityAutomationAccess::NotifyAddedToScene(Entity, World);
			TickWorld(1);
			return true;
		}

		void TickWorld(const int32 InNumFrames)
		{
			for (int32 Frame = 0; Frame < InNumFrames; ++Frame)
			{
				++GFrameCounter;
				World->Tick(LEVELTICK_All, 0.016f);
				FExecutionManager::Get().Execute();
				World->SendAllEndOfFrameUpdates();
			}
		}

		void RegisterTestPhysicsForStaticMeshes()
		{
			const FName AssetClassName = UStaticMesh::StaticClass()->GetFName();
			verse::mesh_component::RegisterDefaultPhysicsImplementation(
				AssetClassName
				, [this](verse::mesh_component& InOwner) -> TUniquePtr<FMeshEntityComponentPhysicsImpl>
				{
					return MakeUnique<FTestPhysicsImpl>(InOwner, PhysicsLog);
				});
			RegisteredPhysicsFactoryClassName = AssetClassName;
		}

		FMeshEntityComponentImpl* GetRenderImpl() const
		{
			return MeshComponent != nullptr ? MeshComponent->GetImplementationAs<FMeshEntityComponentImpl>() : nullptr;
		}

		bool IsImplInWorld() const
		{
			const FMeshEntityComponentImpl* Impl = GetRenderImpl();
			return Impl != nullptr && Impl->IsAddedToWorld();
		}
	END_DEFINE_SPEC(FMeshComponentPropertyChangedSpec)

	void FMeshComponentPropertyChangedSpec::Define()
	{
		BeforeEach([this]()
		{
			MassRenderingCVar = MakeUnique<FScopedCVar<bool>>(UE::SceneGraphConfig::MassRenderingEnabledCVarName, false);
			TestContext = MakeUnique<FEntityTestHelpers::FEntityTestContext>(EWorldType::Game);
			World = TestContext->TestWorld;
			UE::SceneGraphUtil::SetIsTestingRuntimeFlow(true);
			PhysicsLog.Reset();
		});

		AfterEach([this]()
		{
			if (!RegisteredPhysicsFactoryClassName.IsNone())
			{
				verse::mesh_component::UnregisterDefaultPhysicsImplementation(RegisteredPhysicsFactoryClassName);
				RegisteredPhysicsFactoryClassName = NAME_None;
			}
			if (Entity != nullptr)
			{
				FEntityTestHelpers::RemoveTedsEntityData(Entity);
				FEntityAutomationAccess::Shutdown(Entity, World);
			}
			Entity = nullptr;
			MeshComponent = nullptr;
			OverlapSubscriptionGatingCVar.Reset();
			WorldDetailModeCVar.Reset();
			UE::SceneGraphUtil::SetIsTestingRuntimeFlow(false);
			World = nullptr;
			TestContext.Reset();
			MassRenderingCVar.Reset();
		});

		Describe("StaticImpl", [this]()
		{
			It("MarksRenderStateDirtyForNativeVisualProperty", [this]()
			{
				if (!MakeEntityInScene())
				{
					return;
				}
				FMeshEntityComponentImpl* Impl = GetRenderImpl();
				ENTITY_TEST_NOT_NULL(TEXT("Static render impl exists"), Impl);
				ENTITY_TEST_FALSE(TEXT("Render state starts clean after initial tick"), FMeshRenderImplAccess::IsDirty(*Impl));

				FMeshComponentPropertyAccess::SetCastShadowDirect(*MeshComponent, false);
				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "CastShadow");
				ENTITY_TEST_TRUE(TEXT("Native visual property marks render state dirty"), FMeshRenderImplAccess::IsDirty(*Impl));
			});

			It("DoesNotMarkRenderStateDirtyForSubclassNonObjectVar", [this]()
			{
				if (!MakeEntityInScene(verse::test_property_changed_mesh_component::StaticClass()))
				{
					return;
				}
				FMeshEntityComponentImpl* Impl = GetRenderImpl();
				ENTITY_TEST_NOT_NULL(TEXT("Static render impl exists"), Impl);
				ENTITY_TEST_FALSE(TEXT("Render state starts clean after initial tick"), FMeshRenderImplAccess::IsDirty(*Impl));

				const FProperty* CustomProp = MeshComponent->GetClass()->FindPropertyByName(
					Verse::Names::VersePropToUEFName(TEXT("CustomFlag")));
				ENTITY_TEST_NOT_NULL(TEXT("Subclass property resolves"), CustomProp);
				ENTITY_TEST_TRUE(
					TEXT("Subclass property is owned by the subclass")
					, CustomProp->GetOwnerStruct() == verse::test_property_changed_mesh_component::StaticClass());

				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "CustomFlag");
				ENTITY_TEST_FALSE(TEXT("Unrelated Verse subclass var does not mark render state dirty"), FMeshRenderImplAccess::IsDirty(*Impl));
			});

			It("AppliesMaterialSlotObjectPropertyViaSetParameterFromProperty", [this]()
			{
				if (!MakeEntityInScene(verse::test_property_changed_mesh_component::StaticClass()))
				{
					return;
				}

				const FObjectProperty* SlotProp = CastField<FObjectProperty>(
					MeshComponent->GetClass()->FindPropertyByName(Verse::Names::VersePropToUEFName(TEXT("WorldGridMaterial"))));
				ENTITY_TEST_NOT_NULL(TEXT("Subclass material slot property resolves"), SlotProp);
				ENTITY_TEST_TRUE(
					TEXT("Material slot property is owned by the subclass")
					, SlotProp->GetOwnerStruct() == verse::test_property_changed_mesh_component::StaticClass());

				verse::material* NewMaterial = NewObject<verse::material>(MeshComponent, NAME_None, RF_Transient);
				NewMaterial->SetAssetPath(TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
				SlotProp->SetObjectPropertyValue_InContainer(MeshComponent, NewMaterial);

				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "WorldGridMaterial");
				ENTITY_TEST_TRUE(
					TEXT("Material slot property notification applies material to slot 0 on Static impl")
					, MeshComponent->GetMaterial(0) == NewMaterial);
			});

			It("DoesNotMarkRenderStateDirtyForExcludedNativeMembers", [this]()
			{
				if (!MakeEntityInScene())
				{
					return;
				}
				FMeshEntityComponentImpl* Impl = GetRenderImpl();
				ENTITY_TEST_NOT_NULL(TEXT("Static render impl exists"), Impl);
				ENTITY_TEST_FALSE(TEXT("Render state starts clean after initial tick"), FMeshRenderImplAccess::IsDirty(*Impl));

				static constexpr const char* ExcludedNames[] =
				{
					"Mesh",
					"bWantsImplementation",
					"CachedLocalBounds",
					"EntityEnteredEvent",
					"EntityExitedEvent",
					"CollisionEnteredEvent",
					"CollisionEvent",
					"CollisionExitedEvent",
				};

				for (const char* const Name : ExcludedNames)
				{
					const FProperty* Property = MeshComponent->GetClass()->FindPropertyByName(
						Verse::Names::VersePropToUEFName(FString(Name)));
					TestNotNull(FString::Printf(TEXT("Excluded native member '%hs' resolves"), Name), Property);
					if (Property != nullptr)
					{
						TestTrue(
							FString::Printf(TEXT("Excluded native member '%hs' is owned by mesh_component"), Name)
							, Property->GetOwnerStruct() == verse::mesh_component::StaticClass());
					}
					FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, Name);
					TestFalse(
						FString::Printf(TEXT("Excluded native member '%hs' does not mark render state dirty"), Name)
						, FMeshRenderImplAccess::IsDirty(*Impl));
				}
			});
		});

		Describe("NativeNonVisualDispatch", [this]()
		{
			It("DispatchesDetailModeToRefreshWorldPresence", [this]()
			{
				WorldDetailModeCVar = MakeUnique<FScopedCVar<int32>>(TEXT("r.DetailMode"), 0);
				if (!MakeEntityInScene())
				{
					return;
				}
				ENTITY_TEST_TRUE(TEXT("Impl starts in the world at Low detail mode"), IsImplInWorld());

				FMeshComponentPropertyAccess::SetDetailModeDirect(*MeshComponent, Edetail_mode::Epic);
				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "DetailMode");
				ENTITY_TEST_FALSE(TEXT("Epic detail mode culls the impl from the world"), IsImplInWorld());

				FMeshComponentPropertyAccess::SetDetailModeDirect(*MeshComponent, Edetail_mode::Low);
				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "DetailMode");
				ENTITY_TEST_TRUE(TEXT("Low detail mode restores the impl to the world"), IsImplInWorld());
			});

			It("DispatchesEnabledToOnEnableChanged", [this]()
			{
				RegisterTestPhysicsForStaticMeshes();
				if (!MakeEntityInScene())
				{
					return;
				}
				PhysicsLog.Reset();

				int32 EnabledChangedCount = 0;
				const FDelegateHandle Handle = FMeshComponentPropertyAccess::GetEnabledChangedEvent(*MeshComponent).AddLambda(
					[&EnabledChangedCount](verse::mesh_component&)
					{
						++EnabledChangedCount;
					});
				ON_SCOPE_EXIT
				{
					FMeshComponentPropertyAccess::GetEnabledChangedEvent(*MeshComponent).Remove(Handle);
				};

				FMeshComponentPropertyAccess::SetEnabledDirect(*MeshComponent, false);
				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "Enabled");
				ENTITY_TEST_FALSE(TEXT("Disabling via OnPropertyChangedFromVerse removes impl from world"), IsImplInWorld());
				ENTITY_TEST_TRUE(TEXT("Disabling removes from physics scene"), PhysicsLog.Contains(TEXT("Remove")));
				ENTITY_TEST_EQUAL(TEXT("OnEnabledChangedEvent fired once"), EnabledChangedCount, 1);

				PhysicsLog.Reset();
				FMeshComponentPropertyAccess::SetEnabledDirect(*MeshComponent, true);
				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "Enabled");
				ENTITY_TEST_TRUE(TEXT("Enabling via OnPropertyChangedFromVerse restores impl to world"), IsImplInWorld());
				ENTITY_TEST_TRUE(TEXT("Enabling adds to physics scene"), PhysicsLog.Contains(TEXT("Add")));
				ENTITY_TEST_EQUAL(TEXT("OnEnabledChangedEvent fired twice"), EnabledChangedCount, 2);
			});

			It("DispatchesPhysicsAndNavigationProperties", [this]()
			{
				RegisterTestPhysicsForStaticMeshes();
				if (!MakeEntityInScene())
				{
					return;
				}
				PhysicsLog.Reset();

				FMeshComponentPropertyAccess::SetCollidableDirect(*MeshComponent, false);
				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "CollidableInternal");
				ENTITY_TEST_TRUE(TEXT("CollidableInternal dispatches to PhysicsImpl"), PhysicsLog.Contains(TEXT("Collidable=0")));

				FMeshComponentPropertyAccess::SetQueryableDirect(*MeshComponent, false);
				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "QueryableInternal");
				ENTITY_TEST_TRUE(TEXT("QueryableInternal dispatches to PhysicsImpl"), PhysicsLog.Contains(TEXT("Queryable=0")));

#if WITH_SERVER_CODE
				FMeshComponentPropertyAccess::SetCanAffectNavigationDirect(*MeshComponent, false);
				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "CanAffectNavigationInternal");
				ENTITY_TEST_TRUE(TEXT("CanAffectNavigationInternal dispatches to PhysicsImpl on server"), PhysicsLog.Contains(TEXT("Navigation=0")));
#endif // WITH_SERVER_CODE
			});
		});

		Describe("CustomPrimitiveData", [this]()
		{
			It("ClampsRuntimeRangeWrites", [this]()
			{
				if (!MakeEntityInScene())
				{
					return;
				}
				ENTITY_TEST_TRUE(TEXT("Runtime store starts empty without defaults"), MeshComponent->GetCustomPrimitiveData().Data.IsEmpty());

				MeshComponent->SetCustomPrimitiveData(2, { 1.0, 2.0 });
				TestValues(*this, TEXT("A write past the end zero fills the gap"), GetRuntimeCustomPrimitiveData(*MeshComponent), { 0.0, 0.0, 1.0, 2.0 });

				MeshComponent->SetCustomPrimitiveData(-1, { 5.0 });
				MeshComponent->SetCustomPrimitiveData(FCustomPrimitiveData::NumCustomPrimitiveDataFloats, { 5.0 });
				MeshComponent->SetCustomPrimitiveData(0, {});
				TestValues(*this, TEXT("Out of range start indices and empty values write nothing"), GetRuntimeCustomPrimitiveData(*MeshComponent), { 0.0, 0.0, 1.0, 2.0 });

				MeshComponent->SetCustomPrimitiveData(FCustomPrimitiveData::NumCustomPrimitiveDataFloats - 2, { 7.0, 8.0, 9.0 });
				const TArray<double> Runtime = GetRuntimeCustomPrimitiveData(*MeshComponent);
				ENTITY_TEST_EQUAL(TEXT("Values past the last index are dropped"), Runtime.Num(), FCustomPrimitiveData::NumCustomPrimitiveDataFloats);
				TestEqual(TEXT("The values that fit are written"), Runtime.Last(1), 7.0);
				TestEqual(TEXT("The values that fit are written"), Runtime.Last(), 8.0);
				TestTrue(TEXT("Runtime writes leave the defaults alone"), MeshComponent->GetCustomPrimitiveDataDefaults().IsEmpty());
			});

			It("DefaultsSeedAndResetTheRuntimeStore", [this]()
			{
				if (!MakeEntityInScene())
				{
					return;
				}
				FMeshEntityComponentImpl* Impl = GetRenderImpl();
				ENTITY_TEST_NOT_NULL(TEXT("Static render impl exists"), Impl);

				MeshComponent->SetDefaultCustomPrimitiveData(1, { 3.0 });
				TestValues(*this, TEXT("A default range write zero fills the gap"), MeshComponent->GetCustomPrimitiveDataDefaults(), { 0.0, 3.0 });
				TestValues(*this, TEXT("A defaults change resets the runtime store"), GetRuntimeCustomPrimitiveData(*MeshComponent), { 0.0, 3.0 });
				TestTrue(TEXT("A defaults change marks render state dirty"), FMeshRenderImplAccess::IsDirty(*Impl));
				TickWorld(1);

				MeshComponent->SetCustomPrimitiveData(0, { 9.0, 9.0, 9.0 });
				TestValues(*this, TEXT("A runtime write overrides the defaults"), GetRuntimeCustomPrimitiveData(*MeshComponent), { 9.0, 9.0, 9.0 });

				MeshComponent->SetDefaultCustomPrimitiveData(1, { 3.0 });
				TestValues(*this, TEXT("A default write that changes nothing keeps runtime overrides"), GetRuntimeCustomPrimitiveData(*MeshComponent), { 9.0, 9.0, 9.0 });

				MeshComponent->SetDefaultCustomPrimitiveData(0, { 4.0 });
				TestValues(*this, TEXT("A default write resets every runtime value, keeping the store's size"), GetRuntimeCustomPrimitiveData(*MeshComponent), { 4.0, 3.0, 0.0 });

				TArray<double> TooMany;
				TooMany.Init(1.0, FCustomPrimitiveData::NumCustomPrimitiveDataFloats + 4);
				MeshComponent->SetCustomPrimitiveDataDefaults(TooMany);
				ENTITY_TEST_EQUAL(TEXT("Setting the whole defaults array keeps the first 36 values"),
					MeshComponent->GetCustomPrimitiveDataDefaults().Num(), FCustomPrimitiveData::NumCustomPrimitiveDataFloats);
				ENTITY_TEST_EQUAL(TEXT("Setting the whole defaults array resets the runtime store"),
					MeshComponent->GetCustomPrimitiveData().Data.Num(), FCustomPrimitiveData::NumCustomPrimitiveDataFloats);
			});

			It("DispatchesDefaultsEditedAsAProperty", [this]()
			{
				if (!MakeEntityInScene())
				{
					return;
				}
				FMeshEntityComponentImpl* Impl = GetRenderImpl();
				ENTITY_TEST_NOT_NULL(TEXT("Static render impl exists"), Impl);
				ENTITY_TEST_FALSE(TEXT("Render state starts clean after initial tick"), FMeshRenderImplAccess::IsDirty(*Impl));

				FMeshComponentPropertyAccess::SetCustomPrimitiveDataDefaultsDirect(*MeshComponent, { 0.5, 0.25 });
				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "CustomPrimitiveDataDefaultsInternal");
				TestValues(*this, TEXT("An edited defaults property resets the runtime store"), GetRuntimeCustomPrimitiveData(*MeshComponent), { 0.5, 0.25 });
				TestTrue(TEXT("An edited defaults property marks render state dirty"), FMeshRenderImplAccess::IsDirty(*Impl));
			});

			It("SeedsTheRuntimeStoreAtInitializationKeepingReservedSlots", [this]()
			{
				Entity = NewObject<verse::entity>(World, NAME_None, RF_Transient);
				verse::transform_component* TransformComponent = NewObject<verse::transform_component>(Entity, NAME_None, RF_Transient);
				MeshComponent = NewObject<verse::mesh_component>(Entity, NAME_None, RF_Transient);
				FMeshComponentPropertyAccess::SetCustomPrimitiveDataDefaultsDirect(*MeshComponent, { 2.0 });
				// A sibling (player_primitive_data_component) reserves slots before the mesh initializes.
				MeshComponent->GetCustomPrimitiveDataForWrite()->Data.SetNumZeroed(4);

				TArray<TNotNull<verse::component*>, TInlineAllocator<2>> Components;
				Components.Add(TransformComponent);
				Components.Add(MeshComponent);
				Entity->AddComponentsNative(Components);
				FEntityAutomationAccess::NotifyInitialize(Entity, World);

				TestValues(*this, TEXT("Initialization seeds the runtime store from the defaults, keeping reserved slots"), GetRuntimeCustomPrimitiveData(*MeshComponent), { 2.0, 0.0, 0.0, 0.0 });
			});

			It("ResolvesMaterialParametersByName", [this]()
			{
				if (!MakeEntityInScene(verse::test_property_changed_mesh_component::StaticClass()))
				{
					return;
				}

				ENTITY_TEST_FALSE(TEXT("A parameter of no material has no index"), MeshComponent->GetCustomPrimitiveDataIndexForScalarParameter(verse::string("CpdScalar")).IsSet());
				MeshComponent->SetScalarParameterForCustomPrimitiveData(verse::string("CpdScalar"), 1.0);
				ENTITY_TEST_TRUE(TEXT("A by-name write without a matching parameter writes nothing"), MeshComponent->GetCustomPrimitiveData().Data.IsEmpty());

				UMaterial* CpdMaterial = BuildCustomPrimitiveDataParameterMaterial();
				const FObjectProperty* SlotProp = CastField<FObjectProperty>(
					MeshComponent->GetClass()->FindPropertyByName(Verse::Names::VersePropToUEFName(TEXT("WorldGridMaterial"))));
				ENTITY_TEST_NOT_NULL(TEXT("Subclass material slot property resolves"), SlotProp);
				verse::material* MaterialWrapper = NewObject<verse::material>(MeshComponent, NAME_None, RF_Transient);
				MaterialWrapper->SetAssetPath(CpdMaterial->GetPathName());
				SlotProp->SetObjectPropertyValue_InContainer(MeshComponent, MaterialWrapper);
				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "WorldGridMaterial");
				ENTITY_TEST_TRUE(TEXT("The CPD material resolves for slot 0"), MeshComponent->GetUEMaterial(0) == CpdMaterial);

				const TOptional<int64> ScalarIndex = MeshComponent->GetCustomPrimitiveDataIndexForScalarParameter(verse::string("CpdScalar"));
				const TOptional<int64> VectorIndex = MeshComponent->GetCustomPrimitiveDataIndexForVectorParameter(verse::string("CpdVector"));
				ENTITY_TEST_TRUE(TEXT("The bound scalar parameter has an index"), ScalarIndex.IsSet());
				ENTITY_TEST_TRUE(TEXT("The bound vector parameter has an index"), VectorIndex.IsSet());
				TestEqual(TEXT("The scalar parameter's index"), *ScalarIndex, static_cast<int64>(CpdScalarParameterIndex));
				TestEqual(TEXT("The vector parameter's index"), *VectorIndex, static_cast<int64>(CpdVectorParameterIndex));
				TestFalse(TEXT("A parameter not bound to custom primitive data has no index"),
					MeshComponent->GetCustomPrimitiveDataIndexForScalarParameter(verse::string("NotCpdScalar")).IsSet());
				TestFalse(TEXT("A scalar parameter is not found as a vector parameter"),
					MeshComponent->GetCustomPrimitiveDataIndexForVectorParameter(verse::string("CpdScalar")).IsSet());

				MeshComponent->SetScalarParameterForCustomPrimitiveData(verse::string("CpdScalar"), 0.75);
				MeshComponent->SetVectorParameterForCustomPrimitiveData(verse::string("CpdVector"), { 1.0, 2.0, 3.0, 4.0, 5.0 });
				const TArray<double> Runtime = GetRuntimeCustomPrimitiveData(*MeshComponent);
				ENTITY_TEST_EQUAL(TEXT("A vector write uses at most 4 values"), Runtime.Num(), CpdVectorParameterIndex + 4);
				TestEqual(TEXT("The scalar parameter's slot"), Runtime[CpdScalarParameterIndex], 0.75);
				TestEqual(TEXT("The vector parameter's first slot"), Runtime[CpdVectorParameterIndex], 1.0);
				TestEqual(TEXT("The vector parameter's last slot"), Runtime[CpdVectorParameterIndex + 3], 4.0);
				TestTrue(TEXT("By-name runtime writes leave the defaults alone"), MeshComponent->GetCustomPrimitiveDataDefaults().IsEmpty());

				// The Verse by-name default setters look the index up, then write the defaults.
				MeshComponent->SetDefaultCustomPrimitiveData(*ScalarIndex, { 0.5 });
				ENTITY_TEST_EQUAL(TEXT("The defaults reach the scalar parameter's slot"), MeshComponent->GetCustomPrimitiveDataDefaults().Num(), CpdScalarParameterIndex + 1);
				TestEqual(TEXT("The scalar parameter's default"), MeshComponent->GetCustomPrimitiveDataDefaults()[CpdScalarParameterIndex], 0.5);
			});

#if UE_AUTORTFM_ENABLED
			It("RollsBackWritesInAnAbortedTransaction", [this]()
			{
				if (!CanRunTransactions())
				{
					AddInfo(TEXT("AutoRTFM runtime is disabled; skipping transactional checks"));
					return;
				}
				if (!MakeEntityInScene())
				{
					return;
				}
				MeshComponent->SetDefaultCustomPrimitiveData(0, { 1.0 });
				TickWorld(1);

				const AutoRTFM::ETransactionResult AbortResult = AutoRTFM::Transact([this]()
				{
					MeshComponent->SetDefaultCustomPrimitiveData(0, { 2.0, 3.0 });
					MeshComponent->SetCustomPrimitiveData(4, { 5.0 });
					AutoRTFM::AbortTransaction();
				});
				ENTITY_TEST_EQUAL(TEXT("Transaction aborted only by explicit request"), AbortResult, AutoRTFM::ETransactionResult::AbortedByRequest);
				TestValues(*this, TEXT("An aborted transaction restores the defaults"), MeshComponent->GetCustomPrimitiveDataDefaults(), { 1.0 });
				TestValues(*this, TEXT("An aborted transaction restores the runtime store"), GetRuntimeCustomPrimitiveData(*MeshComponent), { 1.0 });
				TestFalse(TEXT("An aborted transaction delivers nothing"), FMeshRenderImplAccess::IsDirty(*GetRenderImpl()));
			});
#endif // UE_AUTORTFM_ENABLED
		});

		Describe("OverlapConnectorSimulationGuard", [this]()
		{
			It("DoesNotRegisterOverlapConnectorOutsideSimulation", [this]()
			{
				// Disable subscription gating so an unguarded SetupOverlapConnector() call connects immediately while queryable.
				OverlapSubscriptionGatingCVar = MakeUnique<FScopedCVar<bool>>(
					TEXT("mesh_component.OverlapUpdateConnector.UpdateOnOverlapSubscriptionChanged")
					, false);
				if (!MakeEntityInScene())
				{
					return;
				}
				ENTITY_TEST_TRUE(TEXT("Queryable defaults to true"), MeshComponent->IsQueryable(Eaccessor{}));
				ENTITY_TEST_FALSE(TEXT("Entity is not simulating yet"), MeshComponent->IsSimulating().IsSet());
				ENTITY_TEST_FALSE(
					TEXT("OverlapUpdateConnector starts disconnected outside simulation")
					, FMeshComponentPropertyAccess::IsOverlapConnectorConnected(*MeshComponent));

				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "QueryableInternal");
				ENTITY_TEST_FALSE(
					TEXT("OnPropertyChangedFromVerse(QueryableInternal) outside simulation leaves connector disconnected")
					, FMeshComponentPropertyAccess::IsOverlapConnectorConnected(*MeshComponent));

				MeshComponent->SetQueryable(Eaccessor{}, false);
				MeshComponent->SetQueryable(Eaccessor{}, true);
				ENTITY_TEST_FALSE(
					TEXT("SetQueryable(true) outside simulation leaves connector disconnected")
					, FMeshComponentPropertyAccess::IsOverlapConnectorConnected(*MeshComponent));

				FEntityAutomationAccess::NotifyBeginSimulation(Entity);
				ENTITY_TEST_TRUE(
					TEXT("BeginSimulation connects OverlapUpdateConnector when queryable")
					, FMeshComponentPropertyAccess::IsOverlapConnectorConnected(*MeshComponent));

				FMeshComponentPropertyAccess::SetQueryableDirect(*MeshComponent, false);
				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "QueryableInternal");
				ENTITY_TEST_FALSE(
					TEXT("Disabling QueryableInternal during simulation disconnects OverlapUpdateConnector")
					, FMeshComponentPropertyAccess::IsOverlapConnectorConnected(*MeshComponent));
			});
		});

#if UE_AUTORTFM_ENABLED
		Describe("AutoRTFM", [this]()
		{
			It("DefersDetailModeAndEnabledUntilCommitAndSkipsOnAbort", [this]()
			{
				if (!CanRunTransactions())
				{
					AddInfo(TEXT("AutoRTFM runtime is disabled; skipping transactional dispatch checks"));
					return;
				}

				WorldDetailModeCVar = MakeUnique<FScopedCVar<int32>>(TEXT("r.DetailMode"), 0);
				if (!MakeEntityInScene())
				{
					return;
				}
				ENTITY_TEST_TRUE(TEXT("Impl starts in world"), IsImplInWorld());

				const FBoolProperty* EnabledProp = CastField<FBoolProperty>(
					MeshComponent->GetClass()->FindPropertyByName(Verse::Names::VersePropToUEFName(TEXT("Enabled"))));
				const FProperty* DetailModeProp = MeshComponent->GetClass()->FindPropertyByName(
					Verse::Names::VersePropToUEFName(TEXT("DetailMode")));
				ENTITY_TEST_NOT_NULL(TEXT("Enabled property resolves as FBoolProperty"), EnabledProp);
				ENTITY_TEST_NOT_NULL(TEXT("DetailMode property resolves"), DetailModeProp);

				int32 EnabledChangedCount = 0;
				const FDelegateHandle Handle = FMeshComponentPropertyAccess::GetEnabledChangedEvent(*MeshComponent).AddLambda(
					[&EnabledChangedCount](verse::mesh_component&)
					{
						++EnabledChangedCount;
					});
				ON_SCOPE_EXIT
				{
					FMeshComponentPropertyAccess::GetEnabledChangedEvent(*MeshComponent).Remove(Handle);
				};

				const Edetail_mode EpicDetailMode = Edetail_mode::Epic;

				// Aborted transaction: neither Enabled nor DetailMode should run side effects or abort by language.
				const AutoRTFM::ETransactionResult AbortResult = AutoRTFM::Transact([this, EnabledProp, DetailModeProp, EpicDetailMode]()
				{
					EnabledProp->SetPropertyValue_InContainer(MeshComponent, false);
					FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "Enabled");
					DetailModeProp->CopySingleValue(DetailModeProp->ContainerPtrToValuePtr<void>(MeshComponent), &EpicDetailMode);
					FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "DetailMode");
					AutoRTFM::AbortTransaction();
				});
				ENTITY_TEST_EQUAL(TEXT("Transaction aborted only by explicit request"), AbortResult, AutoRTFM::ETransactionResult::AbortedByRequest);
				ENTITY_TEST_TRUE(TEXT("Aborted transaction leaves impl in world"), IsImplInWorld());
				ENTITY_TEST_EQUAL(TEXT("Aborted transaction does not broadcast OnEnabledChangedEvent"), EnabledChangedCount, 0);

				// Committed transaction for Enabled: verify deferral before commit and execution on commit.
				bool bInWorldDuringEnabledTx = false;
				int32 CountDuringEnabledTx = -1;
				const AutoRTFM::ETransactionResult EnabledCommitResult = AutoRTFM::Transact(
					[this, EnabledProp, &EnabledChangedCount, &bInWorldDuringEnabledTx, &CountDuringEnabledTx]()
					{
						EnabledProp->SetPropertyValue_InContainer(MeshComponent, false);
						FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "Enabled");
						AutoRTFM::Open([this, &EnabledChangedCount, &bInWorldDuringEnabledTx, &CountDuringEnabledTx]()
						{
							bInWorldDuringEnabledTx = IsImplInWorld();
							CountDuringEnabledTx = EnabledChangedCount;
						});
					});
				ENTITY_TEST_EQUAL(TEXT("Enabled transaction committed cleanly"), EnabledCommitResult, AutoRTFM::ETransactionResult::Committed);
				ENTITY_TEST_TRUE(TEXT("Enabled side effect stayed deferred before commit"), bInWorldDuringEnabledTx);
				ENTITY_TEST_EQUAL(TEXT("OnEnabledChangedEvent did not fire before commit"), CountDuringEnabledTx, 0);
				ENTITY_TEST_FALSE(TEXT("Committed Enabled=false removes impl from world"), IsImplInWorld());
				ENTITY_TEST_EQUAL(TEXT("Committed Enabled=false broadcasts OnEnabledChangedEvent once"), EnabledChangedCount, 1);

				// Re-enable, then commit a DetailMode transaction and verify deferral before commit.
				MeshComponent->Enable();
				ENTITY_TEST_TRUE(TEXT("Impl is back in world before DetailMode transaction"), IsImplInWorld());

				bool bInWorldDuringDetailTx = false;
				const AutoRTFM::ETransactionResult DetailCommitResult = AutoRTFM::Transact(
					[this, DetailModeProp, EpicDetailMode, &bInWorldDuringDetailTx]()
					{
						DetailModeProp->CopySingleValue(DetailModeProp->ContainerPtrToValuePtr<void>(MeshComponent), &EpicDetailMode);
						FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MeshComponent, "DetailMode");
						AutoRTFM::Open([this, &bInWorldDuringDetailTx]()
						{
							bInWorldDuringDetailTx = IsImplInWorld();
						});
					});
				ENTITY_TEST_EQUAL(TEXT("DetailMode transaction committed cleanly"), DetailCommitResult, AutoRTFM::ETransactionResult::Committed);
				ENTITY_TEST_TRUE(TEXT("DetailMode side effect stayed deferred before commit"), bInWorldDuringDetailTx);
				ENTITY_TEST_FALSE(TEXT("Committed DetailMode=Epic culls impl from world"), IsImplInWorld());
			});
		});
#endif // UE_AUTORTFM_ENABLED
	}

	/** Dedicated spec for Mass rendering so each test owns a single FSceneGraphMassTestFixture world and consistent CVar scope. */
	BEGIN_DEFINE_SPEC(
		FMeshComponentPropertyChangedMassSpec
		, "SceneGraph.MeshComponent.PropertyChangedFromVerse.MassImpl"
		, EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	END_DEFINE_SPEC(FMeshComponentPropertyChangedMassSpec)

	void FMeshComponentPropertyChangedMassSpec::Define()
	{
		It("UpdatesVisualizationFragmentForNativeVisualProperty", [this]()
		{
			using namespace SceneGraphTestFixtures;

			const FScopedCVar<bool> EnableMassRendering(UE::SceneGraphConfig::MassRenderingEnabledCVarName, true);
			FSceneGraphMassTestFixture Fixture;
			if (!Fixture.Initialize(*this))
			{
				return;
			}

			verse::entity* Child = CreateDetachedChildUnder(*this, Fixture.RootEntity);
			if (Child == nullptr)
			{
				return;
			}
			verse::mesh_component* MassMesh = NewObject<verse::mesh_component>(Child, NAME_None, RF_Transient);
			Child->AddComponentsNative({ MassMesh });
			if (!BindCubeMesh(*this, MassMesh))
			{
				return;
			}

			ENTITY_TEST_TRUE(TEXT("Adding Mass mesh child to scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
			const FMassEntityView InitialView = UE::SceneGraphAPI::Mass::GetEntityView(Child);
			ENTITY_TEST_TRUE(TEXT("Mass entity view is valid"), InitialView.IsValid());
			const FMassVisualizationMeshFragment* InitialVis = InitialView.GetConstSharedFragmentDataPtr<FMassVisualizationMeshFragment>();
			ENTITY_TEST_NOT_NULL(TEXT("Visualization fragment exists"), InitialVis);
			ENTITY_TEST_TRUE(TEXT("CastShadow starts true in Mass visualization fragment"), static_cast<bool>(InitialVis->CastShadow));

			FMeshComponentPropertyAccess::SetCastShadowDirect(*MassMesh, false);
			FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MassMesh, "CastShadow");

			const FMassEntityView UpdatedView = UE::SceneGraphAPI::Mass::GetEntityView(Child);
			const FMassVisualizationMeshFragment* UpdatedVis = UpdatedView.GetConstSharedFragmentDataPtr<FMassVisualizationMeshFragment>();
			ENTITY_TEST_NOT_NULL(TEXT("Visualization fragment still exists"), UpdatedVis);
			ENTITY_TEST_FALSE(TEXT("CastShadow updates to false in Mass visualization fragment"), static_cast<bool>(UpdatedVis->CastShadow));
		});

		It("AppliesMaterialSlotObjectPropertyViaSetParameterFromProperty", [this]()
		{
			using namespace SceneGraphTestFixtures;

			const FScopedCVar<bool> EnableMassRendering(UE::SceneGraphConfig::MassRenderingEnabledCVarName, true);
			FSceneGraphMassTestFixture Fixture;
			if (!Fixture.Initialize(*this))
			{
				return;
			}

			verse::entity* Child = CreateDetachedChildUnder(*this, Fixture.RootEntity);
			if (Child == nullptr)
			{
				return;
			}
			verse::mesh_component* MassMesh = NewObject<verse::test_property_changed_mesh_component>(Child, NAME_None, RF_Transient);
			Child->AddComponentsNative({ MassMesh });
			if (!BindCubeMesh(*this, MassMesh))
			{
				return;
			}

			ENTITY_TEST_TRUE(TEXT("Adding Mass mesh subclass child to scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));

			const FObjectProperty* SlotProp = CastField<FObjectProperty>(
				MassMesh->GetClass()->FindPropertyByName(Verse::Names::VersePropToUEFName(TEXT("WorldGridMaterial"))));
			ENTITY_TEST_NOT_NULL(TEXT("Subclass material slot property resolves"), SlotProp);
			ENTITY_TEST_TRUE(
				TEXT("Material slot property is owned by the subclass")
				, SlotProp->GetOwnerStruct() == verse::test_property_changed_mesh_component::StaticClass());

			verse::material* NewMaterial = NewObject<verse::material>(MassMesh, NAME_None, RF_Transient);
			NewMaterial->SetAssetPath(TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
			SlotProp->SetObjectPropertyValue_InContainer(MassMesh, NewMaterial);

			FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MassMesh, "WorldGridMaterial");
			ENTITY_TEST_TRUE(
				TEXT("Material slot property notification applies material to slot 0 on Mass impl")
				, MassMesh->GetMaterial(0) == NewMaterial);
		});

		It("DoesNotRebuildVisualizationFragmentForSubclassVarOrExcludedMembers", [this]()
		{
			using namespace SceneGraphTestFixtures;

			const FScopedCVar<bool> EnableMassRendering(UE::SceneGraphConfig::MassRenderingEnabledCVarName, true);
			FSceneGraphMassTestFixture Fixture;
			if (!Fixture.Initialize(*this))
			{
				return;
			}

			verse::entity* Child = CreateDetachedChildUnder(*this, Fixture.RootEntity);
			if (Child == nullptr)
			{
				return;
			}
			verse::mesh_component* MassMesh = NewObject<verse::test_property_changed_mesh_component>(Child, NAME_None, RF_Transient);
			Child->AddComponentsNative({ MassMesh });
			if (!BindCubeMesh(*this, MassMesh))
			{
				return;
			}

			ENTITY_TEST_TRUE(TEXT("Adding Mass mesh subclass child to scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));

			const FMassEntityView InitialView = UE::SceneGraphAPI::Mass::GetEntityView(Child);
			const FMassVisualizationMeshFragment* InitialVis = InitialView.GetConstSharedFragmentDataPtr<FMassVisualizationMeshFragment>();
			ENTITY_TEST_NOT_NULL(TEXT("Visualization fragment exists before silent mutation"), InitialVis);
			ENTITY_TEST_TRUE(TEXT("CastShadow starts true in Mass visualization fragment"), static_cast<bool>(InitialVis->CastShadow));

			const FProperty* CustomProp = MassMesh->GetClass()->FindPropertyByName(
				Verse::Names::VersePropToUEFName(TEXT("CustomFlag")));
			ENTITY_TEST_NOT_NULL(TEXT("Subclass CustomFlag property resolves"), CustomProp);
			ENTITY_TEST_TRUE(
				TEXT("CustomFlag is owned by the subclass")
				, CustomProp->GetOwnerStruct() == verse::test_property_changed_mesh_component::StaticClass());

			// Mutate CastShadow silently so any unintended OnVisualPropertyChanged() call would flip the fragment to false.
			FMeshComponentPropertyAccess::SetCastShadowDirect(*MassMesh, false);

			FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MassMesh, "CustomFlag");

			static constexpr const char* ExcludedNames[] =
			{
				"Mesh",
				"bWantsImplementation",
				"CachedLocalBounds",
				"EntityEnteredEvent",
			};
			for (const char* const Name : ExcludedNames)
			{
				const FProperty* ExcludedProp = MassMesh->GetClass()->FindPropertyByName(
					Verse::Names::VersePropToUEFName(FString(Name)));
				TestNotNull(FString::Printf(TEXT("Excluded native member '%hs' resolves"), Name), ExcludedProp);
				if (ExcludedProp != nullptr)
				{
					TestTrue(
						FString::Printf(TEXT("Excluded native member '%hs' is owned by mesh_component"), Name)
						, ExcludedProp->GetOwnerStruct() == verse::mesh_component::StaticClass());
				}
				FMeshComponentPropertyAccess::CallOnPropertyChangedFromVerse(*MassMesh, Name);
			}

			const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
			const FMassVisualizationMeshFragment* Vis = View.GetConstSharedFragmentDataPtr<FMassVisualizationMeshFragment>();
			ENTITY_TEST_NOT_NULL(TEXT("Visualization fragment exists"), Vis);
			ENTITY_TEST_TRUE(
				TEXT("Subclass var and excluded native members do not trigger OnVisualPropertyChanged on Mass")
				, static_cast<bool>(Vis->CastShadow));
		});
	}
}

#endif // WITH_AUTOMATION_WORKER && WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
