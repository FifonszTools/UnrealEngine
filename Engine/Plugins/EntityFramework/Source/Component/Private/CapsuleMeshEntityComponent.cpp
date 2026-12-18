// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CapsuleMeshEntityComponent.h"

#include "Engine/StaticMesh.h"
#include "Misc/App.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "MeshDescription.h"
#include "MeshEntityComponentImpl.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/BodySetup.h"
#include "Physics/VerseRigidBody.h"
#include "RHICommandList.h"
#include "RHIResources.h"
#include "RenderingThread.h"
#include "Rendering/PositionVertexBuffer.h"
#include "RenderingAvailable.h"
#include "SpatialMath/Vector3.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshEngineData.h"
#include "StaticMeshResources.h"

#include "SceneGraph.capsule_mesh_component.gen.ipp"

namespace verse
{
	CAPSULE_MESH_COMPONENT_IMPL();

	namespace
	{
		/** Floor on the generated radius. A zero radius collapses every ring onto the axis and the static mesh builder rejects the degenerate triangles. */
		constexpr float MinCapsuleRadius = 0.1f;
		
		/** Longitudinal segments of the generated capsule. */
		constexpr int32 CapsuleNumSides = 16;

		/** Latitude rings per hemispherical cap, excluding the pole. */
		constexpr int32 CapsuleNumCapRings = 4;

		/** Reference capsule dimension */
		constexpr float ReferenceRadius = 1.0f;
		constexpr float ReferenceHeight = 2.0f;

