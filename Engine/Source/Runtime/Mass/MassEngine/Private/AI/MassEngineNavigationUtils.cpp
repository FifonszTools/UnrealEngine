// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AI/MassEngineNavigationUtils.h"

#include "AI/MassEngineNavigationFragments.h"
#include "AI/Navigation/NavAreaBase.h"
#include "AI/Navigation/NavCollisionBase.h"
#include "AI/Navigation/NavigationElement.h"
#include "AI/Navigation/NavigationRelevantData.h"
#include "AI/NavigationSystemBase.h"
#include "AI/NavigationSystemHelpers.h"
#include "Algo/BinarySearch.h"
#include "Engine/StaticMesh.h"
#include "Mass/CommandBuffer.h"
#include "Mass/Commands.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "Mass/ProcessingTypes.h"
#include "MassCoreTypes.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "PhysicsEngine/BodySetup.h"
#include "Physics/MassEnginePhysicsFragments.h"
#include "StaticMeshEngineData.h"
#include "UObject/Object.h"

namespace UE::Mass::Navigation
{
	EProcessorExecutionFlags PruneClientExecutionFlagIfNeeded(const TNotNull<const UObject*> Owner, const EProcessorExecutionFlags InFlags)
	{
		// ShouldExecute intersects this with the world's flags, and a listen server's are Client|Server:
		// clearing the bit leaves Server to match on, where testing InFlags for Client would gate out an authoritative host.
		return FNavigationSystem::ShouldAllowClientSideNavigation(Owner->GetWorld())
			? InFlags
			: (InFlags & ~EProcessorExecutionFlags::Client);
	}

	namespace Private
	{
		// A slot the group vacated, or one a producer collapsed to hide, has a zero scale and exports nothing.
		static bool IsLiveInstance(const FInstancedStaticMeshInstanceData& InstanceData)
		{
			return !InstanceData.Transform.GetScaleVector().IsZero();
		}

		// The mesh-space box of one instance: the navigation collision bounds when valid, the render bounds otherwise.
		static FBox GetInstanceNavigationBounds(const UStaticMesh& StaticMesh)
		{
			const UNavCollisionBase* NavCollision = StaticMesh.GetPartial<FStaticMeshEngineData>().GetNavCollision();
			const FBox NavBounds = NavCollision ? NavCollision->GetBounds() : FBox();
			return NavBounds.IsValid ? NavBounds : StaticMesh.GetBounds().GetBox();
		}

		// A live instance slot of a group in world space, with the box the mesh occupies there.
		struct FGroupInstance
		{
			FTransform Transform;
			FBox Box;
		};

		// The live instances of a group sorted on Box.Min.X, so an area query only visits the instances its X range can reach.
		// World space, so a query tests the generator's box as given: a group rotation would inflate the box mapped into the group's space.
		struct FGroupInstanceSnapshot
		{
			TArray<FGroupInstance> Instances;
			// The union of the instance boxes, which is the element bounds.
			FBox Bounds = FBox(ForceInit);
			// The widest box along X, which bounds how far before an area a box touching it can start.
			double MaxBoxSizeX = 0.;
		};

		// The world transforms of the instances whose boxes touch AreaBox, which is how the generator asks a per-instance element for geometry.
		// The generator asks once per tile, so the query binary-searches the sorted instances instead of testing them all.
		static void GatherGroupInstanceTransforms(const FGroupInstanceSnapshot& Snapshot, const FBox& AreaBox, TArray<FTransform>& OutInstanceTransforms)
		{
			const TConstArrayView<FGroupInstance> Instances = Snapshot.Instances;
			int32 InstanceIndex = Algo::LowerBoundBy(Instances, AreaBox.Min.X - Snapshot.MaxBoxSizeX, [](const FGroupInstance& Instance) { return Instance.Box.Min.X; });
			for (; InstanceIndex < Instances.Num() && Instances[InstanceIndex].Box.Min.X <= AreaBox.Max.X; ++InstanceIndex)
			{
				const FGroupInstance& Instance = Instances[InstanceIndex];
				if (AreaBox.Intersect(Instance.Box))
				{
					OutInstanceTransforms.Add(Instance.Transform);
				}
			}
		}

