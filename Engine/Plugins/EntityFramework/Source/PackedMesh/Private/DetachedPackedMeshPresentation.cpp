// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DetachedPackedMeshPresentation.h"

#include "Components/ComponentInterfaces.h"
#include "Containers/Ticker.h"
#include "CoreGlobals.h"
#include "Engine/EngineTypes.h"
#include "Engine/InstancedStaticMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "InstanceDataSceneProxy.h"
#include "InstancedStaticMesh/ISMInstanceDataSceneProxy.h"
#include "InstancedStaticMeshSceneProxyDesc.h"
#include "Materials/IMaterial.h"
#include "Materials/MaterialInterface.h"
#include "Math/UnrealMathUtility.h"
#include "NaniteSceneProxy.h"
#include "PackedMesh.h"
#include "PackedMeshEffectiveDescriptor.h"
#include "PackedMeshLog.h"
#include "PhysicsEngine/AggregateGeom.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/PhysicsBodyInstanceOwnerInterface.h"
#include "PrimitiveComponentHelper.h"
#include "PrimitiveSceneDesc.h"
#include "PrimitiveSceneInfoData.h"
#include "PrimitiveSceneProxy.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Rendering/NaniteResourcesHelper.h"
#include "RenderTransform.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "StateStream/StateStreamPrimitiveUtils.h"
#include "StaticMeshComponentHelper.h"
#include "StaticMeshEngineData.h"
#include "StaticMeshResources.h"
#include "Streaming/RenderAssetOwnerStreamingState.h"
#include "Templates/TypeHash.h"
#include "VT/RuntimeVirtualTexture.h"

namespace UE::SceneGraph::PackedMesh
{
	namespace DetachedPrivate
	{
		static bool IsBatchAllowedByDetailMode(const FSoftISMComponentDescriptor& EffectiveDescriptor)
		{
			static const IConsoleVariable* DetailModeCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.DetailMode"));
			const int32 WorldDetailMode = DetailModeCVar ? DetailModeCVar->GetInt() : static_cast<int32>(DM_Epic);
			return static_cast<int32>(EffectiveDescriptor.DetailMode.GetValue()) <= WorldDetailMode;
		}

		static bool CanBodySetupMakeShapes(UBodySetup& BodySetup)
		{
			BodySetup.CreatePhysicsMeshes();

			const ECollisionTraceFlag TraceFlag = BodySetup.GetCollisionTraceFlag();
			const FKAggregateGeom& AggGeom = BodySetup.AggGeom;
			const int32 SimpleShapeCount = AggGeom.SphereElems.Num() + AggGeom.BoxElems.Num() + AggGeom.SphylElems.Num() + AggGeom.TaperedCapsuleElems.Num() + AggGeom.ConvexElems.Num();
			const int32 TriangleMeshCount = BodySetup.TriMeshGeometries.Num();

			const bool bMakeSimpleGeometry = TraceFlag != CTF_UseComplexAsSimple || TriangleMeshCount == 0;
			const bool bMakeComplexGeometry = TraceFlag != CTF_UseSimpleAsComplex || SimpleShapeCount == 0;
			return (bMakeSimpleGeometry ? SimpleShapeCount : 0) + (bMakeComplexGeometry ? TriangleMeshCount : 0) > 0;
		}

		static void ResolveBatchMaterials(const UPackedMesh& PackedMesh, const FPackedMeshBatch& Batch, TConstArrayView<TObjectPtr<UMaterialInterface>> ComponentOverrideMaterials, TArray<TObjectPtr<UMaterialInterface>>& OutResolved)
		{
			OutResolved.Reset();
			const UStaticMesh* Mesh = Batch.Mesh.Get();
			if (Mesh == nullptr || Mesh->IsCompiling())
			{
				return;
			}

			const int32 NumSlots = Mesh->GetStaticMaterials().Num();
			OutResolved.Reserve(NumSlots);
			for (int32 SlotIndex = 0; SlotIndex < NumSlots; ++SlotIndex)
			{
				int32 UniqueIndex = Batch.ResolveUniqueMaterial(*Mesh, SlotIndex);
				const bool bExplicitOverride = UniqueIndex != INDEX_NONE;
				if (!bExplicitOverride)
				{
					UniqueIndex = PackedMesh.UniqueMaterials.IndexOfByKey(Mesh->GetMaterial(SlotIndex));
				}

				UMaterialInterface* Material = nullptr;
				if (UniqueIndex != INDEX_NONE && ComponentOverrideMaterials.IsValidIndex(UniqueIndex) && ComponentOverrideMaterials[UniqueIndex] != nullptr)
				{
					Material = ComponentOverrideMaterials[UniqueIndex].Get();
				}
				else if (bExplicitOverride && PackedMesh.UniqueMaterials.IsValidIndex(UniqueIndex))
				{
					Material = PackedMesh.UniqueMaterials[UniqueIndex].Get();
				}
				OutResolved.Add(Material);
			}
		}

		static FBox ComputeBatchLocalBox(const FPackedMeshBatch& Batch)
		{
			if (Batch.Mesh != nullptr && !Batch.Mesh->IsCompiling())
			{
				const FBoxSphereBounds MeshBounds = Batch.Mesh->GetBounds();
				if (MeshBounds.SphereRadius > 0.0f)
				{
					const FBox MeshBox = MeshBounds.GetBox();
					FBox LocalBox(ForceInit);
					const int32 NumInstances = Batch.GetNumInstances();
					for (int32 InstanceIndex = 0; InstanceIndex < NumInstances; ++InstanceIndex)
					{
						LocalBox += MeshBox.TransformBy(Batch.GetInstanceTransform(InstanceIndex));
					}
					if (LocalBox.IsValid)
					{
						return LocalBox;
					}
				}
			}
			return Batch.LocalBounds;
		}
	} // namespace DetachedPrivate

	/**
	 * Component-less instanced primitive for one FPackedMeshBatch of an unloaded entity.
	 * Satisfies IPrimitiveComponent and FStaticMeshComponentHelper::CreateSceneProxy with PrimitiveUObject == nullptr.
	 */
	struct FDetachedPackedMeshBatchRenderState : public IPrimitiveComponent
	{
		friend FStaticMeshComponentHelper;
		friend Nanite::FNaniteResourcesHelper;