		/**
		 * Builds a Z-aligned capsule: two hemispherical caps of InRadius separated by a cylindrical
		 * mid-section of InHeight.
		 *
		 * The equator is deliberately duplicated - one ring belongs to the upper cap, one to the lower -
		 * so the mid-section is a true cylinder wall. A single shared equator ring would pinch into a cone
		 * as soon as InHeight became non-zero, which is the whole reason a scaled capsule asset cannot
		 * express this shape.
		 *
		 * V runs proportionally to meridian arc length, so texturing does not stretch when InHeight changes.
		 */
		void BuildCapsuleMeshDescription(
			float InRadius,
			float InHeight,
			int32 InNumSides,
			int32 InNumCapRings,
			FName InMaterialSlotName,
			FMeshDescription& OutMeshDescription)
		{
			const float Radius = FMath::Max(InRadius, MinCapsuleRadius);
			const float Height = FMath::Max(InHeight, 0.0);
			const float HalfHeight = Height * 0.5;
			const int32 NumSides = FMath::Max(InNumSides, 3);
			const int32 NumCapRings = FMath::Max(InNumCapRings, 1);

			// Pole, cap rings, duplicated equator, cap rings, pole.
			const int32 NumRows = 2 * NumCapRings + 2;

			// Meridian arc of one hemisphere, used to keep V proportional to surface distance.
			const float CapArcLength = 0.5f * UE_PI * Radius;
			const float TotalArcLength = 2.0 * CapArcLength + Height;

			struct FCapsuleRow
			{
				float RingRadius = 0.0;
				float RingZ = 0.0;
				float CapCenterZ = 0.0;
				float V = 0.0;
				bool bIsPole = false;
			};

			TArray<FCapsuleRow, TInlineAllocator<16>> Rows;
			Rows.SetNum(NumRows);

			for (int32 RowIndex = 0; RowIndex < NumRows; ++RowIndex)
			{
				FCapsuleRow& Row = Rows[RowIndex];

				const bool bUpperCap = RowIndex <= NumCapRings;
				Row.CapCenterZ = bUpperCap ? HalfHeight : -HalfHeight;

				// Latitude measured from the pole of this row's own cap, so both caps share one formula.
				const int32 RingFromPole = bUpperCap ? RowIndex : (NumRows - 1 - RowIndex);
				const float Phi = 0.5f * UE_PI * float(RingFromPole) / float(NumCapRings);

				const float CapOffset = Radius * FMath::Cos(Phi);
				Row.RingRadius = Radius * FMath::Sin(Phi);
				Row.RingZ = bUpperCap ? (Row.CapCenterZ + CapOffset) : (Row.CapCenterZ - CapOffset);
				Row.bIsPole = (RingFromPole == 0);

				const float ArcFromCapPole = Radius * Phi;
				Row.V = bUpperCap
					? (ArcFromCapPole / TotalArcLength)
					: ((CapArcLength + Height + (CapArcLength - ArcFromCapPole)) / TotalArcLength);
			}

			FStaticMeshAttributes Attributes(OutMeshDescription);
			Attributes.Register();

			TVertexAttributesRef<FVector3f> VertexPositions = Attributes.GetVertexPositions();
			TVertexInstanceAttributesRef<FVector3f> InstanceNormals = Attributes.GetVertexInstanceNormals();
			TVertexInstanceAttributesRef<FVector3f> InstanceTangents = Attributes.GetVertexInstanceTangents();
			TVertexInstanceAttributesRef<float> InstanceBinormalSigns = Attributes.GetVertexInstanceBinormalSigns();
			TVertexInstanceAttributesRef<FVector2f> InstanceUVs = Attributes.GetVertexInstanceUVs();
			InstanceUVs.SetNumChannels(1);

			// Pole rows own a single vertex; the slot layout stays rectangular so indexing needs no special case.
			OutMeshDescription.ReserveNewVertices(NumRows * NumSides);
			TArray<FVertexID> VertexIDs;
			VertexIDs.SetNum(NumRows * NumSides);

			for (int32 RowIndex = 0; RowIndex < NumRows; ++RowIndex)
			{
				const FCapsuleRow& Row = Rows[RowIndex];
				const int32 NumColumns = Row.bIsPole ? 1 : NumSides;

				for (int32 ColumnIndex = 0; ColumnIndex < NumColumns; ++ColumnIndex)
				{
					const float Angle = 2.0f * UE_PI * float(ColumnIndex) / float(NumSides);
					const FVertexID VertexID = OutMeshDescription.CreateVertex();
					VertexIDs[RowIndex * NumSides + ColumnIndex] = VertexID;
					VertexPositions[VertexID] = FVector3f(float(Row.RingRadius * FMath::Cos(Angle)), float(Row.RingRadius * FMath::Sin(Angle)), float(Row.RingZ));
				}
			}

			// The instance grid carries one extra column so the UV seam can close at U == 1 without
			// duplicating positions.
			const int32 NumInstanceColumns = NumSides + 1;
			OutMeshDescription.ReserveNewVertexInstances(NumRows * NumInstanceColumns);
			TArray<FVertexInstanceID> InstanceIDs;
			InstanceIDs.SetNum(NumRows * NumInstanceColumns);

			for (int32 RowIndex = 0; RowIndex < NumRows; ++RowIndex)
			{
				const FCapsuleRow& Row = Rows[RowIndex];
				const FVector3f CapCenter(0.0f, 0.0f, float(Row.CapCenterZ));

				for (int32 ColumnIndex = 0; ColumnIndex < NumInstanceColumns; ++ColumnIndex)
				{
					const int32 VertexColumn = Row.bIsPole ? 0 : (ColumnIndex % NumSides);
					const FVertexID VertexID = VertexIDs[RowIndex * NumSides + VertexColumn];

					const FVertexInstanceID InstanceID = OutMeshDescription.CreateVertexInstance(VertexID);
					InstanceIDs[RowIndex * NumInstanceColumns + ColumnIndex] = InstanceID;
					InstanceNormals[InstanceID] = (VertexPositions[VertexID] - CapCenter).GetSafeNormal();

					const float Angle = 2.0f * UE_PI * float(ColumnIndex) / float(NumSides);
					InstanceTangents[InstanceID] = FVector3f(float(-FMath::Sin(Angle)),float(FMath::Cos(Angle)),0.0f);
					InstanceBinormalSigns[InstanceID] = -1.0f;
					InstanceUVs.Set(InstanceID, 0, FVector2f(float(ColumnIndex) / float(NumSides), float(Row.V)));
				}
			}

			const FPolygonGroupID PolygonGroupID = OutMeshDescription.CreatePolygonGroup();
			Attributes.GetPolygonGroupMaterialSlotNames()[PolygonGroupID] = InMaterialSlotName;

			OutMeshDescription.ReserveNewTriangles(2 * NumSides * (NumRows - 1));

			for (int32 RowIndex = 0; RowIndex < NumRows - 1; ++RowIndex)
			{
				for (int32 ColumnIndex = 0; ColumnIndex < NumSides; ++ColumnIndex)
				{
					const FVertexInstanceID UpperLeft = InstanceIDs[RowIndex * NumInstanceColumns + ColumnIndex];
					const FVertexInstanceID UpperRight = InstanceIDs[RowIndex * NumInstanceColumns + ColumnIndex + 1];
					const FVertexInstanceID LowerLeft = InstanceIDs[(RowIndex + 1) * NumInstanceColumns + ColumnIndex];
					const FVertexInstanceID LowerRight = InstanceIDs[(RowIndex + 1) * NumInstanceColumns + ColumnIndex + 1];

					// Rows run from the top pole downwards, and columns advance anticlockwise about +Z, so the
					// orders below are clockwise seen from outside - the winding UE treats as front facing.
					if (Rows[RowIndex].bIsPole)
					{
						OutMeshDescription.CreateTriangle(PolygonGroupID, { UpperLeft, LowerRight, LowerLeft });
					}
					else if (Rows[RowIndex + 1].bIsPole)
					{
						OutMeshDescription.CreateTriangle(PolygonGroupID, { UpperLeft, UpperRight, LowerLeft });
					}
					else
					{
						OutMeshDescription.CreateTriangle(PolygonGroupID, { UpperLeft, UpperRight, LowerLeft });
						OutMeshDescription.CreateTriangle(PolygonGroupID, { UpperRight, LowerRight, LowerLeft });
					}
				}
			}
		}
	} // anonymous namespace