		// The obstacle or surface area the mesh's navigation collision emits, with the override area class stamped over it.
		// An override with no emitted area adds a modifier carrying only the override class.
		static bool AddMeshAreaModifiers(UNavCollisionBase* NavCollision, const FMassNavigationRelevantParameters& Parameters
			, const TSubclassOf<UNavAreaBase> OverrideAreaClass, const FTransform& ModifierTransform, const bool bPerInstance, FNavigationRelevantData& OutData)
		{
			const bool bIsObstacle = NavCollision && Parameters.ShouldExportAsObstacle(*NavCollision);
			const bool bAssetHasSurfaceArea = NavCollision && NavCollision->HasSurfaceAreaClass();
			const TSubclassOf<UNavAreaBase> AppliedAreaClass = bIsObstacle ? nullptr : OverrideAreaClass;
			if (!bIsObstacle && !bAssetHasSurfaceArea && !AppliedAreaClass)
			{
				return false;
			}

			// Marked before the collision builds its areas, so the convexes it emits come out per instance.
			// The generator places those at every instance transform, where a plain convex is baked at ModifierTransform and placed once.
			if (bPerInstance)
			{
				OutData.Modifiers.MarkAsPerInstanceModifier();
			}

			const int32 NumAreasBefore = OutData.Modifiers.GetAreas().Num();
			if (bIsObstacle || bAssetHasSurfaceArea)
			{
				NavCollision->GetNavigationModifier(OutData.Modifiers, ModifierTransform);
			}

			if (AppliedAreaClass)
			{
				TArray<FAreaNavModifier>& Areas = OutData.Modifiers.GetMutableAreas();
				if (Areas.Num() > NumAreasBefore)
				{
					for (int32 AreaIndex = NumAreasBefore; AreaIndex < Areas.Num(); ++AreaIndex)
					{
						Areas[AreaIndex].SetAreaClass(AppliedAreaClass);
					}
				}
				else
				{
					FAreaNavModifier AreaModifier;
					AreaModifier.SetAreaClass(AppliedAreaClass);
					OutData.Modifiers.Add(AreaModifier);
				}
			}
			return true;
		}

		static void AddPrimitiveModifiers(const FMassNavigationRelevantParameters& Parameters, FNavigationRelevantData& OutData)
		{
			if (Parameters.bFillCollisionUnderneathForNavData || Parameters.bRasterizeAsFilledConvexVolume)
			{
				FCompositeNavModifier CompositeNavModifier;
				CompositeNavModifier.SetFillCollisionUnderneathForNavmesh(Parameters.bFillCollisionUnderneathForNavData);
				CompositeNavModifier.SetRasterizeAsFilledConvexVolume(Parameters.bRasterizeAsFilledConvexVolume);
				OutData.Modifiers.Add(CompositeNavModifier);
			}
		}

		// True to let the element's body setup export at the element transform.
		// False when the mesh's navigation collision covered it or an obstacle wants no geometry.
		static bool ExportSingleMeshGeometry(const UNavCollisionBase* NavCollision, const FMassNavigationRelevantParameters& Parameters, const FTransform& Transform
			, FNavigableGeometryExport& OutGeometry)
		{
			if (NavCollision == nullptr)
			{
				return true;
			}
			if (Parameters.ShouldExportAsObstacle(*NavCollision))
			{
				return false;
			}
			return !NavCollision->ExportGeometry(Transform, OutGeometry);
		}