		FDetachedPackedMeshBatchRenderState(
			UWorld& InWorld,
			UPackedMesh& InPackedMesh,
			int32 InBatchIndex,
			const FEffectiveDescriptorComponentInputs& InComponentInputs,
			TConstArrayView<TObjectPtr<UMaterialInterface>> InComponentOverrideMaterials,
			bool bInCollisionEnabled,
			const FTransform& InWorldTransform)
			: World(&InWorld)
			, PackedMesh(&InPackedMesh)
			, BatchIndex(InBatchIndex)
			, ComponentOverrideMaterials(InComponentOverrideMaterials)
			, WorldTransform(InWorldTransform)
			, bCollisionEnabled(bInCollisionEnabled)
		{
			PrimitiveSceneDesc.bRecreateProxyOnUpdateTransform = true;
			SceneProxyDesc.bIsInstancedStaticMesh = true;
			SceneProxyDesc.Mobility = EComponentMobility::Static;

			if (const FPackedMeshBatch* Batch = GetBatch())
			{
				ComputeEffectiveDescriptor(InComponentInputs, Batch->Descriptor, EffectiveDescriptor);
			}
		}

		virtual ~FDetachedPackedMeshBatchRenderState()
		{
			UnbindPendingBuild();
			check(!bRenderStateCreated);
		}

		const FPackedMeshBatch* GetBatch() const
		{
			const UPackedMesh* Mesh = PackedMesh.Get();
			return Mesh && Mesh->Batches.IsValidIndex(BatchIndex) ? &Mesh->Batches[BatchIndex] : nullptr;
		}

		UStaticMesh* GetStaticMesh() const
		{
			const FPackedMeshBatch* Batch = GetBatch();
			return Batch ? Batch->Mesh.Get() : nullptr;
		}

		bool IsExposedToRenderingThread() const
		{
			return PrimitiveSceneData.AttachmentCounter.GetValue() != 0;
		}

		void AddToScene()
		{
			if (bRenderStateCreated)
			{
				return;
			}

			UWorld* WorldPtr = World.Get();
			if (WorldPtr == nullptr || WorldPtr->Scene == nullptr || !ShouldCreateRenderStates(WorldPtr->GetNetMode()))
			{
				return;
			}

			const FPackedMeshBatch* Batch = GetBatch();
			if (Batch == nullptr || Batch->Mesh == nullptr || Batch->GetNumInstances() == 0)
			{
				return;
			}

#if WITH_EDITOR
			if (Batch->Mesh->IsCompiling())
			{
				BindPendingBuild(*Batch->Mesh);
				return;
			}
#endif

			if (!ShouldCreateRenderState())
			{
				return;
			}

			UnbindPendingBuild();
			RefreshMaterials();
			RefreshLiveBounds();
			BuildSceneDesc();
			UE::StateStream::Primitive::CreateSceneProxy(WorldPtr, &PrimitiveSceneDesc);
			bRenderStateCreated = true;
		}

		void RemoveFromScene()
		{
			UnbindPendingBuild();
			if (!bRenderStateCreated)
			{
				return;
			}

			UE::StateStream::Primitive::ReleaseSceneProxy(&PrimitiveSceneDesc);
			bRenderStateCreated = false;
		}

		void UpdateTransform(const FTransform& NewWorldTransform)
		{
			WorldTransform = NewWorldTransform;
			if (!bRenderStateCreated)
			{
				return;
			}

			UWorld* WorldPtr = World.Get();
			if (WorldPtr == nullptr || WorldPtr->Scene == nullptr)
			{
				return;
			}

			PrimitiveSceneDesc.Bounds = ComputeBounds(WorldTransform);
			PrimitiveSceneDesc.LocalBounds = ComputeLocalBounds();
			PrimitiveSceneDesc.RenderMatrix = WorldTransform.ToMatrixWithScale();
			PrimitiveSceneDesc.AttachmentRootPosition = WorldTransform.GetLocation();
			UE::StateStream::Primitive::UpdatePrimitiveTransform(*WorldPtr->Scene, &PrimitiveSceneDesc, /*bSnapTransform=*/true);
		}

		void RefreshDetailModeGate()
		{
			const bool bAllowed = DetachedPrivate::IsBatchAllowedByDetailMode(EffectiveDescriptor);
			if (bRenderStateCreated && !bAllowed)
			{
				RemoveFromScene();
			}
			else if (!bRenderStateCreated && bAllowed)
			{
				AddToScene();
			}
		}