	void capsule_mesh_component::RebuildCapsuleGeometry()
	{
		// Generated before initialize, which calls GetUEAsset()
		GenerateCapsuleMesh();

		// Update geometry with the required dimensions
		AppliedRadius = -1.0f;
		AppliedHalfHeight = -1.0f;
		AppliedOffset = FVector3f::ZeroVector;
		ApplyCapsuleDimensions();

		if (FMeshEntityComponentImpl* MeshImpl = GetImplementationAs<FMeshEntityComponentImpl>())
		{
			MeshImpl->RecreateRenderState();
		}
	}

	void capsule_mesh_component::OnInitializedInternal()
	{
		RebuildCapsuleGeometry();
		Super::OnInitializedInternal();
	}

#if WITH_EDITOR
	UE::RenderCore::FOnRenderingAvailableRegistration capsule_mesh_component::RenderingAvailableRegistration(ERenderingAvailablePhase::Resources, &capsule_mesh_component::HandleRenderingAvailable);

	void capsule_mesh_component::HandleRenderingAvailable()
	{
		// StaticClass falls back to UObject while the Verse class is unbound, which the iterator would downcast.
		if (StaticClass() == UObject::StaticClass())
		{
			return;
		}

		UE::RenderCore::RedoForAllObjects<capsule_mesh_component>([](capsule_mesh_component& Component)
		{
			// The mesh object exists once the component initialized; the render data only if the process could render then.
			if (!Component.GeneratedMesh || Component.GeneratedMesh->GetRenderData())
			{
				return;
			}

			// The mesh took the default material when it was created, which can be the stand-in a host that could not render
			// installs, since replaced by the configured one. Also for an uninitialized component, whose mesh is reused as is
			// when it initializes again.
			for (FStaticMaterial& StaticMaterial : Component.GeneratedMesh->GetStaticMaterials())
			{
				if (StaticMaterial.MaterialSlotName == Component.GeneratedMaterialSlotName)
				{
					StaticMaterial.MaterialInterface = UMaterial::GetDefaultMaterial(MD_Surface);
				}
			}

			// An uninitialized component, such as one whose world components the host cleared, builds the render data when it
			// initializes again.
			if (!Component.IsInitialized())
			{
				return;
			}

			Component.RebuildCapsuleGeometry();
		});
	}
#endif // WITH_EDITOR

	UObject* capsule_mesh_component::GetUEAsset() const
	{
		return GeneratedMesh;
	}

	void capsule_mesh_component::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
	{
		Super::AddReferencedObjects(InThis, Collector);

		capsule_mesh_component* CapsuleMeshComponent = static_cast<capsule_mesh_component*>(InThis);
		check(CapsuleMeshComponent);
		Collector.AddReferencedObject(CapsuleMeshComponent->GeneratedMesh, CapsuleMeshComponent);
	}

	double capsule_mesh_component::GetRadius(Eaccessor)
	{
		return _Radius.Get();
	}

	void capsule_mesh_component::SetRadius(Eaccessor, double InRadius)
	{
		_Radius.Set(InRadius, this);
		ApplyCapsuleDimensions();
	}

	void capsule_mesh_component::OnRep__Radius()
	{
		ApplyCapsuleDimensions();
	}

	double capsule_mesh_component::GetHeight(Eaccessor)
	{
		return _Height.Get();
	}

	void capsule_mesh_component::SetHeight(Eaccessor, double InHeight)
	{
		_Height.Set(InHeight, this);
		ApplyCapsuleDimensions();
	}