		// Exports one copy of the mesh at the identity and hands over the per-instance delegate.
		// The generator places the copy at every transform the delegate returns.
		// The body setup exports when the navigation collision is missing or has no convex geometry.
		static void ExportGroupGeometry(const UNavCollisionBase* NavCollision, UBodySetup* BodySetup, const FMassNavigationRelevantParameters& Parameters
			, const FNavDataPerInstanceTransformDelegate& PerInstanceDelegate, FNavigableGeometryExport& OutGeometry)
		{
			if (NavCollision && Parameters.ShouldExportAsObstacle(*NavCollision))
			{
				return;
			}

			if (NavCollision && NavCollision->HasConvexGeometry())
			{
				NavCollision->ExportGeometry(FTransform::Identity, OutGeometry);
			}
			else if (BodySetup)
			{
				OutGeometry.ExportRigidBodySetup(*BodySetup, FTransform::Identity);
			}
			OutGeometry.SetNavDataPerInstanceTransformDelegate(PerInstanceDelegate);
		}

#if WITH_EDITOR
		// An asynchronous build rewrites the navigation collision and body setup in place, so the delegates read neither during it.
		// The end of the build registers the element again.
		// @todo The check holds for the whole build on the game thread, which starts it, but a gather on a worker thread can race the start.
		static bool IsMeshCompiling(const TWeakObjectPtr<const UStaticMesh>& WeakStaticMesh)
		{
			const UStaticMesh* StaticMesh = WeakStaticMesh.Get();
			return StaticMesh != nullptr && StaticMesh->IsCompiling();
		}
#endif // WITH_EDITOR

		static bool HasAnyLiveInstance(const FMassRenderISMFragment& GroupInstances)
		{
			for (const FInstancedStaticMeshInstanceData& InstanceData : GroupInstances.PerInstanceSMData)
			{
				if (IsLiveInstance(InstanceData))
				{
					return true;
				}
			}
			return false;
		}

		// Empty when the mesh has no valid box, so the delegate then reports no instance.
		static TSharedRef<const FGroupInstanceSnapshot> SnapshotLiveInstances(const FBox& InstanceBounds, const FMassRenderISMFragment& GroupInstances
			, const FTransform& GroupTransform)
		{
			TSharedRef<FGroupInstanceSnapshot> Snapshot = MakeShared<FGroupInstanceSnapshot>();
			if (!InstanceBounds.IsValid)
			{
				return Snapshot;
			}
			const FMatrix GroupMatrix = GroupTransform.ToMatrixWithScale();
			Snapshot->Instances.Reserve(GroupInstances.NumLiveInstances);
			for (const FInstancedStaticMeshInstanceData& InstanceData : GroupInstances.PerInstanceSMData)
			{
				if (IsLiveInstance(InstanceData))
				{
					const FMatrix InstanceMatrix = InstanceData.Transform * GroupMatrix;
					const FBox Box = InstanceBounds.TransformBy(InstanceMatrix);
					Snapshot->Instances.Add({FTransform(InstanceMatrix), Box});
					Snapshot->Bounds += Box;
					Snapshot->MaxBoxSizeX = FMath::Max(Snapshot->MaxBoxSizeX, Box.Max.X - Box.Min.X);
				}
			}
			Snapshot->Instances.Sort([](const FGroupInstance& A, const FGroupInstance& B) { return A.Box.Min.X < B.Box.Min.X; });
			return Snapshot;
		}

		// The generator runs this when it gathers the element, which happens on a tile worker thread when the navmesh gathers asynchronously.
		// The delegate therefore owns an immutable snapshot taken at registration rather than reading the group's fragments.
		// The generator only visits the element inside its registration-time bounds.
		// A navigation signal that re-registers the element refreshes the snapshot.
		// For a move, UMassDirtyNavigationRelevantUpdateProcessor throttles that re-registration.
		static FNavDataPerInstanceTransformDelegate MakeGroupInstanceDelegate(const TSharedRef<const FGroupInstanceSnapshot>& Snapshot)
		{
			return FNavDataPerInstanceTransformDelegate::CreateLambda(
				[Snapshot](const FBox& AreaBox, TArray<FTransform>& OutInstanceTransforms)
				{
					GatherGroupInstanceTransforms(*Snapshot, AreaBox, OutInstanceTransforms);
				});
		}
	}