		//~ Begin IPrimitiveComponent interface
		virtual bool IsRenderStateCreated() const override { return bRenderStateCreated; }
		virtual bool IsRenderStateDirty() const override { return false; }
		virtual bool ShouldCreateRenderState() const override
		{
			const FPackedMeshBatch* Batch = GetBatch();
			if (Batch == nullptr || Batch->Mesh == nullptr || Batch->GetNumInstances() == 0)
			{
				return false;
			}
			if (Batch->Mesh->IsCompiling())
			{
				return false;
			}
			return DetachedPrivate::IsBatchAllowedByDetailMode(EffectiveDescriptor);
		}
		virtual bool IsRegistered() const override { return bRenderStateCreated; }
		virtual bool IsUnreachable() const override { return false; }
		virtual bool IsStaticMobility() const override { return true; }
		virtual bool IsMipStreamingForced() const override { return false; }
		virtual UWorld* GetWorld() const override { return World.Get(); }
		virtual FSceneInterface* GetScene() const override
		{
			UWorld* WorldPtr = World.Get();
			return WorldPtr ? WorldPtr->Scene : nullptr;
		}
		virtual FPrimitiveComponentId GetPrimitiveSceneId() const override { return PrimitiveSceneData.PrimitiveSceneId; }
		virtual FPrimitiveSceneProxy* GetSceneProxy() const override { return PrimitiveSceneData.SceneProxy; }
		virtual void GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials = false) const override
		{
			FStaticMeshComponentHelper::GetUsedMaterials(*this, OutMaterials, bGetDebugMaterials);
		}
		virtual void GetPrimitiveStats(FPrimitiveStats& PrimitiveStats) const override {}
		virtual UObject* GetUObject() override { return nullptr; }
		virtual const UObject* GetUObject() const override { return nullptr; }
		virtual void MarkRenderStateDirty() override {}
		virtual void OnRenderAssetFirstLodChange(const UStreamableRenderAsset* RenderAsset, int32 FirstLodIndex) override {}
		virtual void DestroyRenderState() override { RemoveFromScene(); }
		virtual void CreateRenderState(FRegisterComponentContext* Context) override { AddToScene(); }
		virtual FString GetName() const override
		{
			const UPackedMesh* Mesh = PackedMesh.Get();
			return Mesh ? Mesh->GetName() : FString(TEXT("DetachedPackedMesh"));
		}
		virtual FString GetFullName() const override
		{
			const UPackedMesh* Mesh = PackedMesh.Get();
			return Mesh ? Mesh->GetFullName() : FString(TEXT("DetachedPackedMesh"));
		}
		virtual void PrecachePSOs() override {}
		virtual FTransform GetTransform() const override { return WorldTransform; }
		virtual const FBoxSphereBounds& GetBounds() const override { return PrimitiveSceneDesc.Bounds; }
		virtual float GetLastRenderTimeOnScreen() const override { return -1000.0f; }
		virtual UObject* GetOwner() const override { return nullptr; }
		virtual FPrimitiveSceneProxy* CreateSceneProxy() override
		{
			if (!ShouldCreateRenderState())
			{
				return nullptr;
			}

			UWorld* WorldPtr = World.Get();
			FSceneInterface* Scene = WorldPtr ? WorldPtr->Scene : nullptr;
			if (WorldPtr == nullptr || Scene == nullptr)
			{
				return nullptr;
			}

			if (!InitializeSceneProxyDesc())
			{
				return nullptr;
			}

			FStaticMeshComponentHelper::ESceneProxyCreationError SceneProxyCreationError;
			return FStaticMeshComponentHelper::CreateSceneProxy<FDetachedPackedMeshBatchRenderState, /*bRenderDataReady=*/false>(*this, &SceneProxyCreationError);
		}
		virtual FRenderAssetOwnerStreamingState& GetStreamingState() const override { return StreamingState; }
		virtual ULevel* GetComponentLevel() const override
		{
			const UWorld* WorldPtr = World.Get();
			return WorldPtr ? WorldPtr->PersistentLevel.Get() : nullptr;
		}
		virtual IPrimitiveComponent* GetLODParentPrimitive() const override { return nullptr; }
		virtual float GetMinDrawDistance() const override { return 0.0f; }
		virtual float GetStreamingScale() const override { return 1.0f; }
		virtual UStreamableRenderAsset* GetStreamableNaniteAsset() const override
		{
			return GetStaticMesh();
		}
		virtual void GetStreamingRenderAssetInfo(FStreamingTextureLevelContext& LevelContext, TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamingRenderAssets) const override {}
		virtual FString GetOwnerName() const override { return GetName(); }
#if WITH_EDITOR
		virtual HHitProxy* CreateMeshHitProxy(int32 SectionIndex, int32 MaterialIndex) override { return nullptr; }
#endif
		virtual HHitProxy* CreatePrimitiveHitProxies(TArray<TRefCountPtr<HHitProxy>>& OutHitProxies) override { return nullptr; }
		//~ End IPrimitiveComponent interface

		//~ Interface expected by FStaticMeshComponentHelper::CreateSceneProxy / GetMaterial / GetUsedMaterials & FNaniteResourcesHelper
		FPrimitiveSceneProxy* CreateStaticMeshSceneProxy(const Nanite::FMaterialAudit& NaniteMaterials, bool bCreateNanite)
		{
			BuildInstanceData();

			if (bCreateNanite)
			{
				PrimitiveSceneData.SceneProxy = ::new Nanite::FSceneProxy(NaniteMaterials, SceneProxyDesc);
			}
			else
			{
				PrimitiveSceneData.SceneProxy = ::new FInstancedStaticMeshSceneProxy(SceneProxyDesc, SceneProxyDesc.FeatureLevel);
			}

			SceneProxyDesc.InstanceDataSceneProxy.Reset();
			return PrimitiveSceneData.SceneProxy;
		}

		bool CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority) const { return false; }
		const FMatrix& GetRenderMatrix() const { return PrimitiveSceneDesc.RenderMatrix; }
		int32 GetNumMaterials() const
		{
			const UStaticMesh* Mesh = GetStaticMesh();
			return Mesh ? Mesh->GetStaticMaterials().Num() : 0;
		}
		UMaterialInterface* GetMaterial(int32 InIndex) const
		{
			IMaterial* Material = FStaticMeshComponentHelper::GetMaterial(*this, InIndex);
			return Material ? Material->GetSourceAsset() : nullptr;
		}
		TConstArrayView<TObjectPtr<UMaterialInterface>> GetOverrideMaterials() const { return ResolvedMaterials; }
		bool UseNaniteOverrideMaterials(bool bDoingMaterialAudit) const
		{
			return Nanite::FNaniteResourcesHelper::UseNaniteOverrideMaterials(*this, bDoingMaterialAudit);
		}
		bool ShouldCreateNaniteProxy(Nanite::FMaterialAudit* OutNaniteMaterials) const { return SceneProxyDesc.ShouldCreateNaniteProxy(OutNaniteMaterials); }
		bool HasValidNaniteData() const { return SceneProxyDesc.HasValidNaniteData(); }
		bool GetForceNaniteForMasked() const { return SceneProxyDesc.bForceNaniteForMasked; }
		bool GetOverrideMinLOD() const { return SceneProxyDesc.bOverrideMinLOD; }
		int32 GetMinLOD() const { return SceneProxyDesc.MinLOD; }
#if WITH_EDITORONLY_DATA
		bool IsDisplayNaniteFallbackMesh() const { return SceneProxyDesc.IsDisplayNaniteFallbackMesh(); }