	void capsule_mesh_component::OnRep__Height()
	{
		ApplyCapsuleDimensions();
	}

	void capsule_mesh_component::SetSize(double InRadius, double InHeight)
	{
		_Radius.Set(InRadius, this);
		_Height.Set(InHeight, this);
		ApplyCapsuleDimensions();
	}

	void capsule_mesh_component::OnOffsetModified()
	{
		ApplyCapsuleDimensions();
	}

	void capsule_mesh_component::OnRep__Offset()
	{
		ApplyCapsuleDimensions();
	}

	void capsule_mesh_component::GenerateCapsuleMesh()
	{
		// Generate capsule mesh object
		{
			if (!GeneratedMesh)
			{
				GeneratedMesh = NewObject<UStaticMesh>(this, NAME_None, RF_Transient);
				GeneratedMesh->NeverStream = true;
				GeneratedMaterialSlotName = GeneratedMesh->AddMaterial(UMaterial::GetDefaultMaterial(MD_Surface));
			}

			// Building render data initializes GPU resources, which asserts in headless cooked runs (dedicated server).
			// Collision does not depend on it; ApplyCapsuleDimensions authors an analytic sphyl.
			if (!FApp::CanEverRender())
			{
				return;
			}

			FMeshDescription MeshDescription;
			BuildCapsuleMeshDescription(ReferenceRadius, ReferenceHeight, CapsuleNumSides, CapsuleNumCapRings, GeneratedMaterialSlotName, MeshDescription);

			UStaticMesh::FBuildMeshDescriptionsParams BuildParams;
			BuildParams.bFastBuild = true;              // Mandatory in non-editor builds.
			BuildParams.bMarkPackageDirty = false;      // Transient object; there is no package to dirty.
			BuildParams.bCommitMeshDescription = false; // Editor-only source geometry is not wanted at runtime.
			BuildParams.bBuildSimpleCollision = false;  // RebuildCapsuleCollision authors an analytic sphyl instead.
			BuildParams.bAllowCpuAccess = true;         // Keeps the CPU-side position data, which the fast path rewrites.
			GeneratedMesh->BuildFromMeshDescriptions({ &MeshDescription }, BuildParams);
		}

		// Generate deformation data
		{
			VertexBases.Reset();
			FStaticMeshRenderData* RenderData = GeneratedMesh ? GeneratedMesh->GetRenderData() : nullptr;
			if (RenderData && !RenderData->LODResources.IsEmpty())
			{
				const FPositionVertexBuffer& PositionBuffer = RenderData->LODResources[0].VertexBuffers.PositionVertexBuffer;
				if (PositionBuffer.GetAllowCPUAccess())
				{
					const uint32 NumVertices = PositionBuffer.GetNumVertices();
					const float ReferenceHalfHeight = float(ReferenceHeight) * 0.5f;

					TArray<FVector4f> NewBases;
					NewBases.SetNum(NumVertices);
					for (uint32 VertexIndex = 0; VertexIndex < NumVertices; ++VertexIndex)
					{
						const FVector3f& Position = PositionBuffer.VertexPosition(VertexIndex);

						// ReferenceHeight is strictly positive, so no vertex sits on Z == 0 and the sign is unambiguous.
						const float CapSign = (Position.Z >= 0.0f) ? 1.0f : -1.0f;
						const FVector3f UnitDirection = (Position - FVector3f(0.0f, 0.0f, CapSign * ReferenceHalfHeight)) / float(ReferenceRadius);
						NewBases[VertexIndex] = FVector4f(UnitDirection, CapSign);
					}

					// Immutable deformation data. Can be read from render thread
					VertexBases = MakeShared<const TArray<FVector4f>>(MoveTemp(NewBases));
				}
			}
		}
	}