	bool IsNavigationRelevant(const FMassPhysicsCollisionSettingsFragment& CollisionSettingsFragment, const FMassStaticMeshFragment& MeshFragment
		, const FTransformFragment& TransformFragment, const FMassRenderISMFragment* GroupInstances)
	{
		if (TransformFragment.GetTransform().GetScale3D().IsNearlyZero())
		{
			return false;
		}

		// Mirrors the collision part of UPrimitiveComponent::IsNavigationRelevant.
		{
			if (!CollisionSettingsFragment.bCanAffectNavigation)
			{
				return false;
			}

			if (!CollisionEnabledHasQuery(CollisionSettingsFragment.CollisionType))
			{
				return false;
			}

			const FCollisionResponseContainer& ResponseToChannels = CollisionSettingsFragment.CollisionResponse;
			if (!(ResponseToChannels.GetResponse(ECC_Pawn) == ECR_Block
				|| ResponseToChannels.GetResponse(ECC_Vehicle) == ECR_Block))
			{
				return false;
			}
		}

		// An ISM group needs at least one live instance.
		// The live count is the cheap test.
		// A slot a producer collapsed to zero scale still counts in it but exports nothing, so the slots decide.
		if (GroupInstances && (GroupInstances->NumLiveInstances == 0 || !Private::HasAnyLiveInstance(*GroupInstances)))
		{
			return false;
		}

		// The mesh must be compiled and carry navigation data.
		const UStaticMesh* Mesh = MeshFragment.Mesh.Get();
		return Mesh != nullptr && !Mesh->IsCompiling() && Mesh->GetPartial<FStaticMeshEngineData>().IsNavigationRelevant();
	}