#endif
		bool IsDisallowNanite() const { return SceneProxyDesc.IsDisallowNanite(); }
		bool IsForceDisableNanite() const { return SceneProxyDesc.IsForceDisableNanite(); }
		bool IsForceNaniteForMasked() const { return SceneProxyDesc.IsForceNaniteForMasked(); }
		UMaterialInterface* GetNaniteAuditMaterial(int32 MaterialIndex) const { return SceneProxyDesc.GetNaniteAuditMaterial(MaterialIndex); }
		void GetMaterialSlotsOverlayMaterial(TArray<TObjectPtr<UMaterialInterface>>& OutMaterialSlotOverlayMaterials) const
		{
			OutMaterialSlotOverlayMaterials.Reset();
			OutMaterialSlotOverlayMaterials.SetNum(GetNumMaterials());
		}
		UMaterialInterface* GetOverlayMaterial() const
		{
			const FPackedMeshBatch* Batch = GetBatch();
			return Batch != nullptr ? Batch->OverlayMaterial.Get() : nullptr;
		}

		// Optional callback invoked when a compiling static mesh finishes building so the owning instance can also build physics bodies.
		TFunction<void(int32)> OnBatchMeshCompiled;

	private:
		void RefreshMaterials()
		{
			const UPackedMesh* Mesh = PackedMesh.Get();
			const FPackedMeshBatch* Batch = GetBatch();
			if (Mesh != nullptr && Batch != nullptr)
			{
				DetachedPrivate::ResolveBatchMaterials(*Mesh, *Batch, ComponentOverrideMaterials, ResolvedMaterials);
				SceneProxyDesc.SetOverrideMaterials(ResolvedMaterials);
			}
		}

		void RefreshLiveBounds()
		{
			const FPackedMeshBatch* Batch = GetBatch();
			LiveLocalBounds = Batch != nullptr ? DetachedPrivate::ComputeBatchLocalBox(*Batch) : FBox(ForceInit);
		}

		FBoxSphereBounds ComputeLocalBounds() const
		{
			return LiveLocalBounds.IsValid ? FBoxSphereBounds(LiveLocalBounds) : FBoxSphereBounds(ForceInitToZero);
		}

		FBoxSphereBounds ComputeBounds(const FTransform& LocalToWorld) const
		{
			if (LiveLocalBounds.IsValid)
			{
				return FBoxSphereBounds(LiveLocalBounds).TransformBy(LocalToWorld);
			}
			return FBoxSphereBounds(LocalToWorld.GetLocation(), FVector::ZeroVector, 0.0f);
		}

		void BuildSceneDesc()
		{
			PrimitiveSceneDesc.ProxyDesc = &SceneProxyDesc;
			PrimitiveSceneDesc.PrimitiveComponentInterface = this;
			PrimitiveSceneDesc.PrimitiveSceneData = &PrimitiveSceneData;
			PrimitiveSceneDesc.SceneProxy = nullptr;
			PrimitiveSceneDesc.PrimitiveUObject = nullptr;
			PrimitiveSceneDesc.RenderMatrix = WorldTransform.ToMatrixWithScale();
			PrimitiveSceneDesc.AttachmentRootPosition = WorldTransform.GetTranslation();
			PrimitiveSceneDesc.Bounds = ComputeBounds(WorldTransform);
			PrimitiveSceneDesc.LocalBounds = ComputeLocalBounds();
			PrimitiveSceneDesc.Mobility = EComponentMobility::Static;
		}

		bool InitializeSceneProxyDesc()
		{
			const FPackedMeshBatch* Batch = GetBatch();
			UWorld* WorldPtr = World.Get();
			FSceneInterface* Scene = WorldPtr ? WorldPtr->Scene : nullptr;
			if (Batch == nullptr || Batch->Mesh == nullptr || WorldPtr == nullptr || Scene == nullptr)
			{
				return false;
			}

			static const FCustomPrimitiveData EmptyCustomPrimitiveData;
			SceneProxyDesc.ComponentId = PrimitiveSceneData.PrimitiveSceneId;
			SceneProxyDesc.StatId = Batch->Mesh->GetStatID(true);
			SceneProxyDesc.Owner = nullptr;
			SceneProxyDesc.World = WorldPtr;
			SceneProxyDesc.CustomPrimitiveData = &EmptyCustomPrimitiveData;
			SceneProxyDesc.Scene = Scene;
#if WITH_EDITOR
			SceneProxyDesc.PrimitiveComponentInterface = this;
			SceneProxyDesc.bShouldRenderSelected = false;
			SceneProxyDesc.bSelected = false;
			SceneProxyDesc.bIndividuallySelected = false;
			SceneProxyDesc.bIsVisibleEditor = true;
			SceneProxyDesc.bIsHiddenEd = false;
#endif
			SceneProxyDesc.FeatureLevel = Scene->GetFeatureLevel();
			SceneProxyDesc.bUsePSOPrecacheFallbackMaterial = false;
			SceneProxyDesc.bIsInstancedStaticMesh = true;
			SceneProxyDesc.StaticMesh = Batch->Mesh;
			SceneProxyDesc.BodySetup = Batch->Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup();
			if (const FStaticMeshRenderData* RenderData = Batch->Mesh->GetRenderData())
			{
				SceneProxyDesc.NaniteResources = RenderData->GetNaniteResources();
			}
			SceneProxyDesc.bCollisionEnabled = bCollisionEnabled;
			SceneProxyDesc.SetOverrideMaterials(ResolvedMaterials);

			ApplyEffectiveDescriptor(EffectiveDescriptor, *Batch, RuntimeVirtualTexturePointers, SceneProxyDesc);
			return true;
		}

		void BuildInstanceData()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(FDetachedPackedMeshBatchRenderState::BuildInstanceData);

			const FPackedMeshBatch& Batch = *GetBatch();
			const int32 NumInstances = Batch.GetNumInstances();

			FInstanceSceneDataBuffers InstanceSceneDataBuffers{};
			const FInstanceSceneDataBuffers::FAccessTag AccessTag(PointerHash(this));
			FInstanceSceneDataBuffers::FWriteView View = InstanceSceneDataBuffers.BeginWriteAccess(AccessTag);

			InstanceSceneDataBuffers.SetPrimitiveLocalToWorld(PrimitiveSceneDesc.RenderMatrix, AccessTag);

			const FPrimitiveMaterialPropertyDescriptor MaterialDesc = FPrimitiveComponentHelper::GetUsedMaterialPropertyDesc(*this, GetScene()->GetShaderPlatform());
			const float LocalAbsMaxDisplacement = FMath::Max(-MaterialDesc.MinMaxMaterialDisplacement.X, MaterialDesc.MinMaxMaterialDisplacement.Y) + MaterialDesc.MaxWorldPositionOffsetDisplacement;
			const FVector3f PadExtent = FISMCInstanceDataSceneProxy::GetLocalBoundsPadExtent(View.PrimitiveToRelativeWorld, LocalAbsMaxDisplacement);
			FRenderBounds InstanceLocalBounds = Batch.Mesh->GetBounds();
			InstanceLocalBounds.Min -= PadExtent;
			InstanceLocalBounds.Max += PadExtent;
			View.InstanceLocalBounds.Add(InstanceLocalBounds);

			View.InstanceToPrimitiveRelative.Reserve(NumInstances);
			for (int32 InstanceIndex = 0; InstanceIndex < NumInstances; ++InstanceIndex)
			{
				FRenderTransform LocalToPrimitiveRelative = FRenderTransform(Batch.GetInstanceTransform(InstanceIndex).ToMatrixWithScale()) * View.PrimitiveToRelativeWorld;
				LocalToPrimitiveRelative.Orthogonalize();
				View.InstanceToPrimitiveRelative.Add(LocalToPrimitiveRelative);
			}

			View.Flags.bHasPerInstanceCustomData = MaterialDesc.bAnyMaterialHasPerInstanceCustomData && Batch.NumCustomDataFloats > 0 && Batch.HasConsistentCustomData();
			if (View.Flags.bHasPerInstanceCustomData)
			{
				View.NumCustomDataFloats = Batch.NumCustomDataFloats;
				View.InstanceCustomData = Batch.PerInstanceCustomData;
			}

			View.Flags.bHasPerInstanceRandom = MaterialDesc.bAnyMaterialHasPerInstanceRandom && Batch.PerInstanceRandomIDs.Num() == NumInstances;
			if (View.Flags.bHasPerInstanceRandom)
			{
				View.InstanceRandomIDs = Batch.PerInstanceRandomIDs;
			}

			InstanceSceneDataBuffers.EndWriteAccess(AccessTag);
			InstanceSceneDataBuffers.ValidateData();

			SceneProxyDesc.InstanceDataSceneProxy = MakeShared<FInstanceDataSceneProxy, ESPMode::ThreadSafe>(MoveTemp(InstanceSceneDataBuffers));
		}

		void BindPendingBuild(UStaticMesh& Mesh)
		{
#if WITH_EDITOR
			if (PendingCompileMesh.Get() == &Mesh && PendingCompileHandle.IsValid())
			{
				return;
			}
			UnbindPendingBuild();
			PendingCompileMesh = &Mesh;
			PendingCompileHandle = Mesh.OnPostMeshBuild().AddLambda([this](UStaticMesh* BuiltMesh)
			{
				if (BuiltMesh != nullptr && !BuiltMesh->IsCompiling())
				{
					UnbindPendingBuild();
					AddToScene();
					if (OnBatchMeshCompiled)
					{
						OnBatchMeshCompiled(BatchIndex);
					}
				}
			});
#endif
		}

		void UnbindPendingBuild()
		{
#if WITH_EDITOR
			if (PendingCompileHandle.IsValid())
			{
				if (UStaticMesh* Mesh = PendingCompileMesh.Get(/*bEvenIfPendingKill=*/true))
				{
					Mesh->OnPostMeshBuild().Remove(PendingCompileHandle);
				}
				PendingCompileHandle.Reset();
			}
			PendingCompileMesh.Reset();
#endif
		}

		TWeakObjectPtr<UWorld> World;
		TWeakObjectPtr<UPackedMesh> PackedMesh;
		int32 BatchIndex = INDEX_NONE;
		FSoftISMComponentDescriptor EffectiveDescriptor;
		TArray<TObjectPtr<UMaterialInterface>> ComponentOverrideMaterials;
		TArray<TObjectPtr<UMaterialInterface>> ResolvedMaterials;
		TArray<URuntimeVirtualTexture*> RuntimeVirtualTexturePointers;
		FInstancedStaticMeshSceneProxyDesc SceneProxyDesc;
		FPrimitiveSceneDesc PrimitiveSceneDesc;
		FPrimitiveSceneInfoData PrimitiveSceneData;
		mutable FRenderAssetOwnerStreamingState StreamingState;
		FTransform WorldTransform;
		FBox LiveLocalBounds = FBox(ForceInit);
		bool bCollisionEnabled = false;
		bool bRenderStateCreated = false;