	void capsule_mesh_component::ApplyCapsuleDimensions()
	{
		if (!GeneratedMesh)
		{
			return;
		}

		const float Radius = float(FMath::Max(_Radius.Get(), MinCapsuleRadius));
		const float HalfHeight = float(FMath::Max(_Height.Get(), 0.0)) * 0.5f;

		// The generated geometry is centred on the local origin. 
		const FVector Offset = VerseSpatialMath::ToFVector(_Offset.Get());
		const FVector3f OffsetFloat(Offset);

		if (Radius == AppliedRadius && HalfHeight == AppliedHalfHeight && OffsetFloat == AppliedOffset)
		{
			return;
		}
		AppliedRadius = Radius;
		AppliedHalfHeight = HalfHeight;
		AppliedOffset = OffsetFloat;

		// Update collision. Independent of render data so it also runs headless (dedicated server).
		{
			GeneratedMesh->GetPartial<FStaticMeshEngineData>().CreateBodySetup();

			if (UBodySetup* BodySetup = GeneratedMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup())
			{
				FKSphylElem& SphylElem = BodySetup->AggGeom.SphylElems.IsEmpty() ? BodySetup->AggGeom.SphylElems.AddDefaulted_GetRef() : BodySetup->AggGeom.SphylElems[0];
				SphylElem.Radius = FMath::Max(_Radius.Get(), MinCapsuleRadius);
				SphylElem.Length = FMath::Max(_Height.Get(), 0.0);
				SphylElem.Center = Offset;
				BodySetup->CollisionTraceFlag = ECollisionTraceFlag::CTF_UseSimpleAsComplex;
				if (FVerseRigidBody* VerseRigidBody = GetVerseRigidBody())
				{
					VerseRigidBody->GetBodyInstance().UpdateBodyScale(GetTransform().GetScale3D(), /*bForceUpdate*/ true);
				}
			}
		}

		FStaticMeshRenderData* RenderData = GeneratedMesh->GetRenderData();

		// Update bound
		{
			const FVector BoxExtent(Radius, Radius, HalfHeight + Radius);
			const FBoxSphereBounds LocalBounds(Offset, BoxExtent, HalfHeight + Radius);
			if (RenderData)
			{
				RenderData->Bounds = LocalBounds;
				GeneratedMesh->CalculateExtendedBounds();
			}
			else
			{
				// Headless (dedicated server): CalculateExtendedBounds derives from render data, which is never built here.
				GeneratedMesh->SetExtendedBounds(LocalBounds);
			}
		}

		// The new size changes the capsule's collision shape and bounds
		SignalMeshChanged();

		if (!RenderData || RenderData->LODResources.IsEmpty() || !VertexBases.IsValid())
		{
			return;
		}

		FPositionVertexBuffer& PositionBuffer = RenderData->LODResources[0].VertexBuffers.PositionVertexBuffer;
		if (PositionBuffer.GetNumVertices() != static_cast<uint32>(VertexBases->Num()))
		{
			return;
		}

		// * Positions are computed on the render thread directly into the mapped buffer.
		// * VertexBufferRHI is read on the render thread: right after GenerateCapsuleMesh its init is only queued, so it is null here.
		// * PositionBuffer outlives the command: releasing GeneratedMesh's render data (destroy or rebuild) waits on a fence queued after it.
		FPositionVertexBuffer* PositionBufferPtr = &PositionBuffer;
		const uint32 Stride = PositionBuffer.GetStride();
		const uint32 BufferSize = PositionBuffer.GetNumVertices() * Stride;

		ENQUEUE_RENDER_COMMAND(FUpdateCapsulePositionBuffer)(
		[PositionBufferPtr, BufferSize, Stride, Bases = VertexBases, Radius, HalfHeight, OffsetFloat](FRHICommandListImmediate& RHICmdList)
		{
			FBufferRHIRef PositionBufferRHI = PositionBufferPtr->VertexBufferRHI;
			if (ensureMsgf(PositionBufferRHI, TEXT("Capsule position buffer has no RHI resource; capsule keeps its previous size.")))
			{
				uint8* DestData = static_cast<uint8*>(RHICmdList.LockBuffer(PositionBufferRHI, 0, BufferSize, RLM_WriteOnly));
				for (int32 VertexIndex = 0; VertexIndex < Bases->Num(); ++VertexIndex)
				{
					const FVector4f& Basis = (*Bases)[VertexIndex];
					const FVector3f UnitDirection = FVector3f(Basis);
					const float CapSign = Basis.W;
					*reinterpret_cast<FVector3f*>(DestData + VertexIndex * Stride) = UnitDirection * Radius + FVector3f(0.0f, 0.0f, CapSign * HalfHeight) + OffsetFloat;
				}
				RHICmdList.UnlockBuffer(PositionBufferRHI);
			}
		});

		// Pushes the new bounds through FScene::UpdatePrimitiveTransform rather than rebuilding the proxy.
		if (FMeshEntityComponentImpl* MeshImpl = GetImplementationAs<FMeshEntityComponentImpl>())
		{
			MeshImpl->UpdateRenderProxyTransform(0.0f);
		}

		// TODO:
		// * Raytracing geom
		// * LOD
	}
} // verse