	void ConfigureNavigationElement(FMassEntityManager& EntityManager, const FMassStaticMeshFragment& MeshFragment
		, const FTransformFragment& TransformFragment, const FMassNavigationRelevantParameters& Parameters, const FMassRenderISMFragment* GroupInstances
		, FNavigationElement& OutElement)
	{
		const UObject* Owner = EntityManager.GetOwner();
		const UStaticMesh* StaticMesh = MeshFragment.Mesh.Get();
		const FTransform& Transform = TransformFragment.GetTransform();
		OutElement.SetTransform(Transform);
		if (StaticMesh == nullptr)
		{
			return;
		}
		OutElement.SetBodySetup(StaticMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup());
		// The generator runs CustomGeometryExportDelegate only on an element declaring custom geometry.
		OutElement.SetGeometryExportType(EHasCustomNavigableGeometry::Yes);

		// The mesh is kept weakly, as the fragments keep it: whoever registered the entity keeps it alive.
		const TWeakObjectPtr<const UStaticMesh> WeakStaticMesh(StaticMesh);
		// Read here, on the game thread, where IsNavigationRelevant has ruled out a compiling mesh.
		// FStaticMeshEngineData::GetNavCollision waits on the asynchronous build, which the generator's thread must not do.
		// The delegates below therefore never wait on the mesh, but they read these sub-objects, which a rebuild updates in place.
		// In the editor they skip them while the mesh compiles, and the end of an asynchronous rebuild registers the element again.
		// A synchronous rebuild raises no such event, so the element keeps its pre-build bounds until a navigation signal registers it again.
		const TWeakObjectPtr<UNavCollisionBase> WeakNavCollision(StaticMesh->GetPartial<FStaticMeshEngineData>().GetNavCollision());
		const TWeakObjectPtr<UBodySetup> WeakBodySetup(StaticMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup());
		// The garbage collector does not see the copy of Parameters the delegates hold, so the override class is held weakly too.
		const TWeakObjectPtr<UClass> WeakOverrideAreaClass(Parameters.GetOverrideNavAreaClass().Get());

		if (GroupInstances == nullptr)
		{
			OutElement.SetBounds(StaticMesh->GetPartial<FStaticMeshEngineData>().GetNavigationBounds(Transform));

			OutElement.NavigationDataExportDelegate.BindWeakLambda(Owner,
				[Parameters, WeakStaticMesh, WeakNavCollision, WeakOverrideAreaClass](const FNavigationElement& Element, FNavigationRelevantData& OutNavigationRelevantData)
				{
					Private::AddPrimitiveModifiers(Parameters, OutNavigationRelevantData);
#if WITH_EDITOR
					if (Private::IsMeshCompiling(WeakStaticMesh))
					{
						return;
					}
#endif // WITH_EDITOR
					if (WeakStaticMesh.IsValid())
					{
						Private::AddMeshAreaModifiers(WeakNavCollision.Get(), Parameters, WeakOverrideAreaClass.Get(), Element.GetTransform(), /*bPerInstance*/false
							, OutNavigationRelevantData);
					}
				});
			OutElement.CustomGeometryExportDelegate.BindWeakLambda(Owner,
				[Parameters, WeakStaticMesh, WeakNavCollision](const FNavigationElement& Element, FNavigableGeometryExport& OutGeometry, bool& bOutExportDefaultGeometry)
				{
#if WITH_EDITOR
					if (Private::IsMeshCompiling(WeakStaticMesh))
					{
						bOutExportDefaultGeometry = false;
						return;
					}
#endif // WITH_EDITOR
					// A mesh that is gone leaves the body setup export in place.
					bOutExportDefaultGeometry = !WeakStaticMesh.IsValid()
						|| Private::ExportSingleMeshGeometry(WeakNavCollision.Get(), Parameters, Element.GetTransform(), OutGeometry);
				});
			return;
		}

		const TSharedRef<const Private::FGroupInstanceSnapshot> Snapshot =
			Private::SnapshotLiveInstances(Private::GetInstanceNavigationBounds(*StaticMesh), *GroupInstances, Transform);
		OutElement.SetBounds(Snapshot->Bounds);
		const FNavDataPerInstanceTransformDelegate PerInstanceDelegate = Private::MakeGroupInstanceDelegate(Snapshot);
		OutElement.NavigationDataExportDelegate.BindWeakLambda(Owner,
			[Parameters, WeakStaticMesh, WeakNavCollision, WeakOverrideAreaClass, PerInstanceDelegate]
			(const FNavigationElement&, FNavigationRelevantData& OutNavigationRelevantData)
			{
				Private::AddPrimitiveModifiers(Parameters, OutNavigationRelevantData);
				if (!WeakStaticMesh.IsValid())
				{
					return;
				}
#if WITH_EDITOR
				if (Private::IsMeshCompiling(WeakStaticMesh))
				{
					return;
				}
#endif // WITH_EDITOR
				// Modifiers at the identity, placed per instance by the generator through the delegate.
				if (Private::AddMeshAreaModifiers(WeakNavCollision.Get(), Parameters, WeakOverrideAreaClass.Get(), FTransform::Identity, /*bPerInstance*/true
					, OutNavigationRelevantData))
				{
					OutNavigationRelevantData.NavDataPerInstanceTransformDelegate = PerInstanceDelegate;
				}
			});
		OutElement.CustomGeometryExportDelegate.BindWeakLambda(Owner,
			[Parameters, WeakStaticMesh, WeakNavCollision, WeakBodySetup, PerInstanceDelegate]
			(const FNavigationElement&, FNavigableGeometryExport& OutGeometry, bool& bOutExportDefaultGeometry)
			{
				// Never the default export: a group's body setup must not also export once at the group transform.
				bOutExportDefaultGeometry = false;
#if WITH_EDITOR
				if (Private::IsMeshCompiling(WeakStaticMesh))
				{
					return;
				}
#endif // WITH_EDITOR
				if (WeakStaticMesh.IsValid())
				{
					Private::ExportGroupGeometry(WeakNavCollision.Get(), WeakBodySetup.Get(), Parameters, PerInstanceDelegate, OutGeometry);
				}
			});
	}

	bool ConfigureNavigationElement(FMassEntityManager& EntityManager, const FMassEntityHandle Entity, FNavigationElement& OutElement)
	{
		// Unset for an invalid entity and for one whose build is still pending.
		const FMassEntityView EntityView = FMassEntityView::TryMakeView(EntityManager, Entity);
		if (!EntityView.IsSet())
		{
			return false;
		}
		const FMassStaticMeshFragment* MeshFragment = EntityView.GetConstSharedFragmentDataPtr<FMassStaticMeshFragment>();
		const FTransformFragment* TransformFragment = EntityView.GetFragmentDataPtr<FTransformFragment>();
		const FMassNavigationRelevantParameters* Parameters = EntityView.GetConstSharedFragmentDataPtr<FMassNavigationRelevantParameters>();
		if (MeshFragment == nullptr || TransformFragment == nullptr || Parameters == nullptr)
		{
			return false;
		}
		ConfigureNavigationElement(EntityManager, *MeshFragment, *TransformFragment, *Parameters
			, EntityView.GetFragmentDataPtr<FMassRenderISMFragment>(), OutElement);
		return true;
	}