#if WITH_EDITOR
		TWeakObjectPtr<UStaticMesh> PendingCompileMesh;
		FDelegateHandle PendingCompileHandle;
#endif
	};

	static_assert(!HasOverridesMaterialsMember<FDetachedPackedMeshBatchRenderState>, "FStaticMeshComponentHelper must resolve detached batch slots via GetOverrideMaterials");

	/**
	 * Lightweight body-instance owner for detached packed mesh physics bodies, supplying per-slot material lookup
	 * so physical material queries match loaded packed meshes even without a loaded verse::mesh_component.
	 */
	class FDetachedPackedMeshBodyInstanceOwner final : public IPhysicsBodyInstanceOwner
	{
	public:
		void SetContext(const FBodyInstance* InBodyTemplate, UBodySetup* InBodySetup, TArray<TWeakObjectPtr<UMaterialInterface>> InMaterials, const FTransform& InTransform)
		{
			BodyTemplate = InBodyTemplate;
			BodySetup = InBodySetup;
			Materials = MoveTemp(InMaterials);
			OwnerTransform = InTransform;
		}

		void SetTransform(const FTransform& InTransform) { OwnerTransform = InTransform; }
		void Reset()
		{
			BodyTemplate = nullptr;
			BodySetup = nullptr;
			Materials.Reset();
		}

		virtual bool IsStaticPhysics() const override { return true; }
		virtual bool IsMultiBodyOverlap() const override { return false; }
		virtual UObject* GetSourceObject() const override { return nullptr; }
		virtual UObject* GetSourceObjectOwner() const override { return nullptr; }
		virtual FTransform GetPhysicsOwnerTransform() const override { return OwnerTransform; }
		virtual FTransform GetPhysicsOwnerSocketTransform(FName InSocketName) const override { return FTransform::Identity; }
		virtual ECollisionChannel GetCollisionObjectType() const override { return BodyTemplate ? BodyTemplate->GetObjectType() : ECC_WorldStatic; }
		virtual ECollisionEnabled::Type GetCollisionEnabled() const override { return BodyTemplate ? BodyTemplate->GetCollisionEnabled() : ECollisionEnabled::NoCollision; }
		virtual UBodySetup* GetPhysicsBodySetup() const override { return BodySetup.Get(); }
		virtual ECollisionResponse GetCollisionResponseToChannel(ECollisionChannel Channel) const override { return BodyTemplate ? BodyTemplate->GetResponseToChannel(Channel) : ECR_Ignore; }
		virtual const FWalkableSlopeOverride& GetWalkableSlopeOverride() const override
		{
			static const FWalkableSlopeOverride DefaultOverride;
			return BodyTemplate ? BodyTemplate->GetWalkableSlopeOverride() : DefaultOverride;
		}
		virtual Chaos::FPhysicsObject* GetPhysicsObjectById(Chaos::FPhysicsObjectId Id) const override { return nullptr; }
		virtual bool IsPhysicsOwnerMovable() const override { return false; }
		virtual bool IsPhysicsOwnerSimulatingPhysics() const override { return false; }
		virtual FVector GetPhysicsOwnerVelocity() const override { return FVector::ZeroVector; }
		virtual UObject* GetPhysicsOwnerAttachmentRoot() const override { return nullptr; }
		virtual bool IsPhysicsObjectWorldGeometry() const override { return true; }
		virtual bool DoesSocketExistOnPhysicsOwner(FName InSocketName) const override { return false; }
		virtual TArray<Chaos::FPhysicsObject*> GetAllPhysicsObjects() const override { return {}; }
		virtual FBodyInstance* GetBodyInstance(FName BoneName = NAME_None, bool bGetWelded = true, int32 Index = INDEX_NONE) const override { return nullptr; }
		virtual UPhysicalMaterial* GetPhysicsMaterialOverride() const override { return BodyTemplate ? BodyTemplate->GetSimplePhysicalMaterial() : nullptr; }
		virtual UMaterialInterface* GetPhysicsMaterialBase() const override { return GetMaterial(0); }
		virtual int32 GetNumMaterials() const override { return Materials.Num(); }
		virtual UMaterialInterface* GetMaterial(int32 Index) const override { return Materials.IsValidIndex(Index) ? Materials[Index].Get() : nullptr; }

	private:
		const FBodyInstance* BodyTemplate = nullptr;
		TWeakObjectPtr<UBodySetup> BodySetup;
		TArray<TWeakObjectPtr<UMaterialInterface>> Materials;
		FTransform OwnerTransform = FTransform::Identity;
	};

	/**
	 * Static physics bodies for one FPackedMeshBatch of an unloaded entity.
	 */
	struct FDetachedPackedMeshBatchPhysicsState
	{
		FDetachedPackedMeshBatchPhysicsState() = default;
		~FDetachedPackedMeshBatchPhysicsState()
		{
			check(Bodies.IsEmpty());
		}

		void CreateBodies(const UPackedMesh& PackedMesh, const FPackedMeshBatch& Batch, TConstArrayView<TObjectPtr<UMaterialInterface>> ComponentOverrideMaterials, const FTransform& ComponentTransform, ECollisionEnabled::Type GatedCollisionEnabled, FPhysScene& PhysScene)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(FDetachedPackedMeshBatchPhysicsState::CreateBodies);
			check(IsInGameThread());
			check(Bodies.IsEmpty());

			AppliedComponentTransform = ComponentTransform;

			if (Batch.Mesh == nullptr || Batch.Mesh->IsCompiling())
			{
				return;
			}

			UBodySetup* Setup = Batch.Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup();
			if (Setup == nullptr || GatedCollisionEnabled == ECollisionEnabled::NoCollision || !DetachedPrivate::CanBodySetupMakeShapes(*Setup))
			{
				return;
			}

			const FBodyInstance& DescriptorBody = Batch.Descriptor.bUseDefaultCollision ? Setup->DefaultInstance : Batch.Descriptor.BodyInstance;
			BodyTemplate.CopyBodyInstancePropertiesFrom(&DescriptorBody);
			BodyTemplate.SetCollisionEnabled(GatedCollisionEnabled, /*bUpdatePhysicsFilterData=*/false);
			BodyTemplate.bAutoWeld = false;
			BodyTemplate.bSimulatePhysics = false;
			if (!BodyTemplate.GetOverrideWalkableSlopeOnInstance())
			{
				BodyTemplate.SetWalkableSlopeOverride(Setup->WalkableSlopeOverride, /*bNewOverideSetting=*/false);
			}

			TArray<TObjectPtr<UMaterialInterface>> ResolvedOverrideMaterials;
			DetachedPrivate::ResolveBatchMaterials(PackedMesh, Batch, ComponentOverrideMaterials, ResolvedOverrideMaterials);
			TArray<TWeakObjectPtr<UMaterialInterface>> EffectiveMaterials;
			EffectiveMaterials.Reserve(ResolvedOverrideMaterials.Num());
			for (int32 SlotIndex = 0; SlotIndex < ResolvedOverrideMaterials.Num(); ++SlotIndex)
			{
				UMaterialInterface* Material = ResolvedOverrideMaterials[SlotIndex].Get();
				if (Material == nullptr)
				{
					Material = Batch.Mesh->GetMaterial(SlotIndex);
				}
				EffectiveMaterials.Add(Material);
			}
			BodyOwner.SetContext(&BodyTemplate, Setup, MoveTemp(EffectiveMaterials), ComponentTransform);

			const int32 NumInstances = Batch.GetNumInstances();
			Bodies.SetNumZeroed(NumInstances);

			TArray<FBodyInstance*> LiveBodies;
			TArray<FTransform> Transforms;
			LiveBodies.Reserve(NumInstances);
			Transforms.Reserve(NumInstances);
			for (int32 InstanceIndex = 0; InstanceIndex < NumInstances; ++InstanceIndex)
			{
				const FTransform InstanceTransform = Batch.GetInstanceTransform(InstanceIndex) * ComponentTransform;
				if (InstanceTransform.GetScale3D().IsNearlyZero())
				{
					continue;
				}

				FBodyInstance* Body = new FBodyInstance;
				Body->CopyBodyInstancePropertiesFrom(&BodyTemplate);
				Body->InstanceBodyIndex = InstanceIndex;
				Body->bAutoWeld = false;
				Body->bSimulatePhysics = false;
				Bodies[InstanceIndex] = Body;
				LiveBodies.Add(Body);
				Transforms.Add(InstanceTransform);
			}

			if (LiveBodies.IsEmpty())
			{
				Bodies.Empty();
				BodyOwner.Reset();
				return;
			}

			FBodyInstance::InitStaticBodies(MoveTemp(LiveBodies), MoveTemp(Transforms), Setup, /*InComponent=*/nullptr, &PhysScene, &BodyOwner);

			NumBodies = 0;
			for (const FBodyInstance* Body : Bodies)
			{
				if (Body != nullptr && Body->IsValidBodyInstance())
				{
					++NumBodies;
				}
			}
			if (NumBodies == 0)
			{
				DestroyBodies(&PhysScene);
			}
		}

		void UpdateTransform(const UPackedMesh& PackedMesh, const FPackedMeshBatch& Batch, TConstArrayView<TObjectPtr<UMaterialInterface>> ComponentOverrideMaterials, const FTransform& ComponentTransform, ECollisionEnabled::Type GatedCollisionEnabled, FPhysScene& PhysScene)
		{
			if (ComponentTransform.Equals(AppliedComponentTransform, UE_KINDA_SMALL_NUMBER))
			{
				return;
			}

			if (!ComponentTransform.GetScale3D().Equals(AppliedComponentTransform.GetScale3D(), UE_KINDA_SMALL_NUMBER))
			{
				DestroyBodies(&PhysScene);
				CreateBodies(PackedMesh, Batch, ComponentOverrideMaterials, ComponentTransform, GatedCollisionEnabled, PhysScene);
				return;
			}

			AppliedComponentTransform = ComponentTransform;
			BodyOwner.SetTransform(ComponentTransform);
			const int32 NumInstances = FMath::Min(Bodies.Num(), Batch.GetNumInstances());
			for (int32 InstanceIndex = 0; InstanceIndex < NumInstances; ++InstanceIndex)
			{
				FBodyInstance* Body = Bodies[InstanceIndex];
				if (Body != nullptr && Body->IsValidBodyInstance())
				{
					const FTransform InstanceTransform = Batch.GetInstanceTransform(InstanceIndex) * ComponentTransform;
					Body->SetBodyTransform(InstanceTransform, ETeleportType::ResetPhysics);
				}
			}
		}

		void DestroyBodies(FPhysScene* PhysScene)
		{
			check(IsInGameThread());
			for (FBodyInstance*& Body : Bodies)
			{
				if (Body != nullptr)
				{
					if (PhysScene != nullptr && Body->IsValidBodyInstance())
					{
						Body->TermBody();
					}
					delete Body;
					Body = nullptr;
				}
			}
			Bodies.Empty();
			NumBodies = 0;
			BodyOwner.Reset();
		}

		int32 GetNumBodies() const { return NumBodies; }

	private:
		FBodyInstance BodyTemplate;
		FDetachedPackedMeshBodyInstanceOwner BodyOwner;
		TArray<FBodyInstance*> Bodies;
		FTransform AppliedComponentTransform = FTransform::Identity;
		int32 NumBodies = 0;
	};

	namespace DetachedPrivate
	{
		struct FRetiredDetachedRenderStates
		{
			TArray<TUniquePtr<FDetachedPackedMeshBatchRenderState>> States;
			FTSTicker::FDelegateHandle TickerHandle;
			bool bTickerRegistered = false;
			bool bShutDown = false;
		};

		static FRetiredDetachedRenderStates& GetRetiredStates()
		{
			static FRetiredDetachedRenderStates Retired;
			return Retired;
		}

		static bool TickRetiredStates(float DeltaTime)
		{
			ReleaseRetiredDetachedBatchRenderStates();
			FRetiredDetachedRenderStates& Retired = GetRetiredStates();
			if (!Retired.States.IsEmpty())
			{
				return true;
			}
			Retired.TickerHandle.Reset();
			Retired.bTickerRegistered = false;
			return false;
		}

		static void DeleteOrRetire(TUniquePtr<FDetachedPackedMeshBatchRenderState> RenderState)
		{
			check(IsInGameThread());
			if (!RenderState)
			{
				return;
			}

			RenderState->OnBatchMeshCompiled = nullptr;

			if (!RenderState->IsExposedToRenderingThread())
			{
				return;
			}

			FRetiredDetachedRenderStates& Retired = GetRetiredStates();
			if (Retired.bShutDown)
			{
				FlushRenderingCommands();
				return;
			}

			Retired.States.Add(MoveTemp(RenderState));
			if (!Retired.bTickerRegistered)
			{
				Retired.TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&TickRetiredStates));
				Retired.bTickerRegistered = true;
			}
		}
	} // namespace DetachedPrivate

	void ReleaseRetiredDetachedBatchRenderStates()
	{
		check(IsInGameThread());
		DetachedPrivate::GetRetiredStates().States.RemoveAllSwap([](const TUniquePtr<FDetachedPackedMeshBatchRenderState>& State)
		{
			return !State || !State->IsExposedToRenderingThread();
		});
	}

	void ShutdownRetiredDetachedBatchRenderStates()
	{
		check(IsInGameThread());
		DetachedPrivate::FRetiredDetachedRenderStates& Retired = DetachedPrivate::GetRetiredStates();
		if (Retired.bTickerRegistered)
		{
			FTSTicker::RemoveTicker(Retired.TickerHandle);
			Retired.TickerHandle.Reset();
			Retired.bTickerRegistered = false;
		}
		if (!Retired.States.IsEmpty())
		{
			FlushRenderingCommands();
			Retired.States.Empty();
		}
		Retired.bShutDown = true;
	}

	FDetachedPackedMeshInstance::FDetachedPackedMeshInstance(UWorld& InWorld, const FDetachedPackedMeshDesc& InDesc, const FTransform& InWorldTransform)
		: World(&InWorld)
		, PackedMesh(InDesc.PackedMesh.Get())
		, ComponentInputs(InDesc.ComponentInputs)
		, ComponentOverrideMaterials(InDesc.ComponentOverrideMaterials)
		, WorldTransform(InWorldTransform)
		, bCollidable(InDesc.bCollidable)
		, bQueryable(InDesc.bQueryable)
	{
	}

	FDetachedPackedMeshInstance::~FDetachedPackedMeshInstance()
	{
		RemoveFromWorld();
	}

	void FDetachedPackedMeshInstance::AddToWorld()
	{
		if (bAddedToWorld)
		{
			return;
		}

		UWorld* WorldPtr = World.Get();
		UPackedMesh* Mesh = PackedMesh.Get();
		if (WorldPtr == nullptr || Mesh == nullptr)
		{
			return;
		}

		bAddedToWorld = true;
		const int32 NumBatches = Mesh->Batches.Num();
		const bool bCreateRender = WorldPtr->Scene != nullptr && ShouldCreateRenderStates(WorldPtr->GetNetMode());
		FPhysScene* PhysScene = WorldPtr->GetPhysicsScene();

		if (bCreateRender)
		{
			RenderStates.Reserve(NumBatches);
			if (IConsoleVariable* DetailModeCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.DetailMode")))
			{
				DetailModeChangedHandle = DetailModeCVar->OnChangedDelegate().AddLambda([this](IConsoleVariable*)
				{
					RefreshDetailModeGates();
				});
			}
		}
		if (PhysScene != nullptr)
		{
			PhysicsStates.Reserve(NumBatches);
		}

		for (int32 BatchIndex = 0; BatchIndex < NumBatches; ++BatchIndex)
		{
			const FPackedMeshBatch& Batch = Mesh->Batches[BatchIndex];
			const bool bBatchMeshCompiling = Batch.Mesh != nullptr && Batch.Mesh->IsCompiling();

			if (PhysScene != nullptr)
			{
				TUniquePtr<FDetachedPackedMeshBatchPhysicsState> PhysicsState = MakeUnique<FDetachedPackedMeshBatchPhysicsState>();
				// Avoid querying BodySetup (which can synchronously stall to finish mesh compilation) while the part mesh is still compiling;
				// OnBatchMeshCompiled will create the bodies once compilation completes.
				if (!bBatchMeshCompiling || !bCreateRender)
				{
					const ECollisionEnabled::Type GatedCollisionEnabled = ComputeGatedCollisionEnabled(bCollidable, bQueryable, GetBatchDescriptorCollisionEnabled(Batch));
					PhysicsState->CreateBodies(*Mesh, Batch, ComponentOverrideMaterials, WorldTransform, GatedCollisionEnabled, *PhysScene);
				}
				PhysicsStates.Add(MoveTemp(PhysicsState));
			}

			if (bCreateRender)
			{
				TUniquePtr<FDetachedPackedMeshBatchRenderState> RenderState = MakeUnique<FDetachedPackedMeshBatchRenderState>(
					*WorldPtr, *Mesh, BatchIndex, ComponentInputs, ComponentOverrideMaterials, bCollidable, WorldTransform);
				RenderState->OnBatchMeshCompiled = [this](int32 CompiledBatchIndex)
				{
					UWorld* LiveWorld = World.Get();
					UPackedMesh* LiveMesh = PackedMesh.Get();
					FPhysScene* LivePhysScene = LiveWorld ? LiveWorld->GetPhysicsScene() : nullptr;
					if (LivePhysScene != nullptr && LiveMesh != nullptr && LiveMesh->Batches.IsValidIndex(CompiledBatchIndex) && PhysicsStates.IsValidIndex(CompiledBatchIndex) && PhysicsStates[CompiledBatchIndex])
					{
						if (PhysicsStates[CompiledBatchIndex]->GetNumBodies() == 0)
						{
							const FPackedMeshBatch& CompiledBatch = LiveMesh->Batches[CompiledBatchIndex];
							const ECollisionEnabled::Type CompiledCollision = ComputeGatedCollisionEnabled(bCollidable, bQueryable, GetBatchDescriptorCollisionEnabled(CompiledBatch));
							PhysicsStates[CompiledBatchIndex]->CreateBodies(*LiveMesh, CompiledBatch, ComponentOverrideMaterials, WorldTransform, CompiledCollision, *LivePhysScene);
						}
					}
				};
				RenderState->AddToScene();
				RenderStates.Add(MoveTemp(RenderState));
			}
		}
	}

	void FDetachedPackedMeshInstance::UpdateTransform(const FTransform& NewWorldTransform)
	{
		WorldTransform = NewWorldTransform;
		if (!bAddedToWorld)
		{
			return;
		}

		for (const TUniquePtr<FDetachedPackedMeshBatchRenderState>& RenderState : RenderStates)
		{
			if (RenderState)
			{
				RenderState->UpdateTransform(WorldTransform);
			}
		}

		UWorld* WorldPtr = World.Get();
		UPackedMesh* Mesh = PackedMesh.Get();
		FPhysScene* PhysScene = WorldPtr ? WorldPtr->GetPhysicsScene() : nullptr;
		if (PhysScene != nullptr && Mesh != nullptr)
		{
			const int32 NumBatches = FMath::Min(PhysicsStates.Num(), Mesh->Batches.Num());
			for (int32 BatchIndex = 0; BatchIndex < NumBatches; ++BatchIndex)
			{
				if (PhysicsStates[BatchIndex])
				{
					const FPackedMeshBatch& Batch = Mesh->Batches[BatchIndex];
					if (Batch.Mesh == nullptr || Batch.Mesh->IsCompiling())
					{
						continue;
					}
					const ECollisionEnabled::Type GatedCollisionEnabled = ComputeGatedCollisionEnabled(bCollidable, bQueryable, GetBatchDescriptorCollisionEnabled(Batch));
					PhysicsStates[BatchIndex]->UpdateTransform(*Mesh, Batch, ComponentOverrideMaterials, WorldTransform, GatedCollisionEnabled, *PhysScene);
				}
			}
		}
	}

	void FDetachedPackedMeshInstance::RemoveFromWorld()
	{
		if (!bAddedToWorld && RenderStates.IsEmpty() && PhysicsStates.IsEmpty())
		{
			return;
		}
		bAddedToWorld = false;

		if (DetailModeChangedHandle.IsValid())
		{
			if (IConsoleVariable* DetailModeCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.DetailMode")))
			{
				DetailModeCVar->OnChangedDelegate().Remove(DetailModeChangedHandle);
			}
			DetailModeChangedHandle.Reset();
		}

		for (TUniquePtr<FDetachedPackedMeshBatchRenderState>& RenderState : RenderStates)
		{
			if (RenderState)
			{
				RenderState->RemoveFromScene();
				DetachedPrivate::DeleteOrRetire(MoveTemp(RenderState));
			}
		}
		RenderStates.Empty();

		UWorld* WorldPtr = World.Get();
		FPhysScene* PhysScene = WorldPtr ? WorldPtr->GetPhysicsScene() : nullptr;
		for (TUniquePtr<FDetachedPackedMeshBatchPhysicsState>& PhysicsState : PhysicsStates)
		{
			if (PhysicsState)
			{
				PhysicsState->DestroyBodies(PhysScene);
			}
		}
		PhysicsStates.Empty();
	}

	void FDetachedPackedMeshInstance::RefreshDetailModeGates()
	{
		if (!bAddedToWorld)
		{
			return;
		}

		for (const TUniquePtr<FDetachedPackedMeshBatchRenderState>& RenderState : RenderStates)
		{
			if (RenderState)
			{
				RenderState->RefreshDetailModeGate();
			}
		}
	}

	int32 FDetachedPackedMeshInstance::GetNumActiveRenderStates() const
	{
		int32 Count = 0;
		for (const TUniquePtr<FDetachedPackedMeshBatchRenderState>& RenderState : RenderStates)
		{
			if (RenderState && RenderState->IsRenderStateCreated())
			{
				++Count;
			}
		}
		return Count;
	}

	int32 FDetachedPackedMeshInstance::GetNumPhysicsBodies() const
	{
		int32 Count = 0;
		for (const TUniquePtr<FDetachedPackedMeshBatchPhysicsState>& PhysicsState : PhysicsStates)
		{
			if (PhysicsState)
			{
				Count += PhysicsState->GetNumBodies();
			}
		}
		return Count;
	}

	void FDetachedPackedMeshInstance::GetPrimitiveSceneIds(TArray<FPrimitiveComponentId>& OutIds) const
	{
		OutIds.Reset();
		for (const TUniquePtr<FDetachedPackedMeshBatchRenderState>& RenderState : RenderStates)
		{
			if (RenderState && RenderState->IsRenderStateCreated())
			{
				OutIds.Add(RenderState->GetPrimitiveSceneId());
			}
		}
	}
}