	void AddNavigationRelevance(FMassEntityManager& EntityManager, const FMassEntityHandle Entity, const TNotNull<const UStaticMesh*> StaticMesh
		, const FMassPhysicsCollisionSettingsFragment& CollisionSettings, const FMassNavigationRelevantParameters& Parameters)
	{
		check(IsInGameThread());

		if (!EntityManager.IsEntityValid(Entity))
		{
			return;
		}

		const FConstSharedStruct MeshValue = EntityManager.GetOrCreateConstSharedFragment(FMassStaticMeshFragment(StaticMesh));
		const FConstSharedStruct CollisionValue = EntityManager.GetOrCreateConstSharedFragment(CollisionSettings);
		const FConstSharedStruct ParametersValue = EntityManager.GetOrCreateConstSharedFragment(Parameters);

		// One composition change adds the fragments the entity lacks, so it moves archetype once.
		// The mesh and collision values it already carries stay, and the passed parameters replace its own.
		auto AddSharedFragments = [MeshValue, CollisionValue, ParametersValue, Entity](FMassEntityManager& InEntityManager)
			{
				if (!InEntityManager.IsEntityValid(Entity) || !InEntityManager.IsEntityBuilt(Entity))
				{
					return;
				}
				FMassElementBitSet Missing;
				Missing.Add<FMassStaticMeshFragment>();
				Missing.Add<FMassPhysicsCollisionSettingsFragment>();
				Missing.Add<FMassNavigationRelevantParameters>();
				Missing -= InEntityManager.GetArchetypeComposition(InEntityManager.GetArchetypeForEntity(Entity)).GetElementsBitSet();

				// Compared by value: the entity's parameters may come from a value not minted through GetOrCreateConstSharedFragment.
				if (!Missing.Contains<FMassNavigationRelevantParameters>()
					&& !ParametersValue.CompareStructValues(InEntityManager.GetConstSharedFragmentDataStruct(Entity, FMassNavigationRelevantParameters::StaticStruct())))
				{
					// Only a registered element needs the notifying swap, which returns the entity to evaluation.
					// A registration still queued in this flush reads the parameters when it runs.
					const FMassNavigationRelevantFragment* NavigationFragment = InEntityManager.GetFragmentDataPtr<FMassNavigationRelevantFragment>(Entity);
					const EMassSharedFragmentSwapNotification Notification = NavigationFragment != nullptr && NavigationFragment->IsRegistered()
						? EMassSharedFragmentSwapNotification::NotifyObservers
						: EMassSharedFragmentSwapNotification::Silent;
					InEntityManager.SwapConstSharedFragmentForEntity(Entity, ParametersValue, Notification);
				}

				if (Missing.IsEmpty())
				{
					return;
				}
				FMassArchetypeSharedFragmentValues MissingValues;
				if (Missing.Contains<FMassStaticMeshFragment>())
				{
					MissingValues.Add(MeshValue);
				}
				if (Missing.Contains<FMassPhysicsCollisionSettingsFragment>())
				{
					MissingValues.Add(CollisionValue);
				}
				if (Missing.Contains<FMassNavigationRelevantParameters>())
				{
					MissingValues.Add(ParametersValue);
				}
				MissingValues.Sort();
				FMassArchetypeCompositionDescriptor Descriptor(Missing);
				InEntityManager.AddCompositionToEntity_GetDelta(Entity, Descriptor, &MissingValues);
			};

		if (!EntityManager.RequiresDeferredCommands() && EntityManager.IsEntityBuilt(Entity))
		{
			AddSharedFragments(EntityManager);
		}
		else
		{
			// The ChangeComposition group of the flush runs after its Create and Add groups.
			// So this lands after the entity's queued build and after any default parameters a processor queued for it, which it then replaces.
			EntityManager.Defer().PushCommand<FMassDeferredChangeCompositionCommand>(MoveTemp(AddSharedFragments));
		}
	}
}
