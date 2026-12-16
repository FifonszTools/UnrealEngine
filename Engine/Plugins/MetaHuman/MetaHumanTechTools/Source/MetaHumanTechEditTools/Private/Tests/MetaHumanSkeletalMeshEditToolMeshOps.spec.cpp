// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "MetaHumanSkeletalMeshEditTool.h"
#include "MetaHumanSkeletalMeshEditToolConfig.h"
#include "SkeletalMeshTool/SkeletalMeshToolInternal.h"
#include "SkeletalMeshEditToolTestUtils.h"

#include "MetaHumanMeshMerge.h"
#include "MetaHumanRigEvaluatedState.h"
#include "MetaHumanSkeletalMeshUtils.h"

#include "DNAReader.h"
#include "DNAAsset.h"
#include "DNAAssetUserData.h"
#include "DNAUtils.h"
#include "SkelMeshDNAUtils.h"
#include "dna/BinaryStreamWriter.h"
#include "trio/streams/MemoryStream.h"
#include "StaticMeshAttributes.h"
#include "SkeletalMeshAttributes.h"
#include "ReferenceSkeleton.h"
#include "BoneWeights.h"
#include "DNAToSkelMeshMap.h"

#include "Engine/SkeletalMesh.h"
#include "AnimationRuntime.h"
#include "Rendering/SkeletalMeshModel.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "MeshDescription.h"
#include "SkeletalMeshAttributes.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "PhysicsEngine/PhysicsConstraintTemplate.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "Misc/Guid.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtr.h"


BEGIN_DEFINE_SPEC(FMetaHumanSkeletalMeshEditToolMeshOpsSpec,
	"MetaHuman.TechTools.SkeletalMeshEditToolMeshOps",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

	using FFaceState = FMetaHumanCharacterIdentity::FState;
	using FBodyState = FMetaHumanCharacterBodyIdentity::FState;
	using FFixture = UE::MetaHuman::SkelMeshToolTest::FWorkingMeshFixture;

	// Set by the data-driven wrapper's BeforeEach. Null means the required MetaHuman content (or the
	// pristine mesh build) is unavailable, which that BeforeEach has already reported as an error.
	// Rows early-return on null.
	const UMetaHumanSkeletalMeshEditTool::FIdentityModels* SharedModels = nullptr;
	const UE::MetaHuman::SkelMeshToolTest::FPristineMeshes* PristineMeshes = nullptr;
	TSharedPtr<IDNAReader> PrivateBodyDna;

	// Comparison tolerances. 
	// "Untouched" means the op must not have written the channel at all, so the bytes are literally the same and zero tolerance is correct. 
	// "Restored" and "reproduced" go through a deterministic re-evaluation and get a small epsilon.
	static constexpr float UntouchedTolerance = 0.0f;
	static constexpr float RestoredTolerance = 1.0e-4f;
	static constexpr float RefPoseTolerance = 1.0e-6f;
	// Premise edits are driven a full centimeter, so anything under a millimeter is solver noise.
	static constexpr float ChangedTolerance = 1.0e-3f;

	// The asset merge pairs body:face LODs {0:1, 1:3, 2:5, 3:7}, so it needs face LODs up to 7 and body
	// LODs up to 3. The transient LOD0Only pairing needs only body LOD0 + face LOD1.
	static constexpr int32 MergeRequiredFaceLods = 8;
	static constexpr int32 MergeRequiredBodyLods = 4;

	// In-memory DNA fixtures keep skin-weight coverage independent of MetaHuman content/model loading.
	struct FNeckRemapDnaGeometry
	{
		TArray<dna::Position> Positions;
		TArray<dna::TextureCoordinate> UVs;
		TArray<dna::VertexLayout> Layouts;
		TArray<TArray<uint32>> Polygons;
	};

	// The face geometry is the combined geometry's five-vertex head prefix, in the same vertex order.
	static FNeckRemapDnaGeometry MakeNeckRemapGeometry(bool bInCombined)
	{
		FNeckRemapDnaGeometry Geometry;
		const FVector2f Coordinates[] = {
			{0.125f, 0.125f}, {0.375f, 0.125f}, {0.125f, 0.375f},
			{0.625f, 0.125f}, {0.625f, 0.375f}, {0.75f, 0.75f}, {0.875f, 0.875f}
		};
		const int32 VertexCount = bInCombined ? 7 : 5;
		Geometry.Positions.SetNum(VertexCount);
		Geometry.UVs.SetNum(VertexCount);
		Geometry.Layouts.SetNum(VertexCount);
		for (int32 Index = 0; Index < VertexCount; ++Index)
		{
			Geometry.Positions[Index] = {float(Index), float(Index + 10), float(Index + 20)};
			Geometry.UVs[Index] = {Coordinates[Index].X, Coordinates[Index].Y};
			Geometry.Layouts[Index] = {uint32(Index), uint32(Index), 0};
		}
		Geometry.Polygons = {{0, 1, 2}, {1, 3, 4, 2}};
		if (bInCombined)
		{
			// A body-crossing polygon with an extra head seam UV absent from the standalone face.
			Geometry.UVs.Add({0.9375f, 0.0625f});
			Geometry.Layouts.Add({0, 7, 0});
			Geometry.Polygons.Add({7, 5, 6});
		}
		return Geometry;
	}

	static TSharedPtr<IDNAReader> MakeNeckRemapReader(const FNeckRemapDnaGeometry& InGeometry, const TArray<FString>& InJointNames = TArray<FString>(),
		const TArray<TArray<float>>& InSkinWeights = TArray<TArray<float>>(),
		const TArray<TArray<uint16>>& InSkinWeightJointIndices = TArray<TArray<uint16>>(), uint16 InLODCount = 1)
	{
		trio::MemoryStream* Stream = trio::MemoryStream::create();
		dna::BinaryStreamWriter* Writer = dna::BinaryStreamWriter::create(Stream);
		Writer->setLODCount(InLODCount);
		Writer->setMeshName(0, "head_lod0_mesh");
		const uint16 MeshIndex = 0;
		Writer->setMeshIndices(0, &MeshIndex, 1);
		Writer->setLODMeshMapping(0, 0);
		for (uint16 LODIndex = 1; LODIndex < InLODCount; ++LODIndex)
		{
			const FString MeshName = FString::Printf(TEXT("head_lod%d_mesh"), LODIndex);
			Writer->setMeshName(LODIndex, TCHAR_TO_UTF8(*MeshName));
			Writer->setMeshIndices(LODIndex, &LODIndex, 1);
			Writer->setLODMeshMapping(LODIndex, LODIndex);
			Writer->setVertexPositions(LODIndex, InGeometry.Positions.GetData(), FMath::Max(1, InGeometry.Positions.Num() - int32(LODIndex)));
		}
		Writer->setVertexPositions(0, InGeometry.Positions.GetData(), InGeometry.Positions.Num());
		Writer->setVertexTextureCoordinates(0, InGeometry.UVs.GetData(), InGeometry.UVs.Num());
		const dna::Normal Normal = {0.0f, 0.0f, 1.0f};
		Writer->setVertexNormals(0, &Normal, 1);
		Writer->setVertexLayouts(0, InGeometry.Layouts.GetData(), InGeometry.Layouts.Num());
		for (int32 PolygonIndex = 0; PolygonIndex < InGeometry.Polygons.Num(); ++PolygonIndex)
		{
			const TArray<uint32>& Polygon = InGeometry.Polygons[PolygonIndex];
			Writer->setFaceVertexLayoutIndices(0, PolygonIndex, Polygon.GetData(), Polygon.Num());
		}
		for (int32 JointIndex = 0; JointIndex < InJointNames.Num(); ++JointIndex)
		{
			Writer->setJointName(JointIndex, TCHAR_TO_UTF8(*InJointNames[JointIndex]));
		}
		for (int32 VertexIndex = 0; VertexIndex < InSkinWeights.Num(); ++VertexIndex)
		{
			const TArray<float>& Weights = InSkinWeights[VertexIndex];
			const TArray<uint16>& JointIndices = InSkinWeightJointIndices[VertexIndex];
			check(Weights.Num() == JointIndices.Num());
			if (!Weights.IsEmpty())
			{
				Writer->setSkinWeightsValues(0, VertexIndex, Weights.GetData(), Weights.Num());
				Writer->setSkinWeightsJointIndices(0, VertexIndex, JointIndices.GetData(), JointIndices.Num());
			}
		}
		Writer->write();
		TArray<uint8> Buffer;
		Buffer.Append(reinterpret_cast<const uint8*>(Stream->mappedData()), int32(Stream->size()));
		dna::BinaryStreamWriter::destroy(Writer);
		trio::MemoryStream::destroy(Stream);
		return LoadDNAFromBuffer(&Buffer, FDNAConfig::Source());
	}

	static FMeshDescription MakeNeckRemapMesh(const FNeckRemapDnaGeometry& InCombined)
	{
		FMeshDescription Mesh;
		FStaticMeshAttributes Attributes(Mesh);
		Attributes.Register();
		TVertexAttributesRef<FVector3f> Positions = Attributes.GetVertexPositions();
		TVertexInstanceAttributesRef<FVector2f> UVs = Attributes.GetVertexInstanceUVs();
		UVs.SetNumChannels(1);
		TArray<FVertexID> Vertices;
		for (int32 Index = 0; Index < InCombined.Positions.Num(); ++Index)
		{
			// Sparse IDs deliberately differ from the iteration ordinals used as skin-weight rows.
			const FVertexID VertexID(3 + Index * 2);
			Mesh.CreateVertexWithID(VertexID);
			Positions[VertexID] = FVector3f(float(Index), float(Index * Index), 0.0f);
			Vertices.Add(VertexID);
		}
		const FPolygonGroupID Group = Mesh.CreatePolygonGroup();
		auto AddTriangle = [&](uint32 InA, uint32 InB, uint32 InC)
		{
			TArray<FVertexInstanceID> Instances;
			for (uint32 LayoutIndex : {InA, InB, InC})
			{
				const dna::VertexLayout& Layout = InCombined.Layouts[LayoutIndex];
				const FVertexInstanceID Instance = Mesh.CreateVertexInstance(Vertices[Layout.position]);
				const dna::TextureCoordinate& UV = InCombined.UVs[Layout.textureCoordinate];
				UVs.Set(Instance, 0, FVector2f(UV.u, 1.0f - UV.v));
				Instances.Add(Instance);
			}
			Mesh.CreateTriangle(Group, Instances);
		};
		for (const TArray<uint32>& Polygon : InCombined.Polygons)
		{
			for (int32 Index = 1; Index + 1 < Polygon.Num(); ++Index)
			{
				AddTriangle(Polygon[0], Polygon[Index], Polygon[Index + 1]);
			}
		}
		return Mesh;
	}

	struct FLOD0SkinWeightFixture
	{
		TStrongObjectPtr<USkeletalMesh> Mesh;
		TSharedPtr<IDNAReader> Dna;
		TSharedPtr<FDNAToSkelMeshMap> DnaMap;
	};

	static FLOD0SkinWeightFixture MakeLOD0SkinWeightFixture(const TArray<TArray<float>>& InSkinWeights,
		const TArray<TArray<uint16>>& InSkinWeightJointIndices, const TArray<FString>& InJointNames)
	{
		FLOD0SkinWeightFixture Fixture;
		const FNeckRemapDnaGeometry Geometry = MakeNeckRemapGeometry(true);
		Fixture.Dna = MakeNeckRemapReader(Geometry, InJointNames, InSkinWeights, InSkinWeightJointIndices);
		if (!Fixture.Dna.IsValid())
		{
			return Fixture;
		}

		Fixture.Mesh.Reset(NewObject<USkeletalMesh>(GetTransientPackage()));
		{
			FReferenceSkeletonModifier SkeletonModifier(Fixture.Mesh->GetRefSkeleton(), nullptr);
			SkeletonModifier.Add(FMeshBoneInfo(FName(TEXT("root")), TEXT("root"), INDEX_NONE), FTransform::Identity);
			SkeletonModifier.Add(FMeshBoneInfo(FName(TEXT("jointA")), TEXT("jointA"), 0), FTransform::Identity);
			SkeletonModifier.Add(FMeshBoneInfo(FName(TEXT("jointB")), TEXT("jointB"), 0), FTransform::Identity);
		}

		FSkeletalMeshModel* ImportedModel = Fixture.Mesh->GetImportedModel();
		if (!ImportedModel)
		{
			return Fixture;
		}
		FSkeletalMeshLODModel* LODModel = new FSkeletalMeshLODModel();
		ImportedModel->LODModels.Add(LODModel);
		LODModel->NumVertices = 2;
		LODModel->MeshToImportVertexMap = {0, 1};
		LODModel->MaxImportVertex = 1;
		FSkelMeshSection Section;
		Section.BaseVertexIndex = 0;
		Section.NumVertices = 2;
		Section.BoneMap.Add(0); // Both target bones are intentionally missing from the section map.
		Section.SoftVertices.SetNum(2);
		for (int32 VertexIndex = 0; VertexIndex < Section.SoftVertices.Num(); ++VertexIndex)
		{
			FSoftSkinVertex& Vertex = Section.SoftVertices[VertexIndex];
			FMemory::Memzero(&Vertex, sizeof(Vertex));
			Vertex.Position = FVector3f(float(VertexIndex + 1), float(VertexIndex + 2), float(VertexIndex + 3));
			Vertex.Color = FColor::Black; // Blue zero must not suppress the DNA write.
			Vertex.InfluenceBones[0] = 0;
			Vertex.InfluenceWeights[0] = 65535;
		}
		LODModel->Sections.Add(MoveTemp(Section));

		Fixture.DnaMap = MakeShared<FDNAToSkelMeshMap>();
		Fixture.DnaMap->InitBaseMesh(Fixture.Dna.Get(), Fixture.Mesh.Get());
		Fixture.DnaMap->MapJoints(Fixture.Dna.Get());
		return Fixture;
	}

	// Synthetic DNAs list only their head mesh in each LOD, which is what GetHeadMeshIndicesForSkinWeightUpdate resolves for them.
	static TArray<int32> GetSyntheticHeadMeshIndices(const IDNAReader& InDna)
	{
		TArray<int32> HeadMeshIndices;
		for (uint16 LODIndex = 0; LODIndex < InDna.GetLODCount(); ++LODIndex)
		{
			const TArrayView<const uint16> MeshIndices = InDna.GetMeshIndicesForLOD(LODIndex);
			HeadMeshIndices.Add(MeshIndices.IsEmpty() ? INDEX_NONE : int32(MeshIndices[0]));
		}
		return HeadMeshIndices;
	}

	// A copy of InDna with InLODCount LODs, where every LOD after LOD0 reuses LOD0's mesh list (a custom rig sharing mesh 0).
	static TSharedPtr<IDNAReader> MakeLODsSharingMesh0Reader(const IDNAReader& InDna, uint16 InLODCount)
	{
		trio::MemoryStream* Stream = trio::MemoryStream::create();
		dna::BinaryStreamWriter* Writer = dna::BinaryStreamWriter::create(Stream);
		Writer->setFrom(InDna.Unwrap());
		Writer->setLODCount(InLODCount);
		for (uint16 LODIndex = 1; LODIndex < InLODCount; ++LODIndex)
		{
			Writer->setLODMeshMapping(LODIndex, 0);
		}
		Writer->write();
		TArray<uint8> Buffer;
		Buffer.Append(reinterpret_cast<const uint8*>(Stream->mappedData()), int32(Stream->size()));
		dna::BinaryStreamWriter::destroy(Writer);
		trio::MemoryStream::destroy(Stream);
		return LoadDNAFromBuffer(&Buffer, FDNAConfig::Source());
	}

	// Adds a skeletal LOD1 that copies LOD0's sections and vertex mapping.
	static FSkeletalMeshLODModel* AddLOD1CopyOfLOD0(USkeletalMesh* InMesh, FDNAToSkelMeshMap& InOutDnaMap)
	{
		FSkeletalMeshModel* ImportedModel = InMesh->GetImportedModel();
		FSkeletalMeshLODModel* LOD1 = new FSkeletalMeshLODModel();
		LOD1->Sections = ImportedModel->LODModels[0].Sections;
		ImportedModel->LODModels.Add(LOD1);
		const TArray<int32> MeshMapping = InOutDnaMap.ImportVtxToDNAMeshIndex[0];
		const TArray<int32> VertexMapping = InOutDnaMap.ImportVtxToDNAVtxIndex[0];
		InOutDnaMap.ImportVtxToDNAMeshIndex.Add(MeshMapping);
		InOutDnaMap.ImportVtxToDNAVtxIndex.Add(VertexMapping);
		return LOD1;
	}

	static TStrongObjectPtr<USkeletalMesh> MakeCombinedSkinWeightMesh(const FNeckRemapDnaGeometry& InGeometry,
		const TArray<FName>& InAdditionalBoneNames, bool bInAddExtraInfluence = false)
	{
		TStrongObjectPtr<USkeletalMesh> Mesh(NewObject<USkeletalMesh>(GetTransientPackage()));
		FReferenceSkeletonModifier SkeletonModifier(Mesh->GetRefSkeleton(), nullptr);
		SkeletonModifier.Add(FMeshBoneInfo(FName(TEXT("root")), TEXT("root"), INDEX_NONE), FTransform::Identity);
		for (const FName BoneName : InAdditionalBoneNames)
		{
			SkeletonModifier.Add(FMeshBoneInfo(BoneName, BoneName.ToString(), 0), FTransform::Identity);
		}

		FMeshDescription MeshDescription = MakeNeckRemapMesh(InGeometry);
		FSkeletalMeshAttributes SkeletalAttributes(MeshDescription);
		SkeletalAttributes.Register();
		FSkinWeightsVertexAttributesRef SkinWeights = SkeletalAttributes.GetVertexSkinWeights();
		const int32 JointABone = Mesh->GetRefSkeleton().FindRawBoneIndex(FName(TEXT("jointA")));
		const int32 JointBBone = Mesh->GetRefSkeleton().FindRawBoneIndex(FName(TEXT("jointB")));
		const int32 ExtraBone = Mesh->GetRefSkeleton().FindRawBoneIndex(FName(TEXT("extra")));
		if (JointABone == INDEX_NONE || (bInAddExtraInfluence && ExtraBone == INDEX_NONE))
		{
			return TStrongObjectPtr<USkeletalMesh>();
		}

		UE::AnimationCore::FBoneWeightsSettings WeightSettings;
		WeightSettings.SetNormalizeType(UE::AnimationCore::EBoneWeightNormalizeType::Always);
		int32 Ordinal = 0;
		for (const FVertexID VertexID : MeshDescription.Vertices().GetElementIDs())
		{
			const float JointAWeight = 0.2f + 0.01f * Ordinal;
			TArray<UE::AnimationCore::FBoneWeight> Influences;
			if (bInAddExtraInfluence && Ordinal == 0)
			{
				Influences.Add(UE::AnimationCore::FBoneWeight(JointABone, JointAWeight * 0.8f));
				Influences.Add(UE::AnimationCore::FBoneWeight(JointBBone, (1.0f - JointAWeight) * 0.8f));
				Influences.Add(UE::AnimationCore::FBoneWeight(ExtraBone, 0.2f));
			}
			else if (JointBBone != INDEX_NONE)
			{
				Influences.Add(UE::AnimationCore::FBoneWeight(JointABone, JointAWeight));
				Influences.Add(UE::AnimationCore::FBoneWeight(JointBBone, 1.0f - JointAWeight));
			}
			else
			{
				Influences.Add(UE::AnimationCore::FBoneWeight(JointABone, 1.0f));
			}
			SkinWeights.Set(VertexID, UE::AnimationCore::FBoneWeights::Create(Influences, WeightSettings));
			++Ordinal;
		}

		Mesh->SetNumSourceModels(1);
		Mesh->CreateMeshDescription(0, MoveTemp(MeshDescription));
		return Mesh;
	}

	// Raw LOD0 mesh-order targets. Valid for snapshot coordinate-conversion and purity checks on any mesh with a
	// complete head prefix; it does not establish that the mesh head is in face-DNA order.
	bool ReadDirectNeckTargets(USkeletalMesh* InCombined, TArray<FVector3f>& OutTargets)
	{
		if (!SharedModels->FaceArchetypeDna.IsValid() || SharedModels->FaceArchetypeDna->GetMeshCount() == 0)
		{
			AddError(TEXT("The shared models carry no face archetype DNA mesh 0"));
			return false;
		}
		OutTargets = UE::MetaHuman::SkelMeshToolTest::ReadMeshDescriptionVertices(InCombined, 0);
		const uint32 HeadCount = SharedModels->FaceArchetypeDna->GetVertexPositionCount(0);
		if (HeadCount == 0 || HeadCount > uint32(OutTargets.Num()))
		{
			AddWarning(FString::Printf(TEXT("SKIPPED: the transient merged fixture has %d vertices, fewer than the %u-vertex face DNA head prefix. Snapshot assertions did not run."),
				OutTargets.Num(), HeadCount));
			return false;
		}
		return true;
	}

	/**
	 * Working face mesh normalized to the archetype state (see the normalization note in the header).
	 * On success OutBaselineLod0 holds the LOD0 vertices after reproducing OutState into the mesh.
	 * Reports through AddError and returns false when any piece cannot be built.
	 */
	bool PrepareFaceFixture(FFixture& OutFixture, TSharedPtr<FFaceState>& OutState, TArray<FVector3f>& OutBaselineLod0)
	{
		namespace SkelMeshToolTest = UE::MetaHuman::SkelMeshToolTest;

		OutFixture = SkelMeshToolTest::MakeWorkingMeshes(/*bInFace*/ true, /*bInBody*/ false);
		if (!OutFixture.HasFace())
		{
			AddError(TEXT("Failed to duplicate the pristine face mesh into a working fixture"));
			return false;
		}

		OutState = SkelMeshToolTest::RequireArchetypeFaceState(*this);
		if (!OutState.IsValid())
		{
			return false;
		}

		UE::MetaHuman::MeshOps::ReproduceFaceMesh(
			OutFixture.FaceMesh.Get(), OutFixture.FaceDnaMap, *OutState, OutState->Evaluate(), ELodUpdateOption::All, nullptr, nullptr);

		OutBaselineLod0 = SkelMeshToolTest::ReadLodModelVertices(OutFixture.FaceMesh.Get(), 0);
		if (OutBaselineLod0.IsEmpty())
		{
			AddError(TEXT("The normalized face mesh reported no LOD0 vertices"));
			return false;
		}
		return true;
	}

	/**
	 * Working body mesh normalized to the archetype state. The baseline pass uses
	 * bInUpdateDnaState=false so the mesh's DNA user data stays the pristine archetype. Several rows
	 * assert against exactly that.
	 */
	bool PrepareBodyFixture(FFixture& OutFixture, TSharedPtr<FBodyState>& OutState, TArray<FVector3f>& OutBaselineLod0)
	{
		namespace SkelMeshToolTest = UE::MetaHuman::SkelMeshToolTest;

		OutFixture = SkelMeshToolTest::MakeWorkingMeshes(/*bInFace*/ false, /*bInBody*/ true);
		if (!OutFixture.HasBody())
		{
			AddError(TEXT("Failed to duplicate the pristine body mesh into a working fixture"));
			return false;
		}

		OutState = SkelMeshToolTest::RequireArchetypeBodyState(*this);
		if (!OutState.IsValid())
		{
			return false;
		}
		if (!PrivateBodyDna.IsValid())
		{
			return false;
		}

		UE::MetaHuman::MeshOps::ReproduceBodyMesh(
			OutFixture.BodyMesh.Get(), OutFixture.BodyDnaMap.ToSharedRef(), *OutState, OutState->GetVerticesAndVertexNormals(),
			ELodUpdateOption::All, /*bInUpdateDnaState*/ false, nullptr, nullptr, PrivateBodyDna.ToSharedRef());

		OutBaselineLod0 = SkelMeshToolTest::ReadLodModelVertices(OutFixture.BodyMesh.Get(), 0);
		if (OutBaselineLod0.IsEmpty())
		{
			AddError(TEXT("The normalized body mesh reported no LOD0 vertices"));
			return false;
		}
		return true;
	}

	/**
	 * Private readers isolate meshes that use EDNACopyPolicy::Alias; shared ownership retains their data without UObject GC.
	 * StateToDna/BodyStateToDna only read the base and return independent readers, so those calls can share an archetype.
	 */
	TSharedPtr<IDNAReader> MakePrivateArchetypeDna(bool bInFace)
	{
		const TCHAR* What = bInFace ? TEXT("face") : TEXT("body");
		UMetaHumanSkeletalMeshEditTool::FIdentityModelInitParams Params;
		if (!UE::MetaHuman::SkelMeshToolTest::ResolveIdentityModelInitParams(Params))
		{
			AddError(FString::Printf(TEXT("Could not resolve the %s archetype DNA path for a private reader"), What));
			return nullptr;
		}
		const FString& DnaPath = bInFace ? Params.FaceArchetypeDnaPath : Params.BodyArchetypeDnaPath;
		if (DnaPath.IsEmpty())
		{
			AddError(FString::Printf(TEXT("Could not resolve the %s archetype DNA path for a private reader"), What));
			return nullptr;
		}

		TSharedPtr<IDNAReader> PrivateReader = ReadDNAFromFile(DnaPath, EDNADataLayer::All);
		if (!PrivateReader.IsValid())
		{
			AddError(FString::Printf(TEXT("Failed to read a private %s archetype DNA from '%s'"), What, *DnaPath));
			return nullptr;
		}
		return PrivateReader;
	}

	/**
	 * Archetype face state with gizmo 0 dragged +1cm in X. This is the premise edit of the face rows,
	 * and the drag shape every interactive face caller produces. Null (with an error) when the core rejects.
	 */
	TSharedPtr<FFaceState> MakeMovedFaceState(const FFaceState& InBase)
	{
		FVector3f OriginalPosition = FVector3f::ZeroVector;
		InBase.GetGizmoPosition(0, OriginalPosition);

		TSharedPtr<FFaceState> Moved = UE::MetaHuman::StateOps::SetGizmoPositionCore(
			InBase, 0, OriginalPosition + FVector3f(1.0f, 0.0f, 0.0f), /*bSymmetric*/ false, /*bEnforceBounds*/ false);
		if (!Moved.IsValid())
		{
			AddError(TEXT("SetGizmoPositionCore returned no state for the premise edit"));
		}
		return Moved;
	}

	/**
	 * Proves the premise that a modified state evaluates to different geometry than its base before any
	 * mesh assertion is drawn from it (a no-op fixture makes every row trivially green). InWhat is
	 * optional context appended to the premise label.
	 */
	bool AssertEvaluationsDiffer(const TCHAR* InWhat, const FMetaHumanRigEvaluatedState& InBase, const FMetaHumanRigEvaluatedState& InModified)
	{
		float MaxDelta = 0.0f;
		const bool bDiffer = UE::MetaHuman::SkelMeshToolTest::VerticesDiffer(InBase.Vertices, InModified.Vertices, ChangedTolerance, MaxDelta);
		const FString Context = (InWhat && *InWhat) ? FString::Printf(TEXT(" %s"), InWhat) : FString();
		TestTrue(FString::Printf(TEXT("PREMISE%s: the modified state evaluates to different vertices (max delta %f)"), *Context, MaxDelta), bDiffer);
		return bDiffer;
	}

	/**
	 * Working face and body fixture plus fresh archetype states: the shared preamble of the dual-mesh
	 * rows. Reports through AddError and returns false when any piece cannot be built.
	 */
	bool PrepareDualFixture(FFixture& OutFixture, TSharedPtr<FFaceState>& OutFaceState, TSharedPtr<FBodyState>& OutBodyState)
	{
		namespace SkelMeshToolTest = UE::MetaHuman::SkelMeshToolTest;

		OutFixture = SkelMeshToolTest::MakeWorkingMeshes(/*bInFace*/ true, /*bInBody*/ true);
		if (!OutFixture.HasFace() || !OutFixture.HasBody())
		{
			AddError(TEXT("Failed to build the working mesh fixture"));
			return false;
		}

		OutFaceState = SkelMeshToolTest::RequireArchetypeFaceState(*this);
		OutBodyState = SkelMeshToolTest::RequireArchetypeBodyState(*this);
		return OutFaceState.IsValid() && OutBodyState.IsValid();
	}

	/**
	 * Strips the DNA user data from InMesh and asserts it is gone. DNA travels as UDNAAssetUserData (the
	 * UDNA wrapper) with UDNAAsset as the legacy fallback inside GetDNAReader, so both are removed.
	 * Whichever one the importer attached, the premise must hold.
	 */
	bool StripDnaUserData(USkeletalMesh* InMesh)
	{
		InMesh->RemoveUserDataOfClass(UDNAAssetUserData::StaticClass());
		InMesh->RemoveUserDataOfClass(UDNAAsset::StaticClass());
		return TestFalse(TEXT("the DNA user data is gone"), USkelMeshDNAUtils::GetDNAReader(InMesh).IsValid());
	}

	/** LOD-model vertex baselines for every LOD above 0, indexed [LodIndex - 1]. */
	TArray<TArray<FVector3f>> ReadUpperLodBaselines(USkeletalMesh* InMesh)
	{
		TArray<TArray<FVector3f>> Baselines;
		const int32 LodCount = InMesh->GetLODNum();
		Baselines.Reserve(FMath::Max(LodCount - 1, 0));
		for (int32 LodIndex = 1; LodIndex < LodCount; ++LodIndex)
		{
			Baselines.Add(UE::MetaHuman::SkelMeshToolTest::ReadLodModelVertices(InMesh, LodIndex));
		}
		return Baselines;
	}

	/** The minimal physics asset the physics rows drive, built around a bone the state reports volumes for. */
	struct FPhysicsFixture
	{
		// The strong pointer retains the asset; its UPROPERTY arrays retain subobjects used through raw pointers.
		
		TStrongObjectPtr<UPhysicsAsset> PhysicsAsset;
		USkeletalBodySetup* BodySetup = nullptr;
		UPhysicsConstraintTemplate* UserConstraint = nullptr;
		UPhysicsConstraintTemplate* UserConstraint0 = nullptr;
		UPhysicsConstraintTemplate* RegularConstraint = nullptr;
		FName VolumeBone;
		TArray<PhysicsBodyVolume> Volumes;
	};

	/**
	 * Builds the minimal physics asset: one sphyl, which claims volume 0, and two boxes. A second
	 * volume, if the state provides one, continues into the boxes at index 0; volumes fill the sphyls
	 * first, then the boxes. Also adds the two name-exempt user constraints and one regular constraint
	 * seeded with a deliberately wrong frame, so the snap is observable. The fixture is built around a
	 * bone the state reports volumes for, so a row cannot pass vacuously against a bone the state
	 * ignores (a premise assertion). Reports a warning-skip and returns false when no such bone exists.
	 *
	 * UpdatePhysicsAssetFromBodyState warns once per volume that exceeds the element capacity, so the
	 * expected-message count is registered here as InUpdatePassCount * excess.
	 */
	bool BuildPhysicsFixture(USkeletalMesh* InBodyMesh, const FBodyState& InState, int32 InUpdatePassCount, FPhysicsFixture& OutFixture)
	{
		OutFixture = FPhysicsFixture();
		for (const FMeshBoneInfo& BoneInfo : InBodyMesh->GetRefSkeleton().GetRawRefBoneInfo())
		{
			OutFixture.Volumes = InState.GetPhysicsBodyVolumes(BoneInfo.Name);
			if (!OutFixture.Volumes.IsEmpty())
			{
				OutFixture.VolumeBone = BoneInfo.Name;
				break;
			}
		}
		if (OutFixture.VolumeBone.IsNone())
		{
			AddWarning(TEXT("SKIPPED: the body state reports physics volumes for no skeleton bone; the physics rows cannot run."));
			return false;
		}
		AddInfo(FString::Printf(TEXT("Physics fixture bone '%s' with %d volume(s)"), *OutFixture.VolumeBone.ToString(), OutFixture.Volumes.Num()));

		OutFixture.PhysicsAsset.Reset(NewObject<UPhysicsAsset>(GetTransientPackage()));
		OutFixture.BodySetup = NewObject<USkeletalBodySetup>(OutFixture.PhysicsAsset.Get());
		OutFixture.BodySetup->BoneName = OutFixture.VolumeBone;
		FKSphylElem Sphyl;
		Sphyl.Radius = 1.0f;
		Sphyl.Length = 5.0f;
		OutFixture.BodySetup->AggGeom.SphylElems.Add(Sphyl);
		OutFixture.BodySetup->AggGeom.BoxElems.Add(FKBoxElem(1.0f));
		OutFixture.BodySetup->AggGeom.BoxElems.Add(FKBoxElem(1.0f));
		OutFixture.PhysicsAsset->SkeletalBodySetups.Add(OutFixture.BodySetup);

		// The exemption gates on two names. Both are present, so a regression dropping either is caught.
		OutFixture.UserConstraint = NewObject<UPhysicsConstraintTemplate>(OutFixture.PhysicsAsset.Get());
		OutFixture.UserConstraint->DefaultInstance.JointName = TEXT("UserConstraint");
		OutFixture.UserConstraint->DefaultInstance.SetRefPosition(EConstraintFrame::Frame1, FVector(1.0, 2.0, 3.0));
		OutFixture.PhysicsAsset->ConstraintSetup.Add(OutFixture.UserConstraint);

		OutFixture.UserConstraint0 = NewObject<UPhysicsConstraintTemplate>(OutFixture.PhysicsAsset.Get());
		OutFixture.UserConstraint0->DefaultInstance.JointName = TEXT("UserConstraint_0");
		OutFixture.UserConstraint0->DefaultInstance.SetRefPosition(EConstraintFrame::Frame1, FVector(7.0, 8.0, 9.0));
		OutFixture.PhysicsAsset->ConstraintSetup.Add(OutFixture.UserConstraint0);

		// A deliberately wrong ref position: the snap must overwrite it. Without this seed, the "regular
		// constraints get snapped" half of the exemption contract is unobservable. A guard that
		// exempted every constraint would pass the user-constraint checks alone.
		OutFixture.RegularConstraint = NewObject<UPhysicsConstraintTemplate>(OutFixture.PhysicsAsset.Get());
		OutFixture.RegularConstraint->DefaultInstance.JointName = OutFixture.VolumeBone;
		OutFixture.RegularConstraint->DefaultInstance.ConstraintBone1 = OutFixture.VolumeBone;
		OutFixture.RegularConstraint->DefaultInstance.ConstraintBone2 = OutFixture.VolumeBone;
		OutFixture.RegularConstraint->DefaultInstance.SetRefPosition(EConstraintFrame::Frame1, FVector(4.0, 5.0, 6.0));
		OutFixture.PhysicsAsset->ConstraintSetup.Add(OutFixture.RegularConstraint);

		const int32 ElementCapacity = OutFixture.BodySetup->AggGeom.SphylElems.Num() + OutFixture.BodySetup->AggGeom.BoxElems.Num();
		if (OutFixture.Volumes.Num() > ElementCapacity)
		{
			AddExpectedMessage(TEXT("has no sphyl/box element to receive it"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains,
				InUpdatePassCount * (OutFixture.Volumes.Num() - ElementCapacity));
			AddInfo(FString::Printf(TEXT("%d volume(s) for '%s' exceed the fixture's %d elements and are skipped with a warning each."),
				OutFixture.Volumes.Num() - ElementCapacity, *OutFixture.VolumeBone.ToString(), ElementCapacity));
		}
		return true;
	}

END_DEFINE_SPEC(FMetaHumanSkeletalMeshEditToolMeshOpsSpec)

void FMetaHumanSkeletalMeshEditToolMeshOpsSpec::Define()
{
	// Function-scope using directives: unity-build safe. Never put them at file scope.
	using namespace UE::MetaHuman;

	Describe(TEXT("Combined mesh skin-weight extraction (synthetic DNA and mesh)"), [this]()
	{
		It(TEXT("Extracts separate source LODs for paired face LODs and rejects incomplete later LODs"), [this]()
		{
			const TSharedPtr<IDNAReader> Combined = MakeNeckRemapReader(MakeNeckRemapGeometry(true), {TEXT("jointA"), TEXT("jointB")});
			const TSharedPtr<IDNAReader> Face = MakeNeckRemapReader(MakeNeckRemapGeometry(false), {}, {}, {}, 4);
			const TStrongObjectPtr<USkeletalMesh> MeshOwner = MakeCombinedSkinWeightMesh(MakeNeckRemapGeometry(true), {TEXT("jointB"), TEXT("jointA")});
			USkeletalMesh* Mesh = MeshOwner.Get();
			if (!TestValid(TEXT("Combined DNA"), Combined) || !TestValid(TEXT("Four-LOD face DNA"), Face)
				|| !TestNotNull(TEXT("Combined mesh"), Mesh))
			{
				return;
			}

			TArray<TPair<int32, TArray<FFloatTriplet>>> OutWeights;
			OutWeights.Emplace(123, TArray<FFloatTriplet>());
			AddExpectedMessage(TEXT("has no LOD1 mesh description"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			TestFalse(TEXT("Four face LODs require two source LODs"),
				MeshOps::BuildCombinedSkinWeightsFromMesh(Mesh, *Combined, *Face, GetSyntheticHeadMeshIndices(*Face), OutWeights));
			TestTrue(TEXT("Missing later source LOD clears all output"), OutWeights.IsEmpty());

			FMeshDescription LowerLOD = MakeNeckRemapMesh(MakeNeckRemapGeometry(false));
			FSkeletalMeshAttributes Attributes(LowerLOD);
			Attributes.Register();
			FSkinWeightsVertexAttributesRef SkinWeights = Attributes.GetVertexSkinWeights();
			const FBoneIndexType JointBBone = Mesh->GetRefSkeleton().FindRawBoneIndex(FName(TEXT("jointB")));
			for (FVertexID VertexID : LowerLOD.Vertices().GetElementIDs())
			{
				const UE::AnimationCore::FBoneWeight Influence(JointBBone, 1.0f);
				SkinWeights.Set(VertexID, UE::AnimationCore::FBoneWeights::Create(MakeArrayView(&Influence, 1)));
			}
			Mesh->SetNumSourceModels(2);
			Mesh->CreateMeshDescription(1, MoveTemp(LowerLOD));
			TestTrue(TEXT("Both source LODs are extracted"),
				MeshOps::BuildCombinedSkinWeightsFromMesh(Mesh, *Combined, *Face, GetSyntheticHeadMeshIndices(*Face), OutWeights));
			if (!TestEqual(TEXT("Four face LODs consume two source blocks, not four"), OutWeights.Num(), 2))
			{
				return;
			}
			TestEqual(TEXT("LOD0 preserves all head and body rows"), OutWeights[0].Key, 7);
			TestEqual(TEXT("LOD1 uses its own vertex count"), OutWeights[1].Key, 5);
			TestEqual(TEXT("LOD1 has one influence per vertex"), OutWeights[1].Value.Num(), 5);
			for (int32 Row = 0; Row < OutWeights[1].Value.Num(); ++Row)
			{
				TestEqual(TEXT("Sparse IDs become contiguous LOD-local rows"), OutWeights[1].Value[Row].Row, Row);
				TestEqual(TEXT("JointB maps by name into DNA column 1"), OutWeights[1].Value[Row].Col, 1);
				TestEqual(TEXT("LOD1 uses its own weights"), OutWeights[1].Value[Row].Value, 1.0f);
			}

			const TSharedPtr<IDNAReader> ThreeLODFace = MakeNeckRemapReader(MakeNeckRemapGeometry(false), {}, {}, {}, 3);
			if (!TestValid(TEXT("Three-LOD face DNA"), ThreeLODFace))
			{
				return;
			}
			TestTrue(TEXT("Odd face LOD counts round up to the required source count"),
				MeshOps::BuildCombinedSkinWeightsFromMesh(Mesh, *Combined, *ThreeLODFace, GetSyntheticHeadMeshIndices(*ThreeLODFace), OutWeights));
			TestEqual(TEXT("Three face LODs still require two source blocks"), OutWeights.Num(), 2);

			const TSharedPtr<IDNAReader> TwoLODFace = MakeNeckRemapReader(MakeNeckRemapGeometry(false), {}, {}, {}, 2);
			if (!TestValid(TEXT("Two-LOD face DNA"), TwoLODFace))
			{
				return;
			}
			TestTrue(TEXT("Extra source LODs do not add matrices Titan does not expect"),
				MeshOps::BuildCombinedSkinWeightsFromMesh(Mesh, *Combined, *TwoLODFace, GetSyntheticHeadMeshIndices(*TwoLODFace), OutWeights));
			TestEqual(TEXT("Two face LODs require just one source block"), OutWeights.Num(), 1);

			// Face LOD2 has three head vertices, not the five at face LOD0.
			FMeshDescription ShortLOD;
			FSkeletalMeshAttributes ShortAttributes(ShortLOD);
			ShortAttributes.Register();
			ShortLOD.CreateVertex();
			ShortLOD.CreateVertex();
			Mesh->CreateMeshDescription(1, MoveTemp(ShortLOD));
			AddExpectedMessage(TEXT("LOD1: the mesh has 2 vertices but must contain the entire nonempty face DNA head prefix"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			TestFalse(TEXT("A short later head prefix rejects extraction"),
				MeshOps::BuildCombinedSkinWeightsFromMesh(Mesh, *Combined, *Face, GetSyntheticHeadMeshIndices(*Face), OutWeights));
			TestTrue(TEXT("Invalid later prefix clears all output"), OutWeights.IsEmpty());
		});

		It(TEXT("Uses mesh iteration ordinals as rows, maps mesh bones to DNA columns by name, preserves body rows, drops non-DNA head influence, and leaves source unchanged"), [this]()
		{
			const FNeckRemapDnaGeometry CombinedGeometry = MakeNeckRemapGeometry(true);
			const FNeckRemapDnaGeometry FaceGeometry = MakeNeckRemapGeometry(false);
			const TArray<FString> JointNames = {TEXT("jointA"), TEXT("jointB")};
			const TSharedPtr<IDNAReader> Combined = MakeNeckRemapReader(CombinedGeometry, JointNames);
			const TSharedPtr<IDNAReader> Face = MakeNeckRemapReader(FaceGeometry);
			if (!TestValid(TEXT("Combined DNA with joint names"), Combined) || !TestValid(TEXT("Face DNA"), Face))
			{
				return;
			}

			const TArray<FName> MeshBoneNames = {FName(TEXT("jointB")), FName(TEXT("jointA")), FName(TEXT("extra"))};
			const TStrongObjectPtr<USkeletalMesh> MeshOwner = MakeCombinedSkinWeightMesh(CombinedGeometry, MeshBoneNames, /*bInAddExtraInfluence*/ true);
			USkeletalMesh* Mesh = MeshOwner.Get();
			if (!TestNotNull(TEXT("Synthetic combined skeletal mesh"), Mesh))
			{
				return;
			}
			const FMeshDescription* MeshDescription = Mesh->GetMeshDescription(0);
			if (!TestNotNull(TEXT("Synthetic LOD0 mesh description"), MeshDescription))
			{
				return;
			}
			{
				// Premise: rows must come from iteration ordinals, so the fixture's vertex IDs must not equal them.
				int32 IdOrdinal = 0;
				for (const FVertexID VertexID : MeshDescription->Vertices().GetElementIDs())
				{
					TestEqual(TEXT("Fixture vertex IDs are sparse"), VertexID.GetValue(), 3 + IdOrdinal * 2);
					++IdOrdinal;
				}
			}

			const FReferenceSkeleton& RefSkeleton = Mesh->GetRefSkeleton();
			TestEqual(TEXT("Mesh stores jointB before jointA"), RefSkeleton.FindRawBoneIndex(FName(TEXT("jointB"))), 1);
			TestEqual(TEXT("Mesh stores jointA after jointB"), RefSkeleton.FindRawBoneIndex(FName(TEXT("jointA"))), 2);

			TArray<TArray<int32>> SourceWeights;
			TArray<FVector3f> SourcePositions;
			{
				FSkeletalMeshConstAttributes Attributes(*MeshDescription);
				const FSkinWeightsVertexAttributesConstRef Weights = Attributes.GetVertexSkinWeights();
				const TVertexAttributesConstRef<FVector3f> Positions = Attributes.GetVertexPositions();
				for (const FVertexID VertexID : MeshDescription->Vertices().GetElementIDs())
				{
					SourcePositions.Add(Positions[VertexID]);
					TArray<int32> PackedWeights;
					for (const UE::AnimationCore::FBoneWeight Weight : Weights.Get(VertexID))
					{
						PackedWeights.Add(Weight.GetBoneIndex());
						PackedWeights.Add(Weight.GetRawWeight());
					}
					SourceWeights.Add(MoveTemp(PackedWeights));
				}
			}

			AddExpectedMessage(TEXT("has 1 head influences on bones outside the combined DNA"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			TArray<TPair<int32, TArray<FFloatTriplet>>> OutWeights;
			TestTrue(TEXT("Skin weights are extracted in mesh iteration order"),
				MeshOps::BuildCombinedSkinWeightsFromMesh(Mesh, *Combined, *Face, GetSyntheticHeadMeshIndices(*Face), OutWeights));
			TestEqual(TEXT("One LOD0 weight block is returned"), OutWeights.Num(), 1);
			if (OutWeights.Num() != 1)
			{
				return;
			}
			TestEqual(TEXT("Weight block row count includes all head and body vertices"), OutWeights[0].Key, 7);
			const TArray<FFloatTriplet>& Triplets = OutWeights[0].Value;
			TestEqual(TEXT("Both DNA influences remain on each of seven vertices after dropping the extra influence"), Triplets.Num(), 14);

			for (int32 SourceOrdinal = 0; SourceOrdinal < 7; ++SourceOrdinal)
			{
				const int32 ExpectedRow = SourceOrdinal;
				const float JointAWeight = (0.2f + 0.01f * SourceOrdinal) * (SourceOrdinal == 0 ? 0.8f : 1.0f);
				const float JointBWeight = (0.8f - 0.01f * SourceOrdinal) * (SourceOrdinal == 0 ? 0.8f : 1.0f);
				bool bFoundJointA = false;
				bool bFoundJointB = false;
				for (const FFloatTriplet& Triplet : Triplets)
				{
					if (Triplet.Row != ExpectedRow)
					{
						continue;
					}
					if (Triplet.Col == 0)
					{
						bFoundJointA = true;
						TestTrue(FString::Printf(TEXT("Row %d maps the mesh's jointA column to DNA jointA"), ExpectedRow),
							FMath::IsNearlyEqual(Triplet.Value, JointAWeight, 0.001f));
					}
					else if (Triplet.Col == 1)
					{
						bFoundJointB = true;
						TestTrue(FString::Printf(TEXT("Row %d maps the mesh's jointB column to DNA jointB"), ExpectedRow),
							FMath::IsNearlyEqual(Triplet.Value, JointBWeight, 0.001f));
					}
				}
				TestTrue(FString::Printf(TEXT("Row %d retains a jointA influence"), ExpectedRow), bFoundJointA);
				TestTrue(FString::Printf(TEXT("Row %d retains a jointB influence"), ExpectedRow), bFoundJointB);
			}

			{
				FSkeletalMeshConstAttributes Attributes(*MeshDescription);
				const FSkinWeightsVertexAttributesConstRef Weights = Attributes.GetVertexSkinWeights();
				const TVertexAttributesConstRef<FVector3f> Positions = Attributes.GetVertexPositions();
				int32 Ordinal = 0;
				for (const FVertexID VertexID : MeshDescription->Vertices().GetElementIDs())
				{
					TestTrue(TEXT("Extraction does not modify source mesh positions"), Positions[VertexID] == SourcePositions[Ordinal]);
					TArray<int32> PackedWeights;
					for (const UE::AnimationCore::FBoneWeight Weight : Weights.Get(VertexID))
					{
						PackedWeights.Add(Weight.GetBoneIndex());
						PackedWeights.Add(Weight.GetRawWeight());
					}
					TestTrue(TEXT("Extraction does not modify source mesh skin weights"), PackedWeights == SourceWeights[Ordinal]);
					++Ordinal;
				}
			}
		});

		It(TEXT("Rejects a DNA joint that is absent from the mesh skeleton and clears output"), [this]()
		{
			const FNeckRemapDnaGeometry Geometry = MakeNeckRemapGeometry(true);
			const TArray<FString> JointNames = {TEXT("jointA"), TEXT("jointB")};
			const TSharedPtr<IDNAReader> Combined = MakeNeckRemapReader(Geometry, JointNames);
			const TSharedPtr<IDNAReader> Face = MakeNeckRemapReader(MakeNeckRemapGeometry(false));
			if (!TestValid(TEXT("Combined DNA"), Combined) || !TestValid(TEXT("Face DNA"), Face))
			{
				return;
			}
			const TStrongObjectPtr<USkeletalMesh> MeshOwner = MakeCombinedSkinWeightMesh(Geometry, {FName(TEXT("jointA"))});
			USkeletalMesh* Mesh = MeshOwner.Get();
			if (!TestNotNull(TEXT("Mesh missing jointB"), Mesh))
			{
				return;
			}

			AddExpectedMessage(TEXT("DNA joint 1 \\(jointB\\) has no mesh bone"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			TArray<TPair<int32, TArray<FFloatTriplet>>> OutWeights;
			OutWeights.Emplace(123, TArray<FFloatTriplet>());
			TestFalse(TEXT("Missing DNA joint rejects extraction"),
				MeshOps::BuildCombinedSkinWeightsFromMesh(Mesh, *Combined, *Face, GetSyntheticHeadMeshIndices(*Face), OutWeights));
			TestTrue(TEXT("Missing DNA joint clears output"), OutWeights.IsEmpty());
		});

		It(TEXT("Rejects a face DNA head prefix longer than the mesh and clears output"), [this]()
		{
			const FNeckRemapDnaGeometry CombinedGeometry = MakeNeckRemapGeometry(true);
			// One position more than the seven-vertex mesh; layouts and polygons stay valid.
			FNeckRemapDnaGeometry LongFaceGeometry = CombinedGeometry;
			LongFaceGeometry.Positions.Add({7.0f, 17.0f, 27.0f});
			const TSharedPtr<IDNAReader> Combined = MakeNeckRemapReader(CombinedGeometry, {TEXT("jointA"), TEXT("jointB")});
			const TSharedPtr<IDNAReader> LongFace = MakeNeckRemapReader(LongFaceGeometry);
			if (!TestValid(TEXT("Combined DNA"), Combined) || !TestValid(TEXT("Long face DNA"), LongFace))
			{
				return;
			}
			if (!TestEqual(TEXT("Face DNA head prefix exceeds the mesh vertex count"), LongFace->GetVertexPositionCount(0), uint32(8)))
			{
				return;
			}
			const TStrongObjectPtr<USkeletalMesh> MeshOwner = MakeCombinedSkinWeightMesh(CombinedGeometry, {FName(TEXT("jointB")), FName(TEXT("jointA"))});
			USkeletalMesh* Mesh = MeshOwner.Get();
			if (!TestNotNull(TEXT("Seven-vertex combined mesh"), Mesh))
			{
				return;
			}

			AddExpectedMessage(TEXT("must contain the entire nonempty face DNA head prefix"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			TArray<TPair<int32, TArray<FFloatTriplet>>> OutWeights;
			OutWeights.Emplace(123, TArray<FFloatTriplet>());
			TestFalse(TEXT("Short mesh rejects extraction"),
				MeshOps::BuildCombinedSkinWeightsFromMesh(Mesh, *Combined, *LongFace, GetSyntheticHeadMeshIndices(*LongFace), OutWeights));
			TestTrue(TEXT("Short mesh clears output"), OutWeights.IsEmpty());
		});

		It(TEXT("Rejects a mesh without LOD0 description and clears output"), [this]()
		{
			const TStrongObjectPtr<USkeletalMesh> MeshOwner(NewObject<USkeletalMesh>(GetTransientPackage()));
			USkeletalMesh* Mesh = MeshOwner.Get();
			const TSharedPtr<IDNAReader> Combined = MakeNeckRemapReader(MakeNeckRemapGeometry(true), {TEXT("jointA"), TEXT("jointB")});
			const TSharedPtr<IDNAReader> Face = MakeNeckRemapReader(MakeNeckRemapGeometry(false));
			if (!TestValid(TEXT("Combined DNA"), Combined) || !TestValid(TEXT("Face DNA"), Face))
			{
				return;
			}

			AddExpectedMessage(TEXT("has no LOD0 mesh description"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			TArray<TPair<int32, TArray<FFloatTriplet>>> OutWeights;
			OutWeights.Emplace(123, TArray<FFloatTriplet>());
			TestFalse(TEXT("Missing LOD0 description rejects extraction"),
				MeshOps::BuildCombinedSkinWeightsFromMesh(Mesh, *Combined, *Face, GetSyntheticHeadMeshIndices(*Face), OutWeights));
			TestTrue(TEXT("Missing LOD0 description clears output"), OutWeights.IsEmpty());
		});

		It(TEXT("Gives an empty block for a body LOD whose face LODs have no head mesh, and rejects a missing LOD0 or odd-LOD head mesh"), [this]()
		{
			const TSharedPtr<IDNAReader> Combined = MakeNeckRemapReader(MakeNeckRemapGeometry(true), {TEXT("jointA"), TEXT("jointB")});
			const TSharedPtr<IDNAReader> Face = MakeNeckRemapReader(MakeNeckRemapGeometry(false), {}, {}, {}, 4);
			const TStrongObjectPtr<USkeletalMesh> MeshOwner = MakeCombinedSkinWeightMesh(MakeNeckRemapGeometry(true), {TEXT("jointB"), TEXT("jointA")});
			USkeletalMesh* Mesh = MeshOwner.Get();
			if (!TestValid(TEXT("Combined DNA"), Combined) || !TestValid(TEXT("Four-LOD face DNA"), Face)
				|| !TestNotNull(TEXT("Combined mesh with LOD0 only"), Mesh))
			{
				return;
			}

			TArray<TPair<int32, TArray<FFloatTriplet>>> OutWeights;
			AddExpectedMessage(TEXT("no head mesh for LOD2; combined LOD1"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			TestTrue(TEXT("Face LODs 2 and 3 without a head mesh need no source LOD1"),
				MeshOps::BuildCombinedSkinWeightsFromMesh(Mesh, *Combined, *Face, TArray<int32>{0, 1, INDEX_NONE, INDEX_NONE}, OutWeights));
			if (TestEqual(TEXT("Titan still receives one block per body LOD"), OutWeights.Num(), 2))
			{
				TestEqual(TEXT("LOD0 keeps its weights"), OutWeights[0].Value.Num(), 14);
				TestTrue(TEXT("The skipped body LOD gives an empty block"), OutWeights[1].Value.IsEmpty());
			}

			AddExpectedMessage(TEXT("no head mesh for LOD0"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			TestFalse(TEXT("A missing LOD0 head mesh rejects extraction"),
				MeshOps::BuildCombinedSkinWeightsFromMesh(Mesh, *Combined, *Face, TArray<int32>{INDEX_NONE, 1, 2, 3}, OutWeights));
			TestTrue(TEXT("A missing LOD0 head mesh clears output"), OutWeights.IsEmpty());

			AddExpectedMessage(TEXT("no head mesh for LOD2\\."), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			TestFalse(TEXT("An odd face LOD with a head mesh needs the even LOD's block"),
				MeshOps::BuildCombinedSkinWeightsFromMesh(Mesh, *Combined, *Face, TArray<int32>{0, 1, INDEX_NONE, 3}, OutWeights));

			AddExpectedMessage(TEXT("2 head mesh indices for 4 face DNA LODs"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			TestFalse(TEXT("Indices for a different LOD count reject extraction"),
				MeshOps::BuildCombinedSkinWeightsFromMesh(Mesh, *Combined, *Face, TArray<int32>{0, 1}, OutWeights));
		});
	});

	Describe(TEXT("Guarded DNA skin-weight writer (synthetic DNA and imported model)"), [this]()
	{
		It(TEXT("Writes the requested nonzero LOD using its own mapping without changing LOD0"), [this]()
		{
			FLOD0SkinWeightFixture Fixture = MakeLOD0SkinWeightFixture({{1.0f}, {1.0f}}, {{0}, {0}}, {TEXT("jointA")});
			if (!TestNotNull(TEXT("Synthetic DNA reader"), Fixture.Dna.Get())
				|| !TestNotNull(TEXT("Synthetic imported skeletal mesh"), Fixture.Mesh.Get())
				|| !TestNotNull(TEXT("Synthetic DNA-to-skeletal-mesh map"), Fixture.DnaMap.Get()))
			{
				return;
			}

			FSkeletalMeshModel* ImportedModel = Fixture.Mesh->GetImportedModel();
			FSkeletalMeshLODModel& LOD0 = ImportedModel->LODModels[0];
			const TArray<FBoneIndexType> LOD0BoneMapBefore = LOD0.Sections[0].BoneMap;
			const TArray<FSoftSkinVertex> LOD0VerticesBefore = LOD0.Sections[0].SoftVertices;
			FSkeletalMeshLODModel* LOD1 = new FSkeletalMeshLODModel();
			LOD1->Sections = LOD0.Sections;
			ImportedModel->LODModels.Add(LOD1);
			const TArray<int32> MeshMapping = Fixture.DnaMap->ImportVtxToDNAMeshIndex[0];
			const TArray<int32> VertexMapping = Fixture.DnaMap->ImportVtxToDNAVtxIndex[0];
			Fixture.DnaMap->ImportVtxToDNAMeshIndex.Add(MeshMapping);
			Fixture.DnaMap->ImportVtxToDNAVtxIndex.Add(VertexMapping);
			// LOD0 deliberately has no usable mapping: selecting LOD1 must not read it.
			Fixture.DnaMap->ImportVtxToDNAMeshIndex[0].Reset();
			Fixture.DnaMap->ImportVtxToDNAVtxIndex[0].Reset();

			TestTrue(TEXT("The writer accepts LOD1 with its own mapping"),
				MeshOps::TryWriteSkinWeightsFromDna(Fixture.Mesh.Get(), *Fixture.DnaMap, *Fixture.Dna, 0, 1));
			const FSkelMeshSection& Section = LOD1->Sections[0];
			const FSoftSkinVertex& Vertex = Section.SoftVertices[0];
			TestEqual(TEXT("LOD1 receives jointA"), Section.BoneMap[Vertex.InfluenceBones[0]], FBoneIndexType(1));
			TestEqual(TEXT("LOD1 receives full weight"), Vertex.InfluenceWeights[0], uint16(65535));
			TestTrue(TEXT("LOD0 bone map stays unchanged"), LOD0.Sections[0].BoneMap == LOD0BoneMapBefore);
			TestTrue(TEXT("LOD0 vertices stay byte-for-byte unchanged"),
				FMemory::Memcmp(LOD0.Sections[0].SoftVertices.GetData(), LOD0VerticesBefore.GetData(),
					LOD0VerticesBefore.Num() * sizeof(FSoftSkinVertex)) == 0);
		});

		It(TEXT("The all-LOD writer writes every skeletal LOD whose DNA LOD has a head mesh, including a mesh shared across LODs"), [this]()
		{
			FLOD0SkinWeightFixture Fixture = MakeLOD0SkinWeightFixture({{1.0f}, {1.0f}}, {{0}, {0}}, {TEXT("jointA")});
			if (!TestNotNull(TEXT("Synthetic DNA reader"), Fixture.Dna.Get())
				|| !TestNotNull(TEXT("Synthetic imported skeletal mesh"), Fixture.Mesh.Get())
				|| !TestNotNull(TEXT("Synthetic DNA-to-skeletal-mesh map"), Fixture.DnaMap.Get()))
			{
				return;
			}
			const TSharedPtr<IDNAReader> TwoLODDna = MakeLODsSharingMesh0Reader(*Fixture.Dna, 2);
			if (!TestNotNull(TEXT("Two-LOD DNA reader"), TwoLODDna.Get()))
			{
				return;
			}
			TestEqual(TEXT("The DNA has two LODs"), int32(TwoLODDna->GetLODCount()), 2);
			const FSkeletalMeshLODModel* LOD1 = AddLOD1CopyOfLOD0(Fixture.Mesh.Get(), *Fixture.DnaMap);
			Fixture.DnaMap->MapJoints(TwoLODDna.Get());

			TestTrue(TEXT("The all-LOD writer succeeds"),
				MeshOps::TryWriteHeadSkinWeightsFromDnaForAllLODs(Fixture.Mesh.Get(), *Fixture.DnaMap, *TwoLODDna, TArray<int32>{0, 0}));
			const FSkeletalMeshLODModel& LOD0 = Fixture.Mesh->GetImportedModel()->LODModels[0];
			for (const FSkeletalMeshLODModel* LODModel : {&LOD0, LOD1})
			{
				const FSkelMeshSection& Section = LODModel->Sections[0];
				const FSoftSkinVertex& Vertex = Section.SoftVertices[0];
				TestEqual(TEXT("Each LOD receives jointA"), Section.BoneMap[Vertex.InfluenceBones[0]], FBoneIndexType(1));
				TestEqual(TEXT("Each LOD receives full weight"), Vertex.InfluenceWeights[0], uint16(65535));
			}
		});

		It(TEXT("The all-LOD writer leaves skeletal LODs that the DNA does not have unchanged"), [this]()
		{
			FLOD0SkinWeightFixture Fixture = MakeLOD0SkinWeightFixture({{1.0f}, {1.0f}}, {{0}, {0}}, {TEXT("jointA")});
			if (!TestNotNull(TEXT("Synthetic DNA reader"), Fixture.Dna.Get())
				|| !TestNotNull(TEXT("Synthetic imported skeletal mesh"), Fixture.Mesh.Get())
				|| !TestNotNull(TEXT("Synthetic DNA-to-skeletal-mesh map"), Fixture.DnaMap.Get()))
			{
				return;
			}
			const FSkeletalMeshLODModel* LOD1 = AddLOD1CopyOfLOD0(Fixture.Mesh.Get(), *Fixture.DnaMap);
			const TArray<FBoneIndexType> LOD1BoneMapBefore = LOD1->Sections[0].BoneMap;
			const TArray<FSoftSkinVertex> LOD1VerticesBefore = LOD1->Sections[0].SoftVertices;

			TestTrue(TEXT("The all-LOD writer succeeds"),
				MeshOps::TryWriteHeadSkinWeightsFromDnaForAllLODs(Fixture.Mesh.Get(), *Fixture.DnaMap, *Fixture.Dna, TArray<int32>{0}));
			const FSkelMeshSection& LOD0Section = Fixture.Mesh->GetImportedModel()->LODModels[0].Sections[0];
			TestEqual(TEXT("LOD0 receives jointA"), LOD0Section.BoneMap[LOD0Section.SoftVertices[0].InfluenceBones[0]], FBoneIndexType(1));
			TestTrue(TEXT("LOD1 bone map stays unchanged"), LOD1->Sections[0].BoneMap == LOD1BoneMapBefore);
			TestTrue(TEXT("LOD1 vertices stay byte-for-byte unchanged"),
				FMemory::Memcmp(LOD1->Sections[0].SoftVertices.GetData(), LOD1VerticesBefore.GetData(),
					LOD1VerticesBefore.Num() * sizeof(FSoftSkinVertex)) == 0);
		});

		It(TEXT("The all-LOD writer skips a LOD without a head mesh and rejects a missing LOD0 head mesh"), [this]()
		{
			FLOD0SkinWeightFixture Fixture = MakeLOD0SkinWeightFixture({{1.0f}, {1.0f}}, {{0}, {0}}, {TEXT("jointA")});
			if (!TestNotNull(TEXT("Synthetic DNA reader"), Fixture.Dna.Get())
				|| !TestNotNull(TEXT("Synthetic imported skeletal mesh"), Fixture.Mesh.Get())
				|| !TestNotNull(TEXT("Synthetic DNA-to-skeletal-mesh map"), Fixture.DnaMap.Get()))
			{
				return;
			}
			const TSharedPtr<IDNAReader> TwoLODDna = MakeLODsSharingMesh0Reader(*Fixture.Dna, 2);
			if (!TestNotNull(TEXT("Two-LOD DNA reader"), TwoLODDna.Get()))
			{
				return;
			}
			const FSkeletalMeshLODModel* LOD1 = AddLOD1CopyOfLOD0(Fixture.Mesh.Get(), *Fixture.DnaMap);
			Fixture.DnaMap->MapJoints(TwoLODDna.Get());
			const TArray<FSoftSkinVertex> LOD0VerticesBefore = Fixture.Mesh->GetImportedModel()->LODModels[0].Sections[0].SoftVertices;
			const TArray<FSoftSkinVertex> LOD1VerticesBefore = LOD1->Sections[0].SoftVertices;

			AddExpectedMessage(TEXT("the face DNA has no LOD0 head mesh"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			TestFalse(TEXT("A missing LOD0 head mesh rejects the write"),
				MeshOps::TryWriteHeadSkinWeightsFromDnaForAllLODs(Fixture.Mesh.Get(), *Fixture.DnaMap, *TwoLODDna, TArray<int32>{INDEX_NONE, 0}));
			TestTrue(TEXT("The rejected write leaves LOD0 unchanged"),
				FMemory::Memcmp(Fixture.Mesh->GetImportedModel()->LODModels[0].Sections[0].SoftVertices.GetData(), LOD0VerticesBefore.GetData(),
					LOD0VerticesBefore.Num() * sizeof(FSoftSkinVertex)) == 0);

			TestTrue(TEXT("The all-LOD writer succeeds"),
				MeshOps::TryWriteHeadSkinWeightsFromDnaForAllLODs(Fixture.Mesh.Get(), *Fixture.DnaMap, *TwoLODDna, TArray<int32>{0, INDEX_NONE}));
			const FSkelMeshSection& LOD0Section = Fixture.Mesh->GetImportedModel()->LODModels[0].Sections[0];
			TestEqual(TEXT("LOD0 receives jointA"), LOD0Section.BoneMap[LOD0Section.SoftVertices[0].InfluenceBones[0]], FBoneIndexType(1));
			TestTrue(TEXT("LOD1 without a head mesh stays byte-for-byte unchanged"),
				FMemory::Memcmp(LOD1->Sections[0].SoftVertices.GetData(), LOD1VerticesBefore.GetData(),
					LOD1VerticesBefore.Num() * sizeof(FSoftSkinVertex)) == 0);
		});

		It(TEXT("Rejects negative and absent LODs without changing the mesh"), [this]()
		{
			FLOD0SkinWeightFixture Fixture = MakeLOD0SkinWeightFixture({{1.0f}, {1.0f}}, {{0}, {0}}, {TEXT("jointA")});
			if (!TestNotNull(TEXT("Synthetic DNA reader"), Fixture.Dna.Get())
				|| !TestNotNull(TEXT("Synthetic imported skeletal mesh"), Fixture.Mesh.Get())
				|| !TestNotNull(TEXT("Synthetic DNA-to-skeletal-mesh map"), Fixture.DnaMap.Get()))
			{
				return;
			}

			const FSkelMeshSection& Section = Fixture.Mesh->GetImportedModel()->LODModels[0].Sections[0];
			const TArray<FBoneIndexType> BoneMapBefore = Section.BoneMap;
			const TArray<FSoftSkinVertex> VerticesBefore = Section.SoftVertices;
			AddExpectedMessage(TEXT("Missing requested LOD model, vertex mapping, or DNA mesh."),
				ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 2);
			TestFalse(TEXT("Negative LOD is rejected"),
				MeshOps::TryWriteSkinWeightsFromDna(Fixture.Mesh.Get(), *Fixture.DnaMap, *Fixture.Dna, 0, -1));
			TestFalse(TEXT("Absent LOD is rejected"),
				MeshOps::TryWriteSkinWeightsFromDna(Fixture.Mesh.Get(), *Fixture.DnaMap, *Fixture.Dna, 0, 1));
			TestTrue(TEXT("Rejected LODs leave section bones unchanged"), Section.BoneMap == BoneMapBefore);
			TestTrue(TEXT("Rejected LODs leave vertices byte-for-byte unchanged"),
				FMemory::Memcmp(Section.SoftVertices.GetData(), VerticesBefore.GetData(),
					VerticesBefore.Num() * sizeof(FSoftSkinVertex)) == 0);
		});

		It(TEXT("Writes blue-zero vertices, adds missing section bones, skips unmapped joints without shifting later weights, and preserves geometry"), [this]()
		{
			const TArray<TArray<float>> Weights = {{0.25f, 0.25f, 0.5f}, {1.0f}};
			const TArray<TArray<uint16>> JointIndices = {{0, 1, 2}, {0}};
			FLOD0SkinWeightFixture Fixture = MakeLOD0SkinWeightFixture(Weights, JointIndices,
				{TEXT("jointA"), TEXT("unmappedJoint"), TEXT("jointB")});
			if (!TestNotNull(TEXT("Synthetic DNA reader"), Fixture.Dna.Get())
				|| !TestNotNull(TEXT("Synthetic imported skeletal mesh"), Fixture.Mesh.Get())
				|| !TestNotNull(TEXT("Synthetic DNA-to-skeletal-mesh map"), Fixture.DnaMap.Get()))
			{
				return;
			}
			FSkeletalMeshLODModel* LODModel = Fixture.Mesh->GetImportedModel()->LODModels.IsEmpty()
				? nullptr : &Fixture.Mesh->GetImportedModel()->LODModels[0];
			if (!TestNotNull(TEXT("Synthetic imported LOD0 model"), LODModel) || LODModel->Sections.Num() != 1)
			{
				AddError(TEXT("The synthetic LOD0 model must have exactly one section"));
				return;
			}
			FSkelMeshSection& Section = LODModel->Sections[0];
			const TArray<FVector3f> PositionsBefore = {Section.SoftVertices[0].Position, Section.SoftVertices[1].Position};
			const TArray<FTransform> RefPoseBefore = Fixture.Mesh->GetRefSkeleton().GetRawRefBonePose();
			TestEqual(TEXT("The section starts without jointA"), Section.BoneMap.Find(FBoneIndexType(1)), INDEX_NONE);
			TestEqual(TEXT("The section starts without jointB"), Section.BoneMap.Find(FBoneIndexType(2)), INDEX_NONE);

			TestTrue(TEXT("The guarded writer accepts valid mapped DNA weights"),
				MeshOps::TryWriteSkinWeightsFromDna(Fixture.Mesh.Get(), *Fixture.DnaMap, *Fixture.Dna, 0, 0));
			TestEqual(TEXT("The writer adds jointA to the section bone map"), Section.BoneMap.Find(FBoneIndexType(1)) >= 0, true);
			TestEqual(TEXT("The writer adds jointB to the section bone map"), Section.BoneMap.Find(FBoneIndexType(2)) >= 0, true);

			const FSoftSkinVertex& FirstVertex = Section.SoftVertices[0];
			bool bFoundJointA = false;
			bool bFoundJointB = false;
			float JointAWeight = 0.0f;
			float JointBWeight = 0.0f;
			for (int32 InfluenceIndex = 0; InfluenceIndex < MAX_TOTAL_INFLUENCES; ++InfluenceIndex)
			{
				if (FirstVertex.InfluenceWeights[InfluenceIndex] == 0)
				{
					continue;
				}
				const int32 BoneMapIndex = FirstVertex.InfluenceBones[InfluenceIndex];
				if (!Section.BoneMap.IsValidIndex(BoneMapIndex))
				{
					continue;
				}
				const FBoneIndexType BoneIndex = Section.BoneMap[BoneMapIndex];
				if (BoneIndex == 1)
				{
					bFoundJointA = true;
					JointAWeight = FirstVertex.InfluenceWeights[InfluenceIndex] / 65535.0f;
				}
				else if (BoneIndex == 2)
				{
					bFoundJointB = true;
					JointBWeight = FirstVertex.InfluenceWeights[InfluenceIndex] / 65535.0f;
				}
			}
			TestTrue(TEXT("The first row retains mapped jointA after skipping an unmapped middle joint"), bFoundJointA);
			TestTrue(TEXT("The first row still maps its final weight to jointB, not the skipped joint's position"), bFoundJointB);
			TestTrue(TEXT("Remaining weights are renormalized without changing their relative 1:2 ratio"),
				FMath::IsNearlyEqual(JointAWeight / JointBWeight, 0.5f, 0.001f));
			TestTrue(TEXT("Remaining weights sum to one"), FMath::IsNearlyEqual(JointAWeight + JointBWeight, 1.0f, 0.01f));
			const FSoftSkinVertex& BlueZeroVertex = Section.SoftVertices[1];
			TestEqual(TEXT("The second vertex has blue-zero vertex color"), BlueZeroVertex.Color.B, uint8(0));
			TestEqual(TEXT("Blue-zero vertex is still assigned jointA"), Section.BoneMap[BlueZeroVertex.InfluenceBones[0]], FBoneIndexType(1));
			TestEqual(TEXT("Blue-zero vertex receives the DNA's full influence"), BlueZeroVertex.InfluenceWeights[0], uint16(65535));
			TestTrue(TEXT("The writer leaves the LOD0 soft-vertex positions unchanged"),
				Section.SoftVertices[0].Position == PositionsBefore[0] && Section.SoftVertices[1].Position == PositionsBefore[1]);
			TestTrue(TEXT("The writer leaves the reference pose unchanged"),
				UE::MetaHuman::SkelMeshToolTest::RefPosesMatch(RefPoseBefore, Fixture.Mesh->GetRefSkeleton().GetRawRefBonePose(), 0.0f));
		});

		It(TEXT("Rejects a late invalid mapped vertex without committing earlier weights or bone-map additions"), [this]()
		{
			const TArray<TArray<float>> Weights = {{1.0f}, {1.0f}};
			const TArray<TArray<uint16>> JointIndices = {{0}, {0}};
			FLOD0SkinWeightFixture Fixture = MakeLOD0SkinWeightFixture(Weights, JointIndices, {TEXT("jointA")});
			if (!TestNotNull(TEXT("Synthetic DNA reader"), Fixture.Dna.Get())
				|| !TestNotNull(TEXT("Synthetic imported skeletal mesh"), Fixture.Mesh.Get())
				|| !TestNotNull(TEXT("Synthetic DNA-to-skeletal-mesh map"), Fixture.DnaMap.Get()))
			{
				return;
			}
			FSkeletalMeshLODModel& LODModel = Fixture.Mesh->GetImportedModel()->LODModels[0];
			FSkelMeshSection& Section = LODModel.Sections[0];
			const TArray<FBoneIndexType> BoneMapBefore = Section.BoneMap;
			const TArray<FSoftSkinVertex> VerticesBefore = Section.SoftVertices;
			Fixture.DnaMap->ImportVtxToDNAVtxIndex[0][1] = 99;

			AddExpectedMessage(TEXT("Unable to write face skin weights on"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			TestFalse(TEXT("An out-of-range later DNA vertex rejects the entire write"),
				MeshOps::TryWriteSkinWeightsFromDna(Fixture.Mesh.Get(), *Fixture.DnaMap, *Fixture.Dna, 0, 0));
			TestTrue(TEXT("Failure leaves the section bone map byte-for-byte unchanged"), Section.BoneMap == BoneMapBefore);
			TestEqual(TEXT("Failure leaves the section soft-vertex count unchanged"), Section.SoftVertices.Num(), VerticesBefore.Num());
			TestTrue(TEXT("Failure leaves every earlier and later soft vertex byte-for-byte unchanged"),
				FMemory::Memcmp(Section.SoftVertices.GetData(), VerticesBefore.GetData(), sizeof(FSoftSkinVertex) * VerticesBefore.Num()) == 0);
		});

		It(TEXT("Rejects inconsistent section vertex counts without asserting or mutating weights"), [this]()
		{
			const TArray<TArray<float>> Weights = {{1.0f}, {1.0f}};
			const TArray<TArray<uint16>> JointIndices = {{0}, {0}};
			FLOD0SkinWeightFixture Fixture = MakeLOD0SkinWeightFixture(Weights, JointIndices, {TEXT("jointA")});
			if (!TestNotNull(TEXT("Synthetic DNA reader"), Fixture.Dna.Get())
				|| !TestNotNull(TEXT("Synthetic imported skeletal mesh"), Fixture.Mesh.Get())
				|| !TestNotNull(TEXT("Synthetic DNA-to-skeletal-mesh map"), Fixture.DnaMap.Get()))
			{
				return;
			}
			FSkelMeshSection& Section = Fixture.Mesh->GetImportedModel()->LODModels[0].Sections[0];
			const TArray<FBoneIndexType> BoneMapBefore = Section.BoneMap;
			const TArray<FSoftSkinVertex> VerticesBefore = Section.SoftVertices;
			Section.NumVertices = Section.SoftVertices.Num() + 1;

			AddExpectedMessage(TEXT("Section soft-vertex count does not match its vertex count"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			TestFalse(TEXT("Inconsistent counts return failure instead of asserting in GetNumVertices"),
				MeshOps::TryWriteSkinWeightsFromDna(Fixture.Mesh.Get(), *Fixture.DnaMap, *Fixture.Dna, 0, 0));
			TestTrue(TEXT("Invalid count leaves section bones unchanged"), Section.BoneMap == BoneMapBefore);
			TestTrue(TEXT("Invalid count leaves section vertices unchanged"),
				FMemory::Memcmp(Section.SoftVertices.GetData(), VerticesBefore.GetData(), sizeof(FSoftSkinVertex) * VerticesBefore.Num()) == 0);
			Section.NumVertices = Section.SoftVertices.Num();
		});

		It(TEXT("Rejects a row with no mapped usable influence without mutating the section"), [this]()
		{
			const TArray<TArray<float>> Weights = {{1.0f}, {1.0f}};
			const TArray<TArray<uint16>> JointIndices = {{1}, {1}};
			FLOD0SkinWeightFixture Fixture = MakeLOD0SkinWeightFixture(Weights, JointIndices, {TEXT("jointA"), TEXT("unmappedJoint")});
			if (!TestNotNull(TEXT("Synthetic DNA reader"), Fixture.Dna.Get())
				|| !TestNotNull(TEXT("Synthetic imported skeletal mesh"), Fixture.Mesh.Get())
				|| !TestNotNull(TEXT("Synthetic DNA-to-skeletal-mesh map"), Fixture.DnaMap.Get()))
			{
				return;
			}
			FSkelMeshSection& Section = Fixture.Mesh->GetImportedModel()->LODModels[0].Sections[0];
			const TArray<FBoneIndexType> BoneMapBefore = Section.BoneMap;
			const TArray<FSoftSkinVertex> VerticesBefore = Section.SoftVertices;

			AddExpectedMessage(TEXT("Unable to write face skin weights on"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			TestFalse(TEXT("An all-unmapped head row is rejected"),
				MeshOps::TryWriteSkinWeightsFromDna(Fixture.Mesh.Get(), *Fixture.DnaMap, *Fixture.Dna, 0, 0));
			TestTrue(TEXT("No usable influence failure leaves section bones unchanged"), Section.BoneMap == BoneMapBefore);
			TestTrue(TEXT("No usable influence failure leaves section vertices unchanged"),
				FMemory::Memcmp(Section.SoftVertices.GetData(), VerticesBefore.GetData(), sizeof(FSoftSkinVertex) * VerticesBefore.Num()) == 0);
		});

		It(TEXT("Rejects an out-of-range DNA joint index"), [this]()
		{
			const TArray<TArray<float>> Weights = {{1.0f}, {1.0f}};
			const TArray<TArray<uint16>> JointIndices = {{9}, {0}};
			FLOD0SkinWeightFixture Fixture = MakeLOD0SkinWeightFixture(Weights, JointIndices, {TEXT("jointA")});
			if (!TestNotNull(TEXT("Synthetic DNA reader"), Fixture.Dna.Get())
				|| !TestNotNull(TEXT("Synthetic imported skeletal mesh"), Fixture.Mesh.Get())
				|| !TestNotNull(TEXT("Synthetic DNA-to-skeletal-mesh map"), Fixture.DnaMap.Get()))
			{
				return;
			}
			FSkelMeshSection& Section = Fixture.Mesh->GetImportedModel()->LODModels[0].Sections[0];
			const TArray<FBoneIndexType> BoneMapBefore = Section.BoneMap;
			const TArray<FSoftSkinVertex> VerticesBefore = Section.SoftVertices;

			AddExpectedMessage(TEXT("Unable to write face skin weights on"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			TestFalse(TEXT("Joint index outside DNA and mapped-joint ranges is rejected"),
				MeshOps::TryWriteSkinWeightsFromDna(Fixture.Mesh.Get(), *Fixture.DnaMap, *Fixture.Dna, 0, 0));
			TestTrue(TEXT("Invalid joint index leaves section bones unchanged"), Section.BoneMap == BoneMapBefore);
			TestTrue(TEXT("Invalid joint index leaves section vertices unchanged"),
				FMemory::Memcmp(Section.SoftVertices.GetData(), VerticesBefore.GetData(), sizeof(FSoftSkinVertex) * VerticesBefore.Num()) == 0);
		});
	});

	Describe("Fixture and data validation", [this]()
	{
		It("Resolve session-creation params", [this]()
		{
			UMetaHumanSkeletalMeshEditTool::FCreationParams Params;
			if (SkelMeshToolTest::ResolveCreationParams(Params))
			{
				TestNotNull(TEXT("Resolved face skeleton"), Params.FaceSkeleton);
				TestNotNull(TEXT("Resolved body skeleton"), Params.BodySkeleton);
				TestValid(TEXT("Identity models"), Params.IdentityModels);
			}
			else
			{
				AddInfo(TEXT("Session-creation params not resolvable (identity models or skeleton assets missing). Mesh-driven rows will fail with an error."));

				// Params resolution is a strict prerequisite of the mesh build, so the pristine pair must
				// also be unavailable. Otherwise the gate and the fixture disagree about what ran.
				TestNull(TEXT("Pristine meshes must be unavailable when params resolution fails"), (const void*)SkelMeshToolTest::GetSharedPristineMeshes());
			}
		});

		It("Pristine meshes satisfy every premise the suite relies on", [this]()
		{
			const SkelMeshToolTest::FPristineMeshes* Pristine = SkelMeshToolTest::GetSharedPristineMeshes();
			if (!Pristine)
			{
				AddWarning(TEXT("SKIPPED: the pristine mesh fixture is unavailable (content or DNA interchange missing), so its premises cannot be checked."));
				return;
			}

			USkeletalMesh* FaceMesh = Pristine->FaceMesh.Get();
			USkeletalMesh* BodyMesh = Pristine->BodyMesh.Get();

			// DNA user data is what ReproduceBodyMesh's DNA path, the in-place DNA update, and the
			// conform iteration all read. A fixture without it silently skips half the suite.
			TestTrue(TEXT("Face mesh carries DNA user data"), USkelMeshDNAUtils::GetDNAReader(FaceMesh).IsValid());
			TestTrue(TEXT("Body mesh carries DNA user data"), USkelMeshDNAUtils::GetDNAReader(BodyMesh).IsValid());

			TestTrue(TEXT("Face mesh has LOD0 vertices"), SkelMeshToolTest::ReadLodModelVertices(FaceMesh, 0).Num() > 0);
			TestTrue(TEXT("Body mesh has LOD0 vertices"), SkelMeshToolTest::ReadLodModelVertices(BodyMesh, 0).Num() > 0);
			TestTrue(TEXT("Face mesh has a ref pose"), SkelMeshToolTest::SnapshotRefPose(FaceMesh).Num() > 0);

			// Hard requirements, not info: the merge pairing needs face LODs up to 7 and body LODs up to 3,
			// and the LOD0Only rows need a second LOD on both meshes. Asserting the counts here keeps a
			// content regression from silently downgrading the merge/LOD rows into skip-warnings
			TestTrue(FString::Printf(TEXT("Face mesh has at least %d LODs for the merge pairing (has %d)"), MergeRequiredFaceLods, FaceMesh->GetLODNum()), FaceMesh->GetLODNum() >= MergeRequiredFaceLods);
			TestTrue(FString::Printf(TEXT("Body mesh has at least %d LODs for the merge pairing (has %d)"), MergeRequiredBodyLods, BodyMesh->GetLODNum()), BodyMesh->GetLODNum() >= MergeRequiredBodyLods);
		});
	});

	Describe("MeshOps", [this]()
	{
		BeforeEach([this]()
		{
			SharedModels = SkelMeshToolTest::GetSharedIdentityModels();
			PristineMeshes = SkelMeshToolTest::GetSharedPristineMeshes();
			if (!SharedModels)
			{
				AddError(TEXT("MetaHuman identity model data is not available in this workspace. Sync the required MetaHuman content before running this suite."));
			}
			else if (!PristineMeshes)
			{
				AddError(TEXT("The archetype skeletal-mesh fixture could not be built (skeleton assets or DNA interchange unavailable). The mesh-driven rows cannot run."));
			}
			else
			{
				// Only after the content gate: a missing workspace is reported once above, not once more per row.
				PrivateBodyDna = MakePrivateArchetypeDna(/*bInFace*/ false);
			}
		});

		AfterEach([this]()
		{
			SharedModels = nullptr;
			PristineMeshes = nullptr;
		});

		Describe("Fixture data validation", [this]()
		{
			It("Fixture survives an op, releases, and garbage collects", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(true, true);
				if (!Fixture.HasFace() || !Fixture.HasBody())
				{
					AddError(TEXT("Failed to build the working mesh fixture"));
					return;
				}

				TWeakObjectPtr<USkeletalMesh> WeakFace = Fixture.FaceMesh.Get();
				TWeakObjectPtr<USkeletalMesh> WeakBody = Fixture.BodyMesh.Get();

				// Run one cheap read-shaped op so the GC assertion covers a mesh that has been through
				// the tier (an op that roots or leaks its inputs would only show up here).
				TSharedPtr<FBodyState> BodyState = SkelMeshToolTest::RequireArchetypeBodyState(*this);
				if (!BodyState.IsValid())
				{
					return;
				}
				TArray<FTransform> DebugBones;
				MeshOps::GetDebugBoneTransforms(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap, *BodyState, SharedModels->BodyArchetypeDna.ToSharedRef(), DebugBones);
				TestTrue(TEXT("GetDebugBoneTransforms produced transforms for a valid body"), DebugBones.Num() > 0);

				// The DNA maps must be exclusively ours: a second holder inside the tier would be a stale
				// handle waiting to happen once the mesh is gone.
				TestTrue(TEXT("Face DNA map is uniquely held by the fixture"), Fixture.FaceDnaMap.GetSharedReferenceCount() == 1);
				TestTrue(TEXT("Body DNA map is uniquely held by the fixture"), Fixture.BodyDnaMap.GetSharedReferenceCount() == 1);

				Fixture.Release();
				CollectGarbage(RF_NoFlags);

				TestFalse(TEXT("Released face mesh was garbage collected"), WeakFace.IsValid());
				TestFalse(TEXT("Released body mesh was garbage collected"), WeakBody.IsValid());
			});

			It("Two concurrent fixtures do not cross-talk", [this]()
				{
					if (!SharedModels || !PristineMeshes)
					{
						return;
					}

					// The "new operation while another is open" shape: the tool supports multiple sessions, and
					// per-call mesh targets are the isolation boundary. An edit through A must never reach B.
					FFixture FixtureA;
					TSharedPtr<FFaceState> StateA;
					TArray<FVector3f> BaselineA;
					if (!PrepareFaceFixture(FixtureA, StateA, BaselineA))
					{
						return;
					}

					FFixture FixtureB;
					TSharedPtr<FFaceState> StateB;
					TArray<FVector3f> BaselineB;
					if (!PrepareFaceFixture(FixtureB, StateB, BaselineB))
					{
						return;
					}

					TSharedPtr<FFaceState> MovedA = MakeMovedFaceState(*StateA);
					if (!MovedA.IsValid())
					{
						return;
					}

					MeshOps::ReproduceFaceMesh(FixtureA.FaceMesh.Get(), FixtureA.FaceDnaMap, *MovedA, MovedA->Evaluate(), ELodUpdateOption::All, nullptr, nullptr);

					if (!TestTrue(TEXT("the edit landed on session A"),
						SkelMeshToolTest::VerticesDiffer(BaselineA, SkelMeshToolTest::ReadLodModelVertices(FixtureA.FaceMesh.Get(), 0), ChangedTolerance)))
					{
						return;
					}
					TestTrue(TEXT("Session B's mesh is byte-untouched"),
						SkelMeshToolTest::CompareVertices(BaselineB, SkelMeshToolTest::ReadLodModelVertices(FixtureB.FaceMesh.Get(), 0), UntouchedTolerance));
				});
		});

		Describe("Face reproduce", [this]()
		{
			It("ELodUpdateOption::LOD0Only modifies LOD0 and leaves the other LODs untouched", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FFaceState> BaseState;
				TArray<FVector3f> BaselineLod0;
				if (!PrepareFaceFixture(Fixture, BaseState, BaselineLod0))
				{
					return;
				}

				const int32 LodCount = Fixture.FaceMesh->GetLODNum();
				if (LodCount < 2)
				{
					AddWarning(TEXT("SKIPPED: the face mesh has a single LOD, so LOD0Only cannot be told apart from All."));
					return;
				}
				// Baselines for every LOD above 0: "Only" means every one of them stays byte-untouched, not
				// just a sampled one (a regression that widened the write to LOD1 would slip past a last-LOD sample).
				const TArray<TArray<FVector3f>> BaselineUpperLods = ReadUpperLodBaselines(Fixture.FaceMesh.Get());

				TSharedPtr<FFaceState> Moved = MakeMovedFaceState(*BaseState);
				if (!Moved.IsValid())
				{
					return;
				}
				const FMetaHumanRigEvaluatedState MovedEval = Moved->Evaluate();
				if (!AssertEvaluationsDiffer(TEXT(""), BaseState->Evaluate(), MovedEval))
				{
					return;
				}

				// The const contract: reproduction must not write back into the caller's state.
				const FSharedBuffer StateBefore = SkelMeshToolTest::SerializeFaceState(*Moved);

				MeshOps::ReproduceFaceMesh(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, *Moved, MovedEval, ELodUpdateOption::LOD0Only, nullptr, nullptr);

				TestTrue(TEXT("LOD0 vertices moved"),
					SkelMeshToolTest::VerticesDiffer(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0), ChangedTolerance));
				for (int32 LodIndex = 1; LodIndex < LodCount; ++LodIndex)
				{
					TestTrue(FString::Printf(TEXT("LOD%d vertices are byte-untouched under LOD0Only"), LodIndex),
						SkelMeshToolTest::CompareVertices(BaselineUpperLods[LodIndex - 1], SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), LodIndex), UntouchedTolerance));
				}

				TestTrue(TEXT("The input face state is byte-unchanged (const contract)"),
					SkelMeshToolTest::AreBuffersEqual(StateBefore, SkelMeshToolTest::SerializeFaceState(*Moved)));
			});

			It("ELodUpdateOption::All updates every LOD", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FFaceState> BaseState;
				TArray<FVector3f> BaselineLod0;
				if (!PrepareFaceFixture(Fixture, BaseState, BaselineLod0))
				{
					return;
				}

				const int32 LodCount = Fixture.FaceMesh->GetLODNum();
				if (LodCount < 2)
				{
					AddWarning(TEXT("SKIPPED: the face mesh has a single LOD."));
					return;
				}
				// Baselines for every LOD above 0: "All" means each one must follow the edit (a regression
				// that stopped short at some middle LOD would slip past a last-LOD sample).
				const TArray<TArray<FVector3f>> BaselineUpperLods = ReadUpperLodBaselines(Fixture.FaceMesh.Get());

				TSharedPtr<FFaceState> Moved = MakeMovedFaceState(*BaseState);
				if (!Moved.IsValid())
				{
					return;
				}
				const FMetaHumanRigEvaluatedState MovedEval = Moved->Evaluate();
				if (!AssertEvaluationsDiffer(TEXT(""), BaseState->Evaluate(), MovedEval))
				{
					return;
				}

				MeshOps::ReproduceFaceMesh(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, *Moved, MovedEval, ELodUpdateOption::All, nullptr, nullptr);

				TestTrue(TEXT("LOD0 vertices moved"),
					SkelMeshToolTest::VerticesDiffer(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0), ChangedTolerance));
				for (int32 LodIndex = 1; LodIndex < LodCount; ++LodIndex)
				{
					TestTrue(FString::Printf(TEXT("LOD%d vertices moved under All"), LodIndex),
						SkelMeshToolTest::VerticesDiffer(BaselineUpperLods[LodIndex - 1], SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), LodIndex), ChangedTolerance));
				}
			});

			It("Reproducing the same state twice is a no-op", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FFaceState> BaseState;
				TArray<FVector3f> BaselineLod0;
				if (!PrepareFaceFixture(Fixture, BaseState, BaselineLod0))
				{
					return;
				}

				TSharedPtr<FFaceState> Moved = MakeMovedFaceState(*BaseState);
				if (!Moved.IsValid())
				{
					return;
				}
				const FMetaHumanRigEvaluatedState MovedEval = Moved->Evaluate();

				MeshOps::ReproduceFaceMesh(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, *Moved, MovedEval, ELodUpdateOption::All, nullptr, nullptr);
				const TArray<FVector3f> AfterFirst = SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0);

				// Premise: the first commit landed
				if (!TestTrue(TEXT("The first reproduce moved LOD0"),
					SkelMeshToolTest::VerticesDiffer(BaselineLod0, AfterFirst, ChangedTolerance)))
				{
					return;
				}

				MeshOps::ReproduceFaceMesh(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, *Moved, MovedEval, ELodUpdateOption::All, nullptr, nullptr);
				TestTrue(TEXT("The second identical commit changed nothing"),
					SkelMeshToolTest::CompareVertices(AfterFirst, SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0), UntouchedTolerance));
			});

			It("Preview merged mesh description follows the face edit", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				// The preview merged head+body exists for fast outfit resizing during edits: when it is
				// passed to a reproduce (the trailing two parameters), UpdateLODModelVertexPositions mirrors
				// the face vertex writes into the merged mesh's mesh description through the mapping. Every
				// other row runs the null-preview path, so this is the only coverage of that branch.
				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(true, true);
				if (!Fixture.HasFace() || !Fixture.HasBody())
				{
					AddError(TEXT("Failed to build the working mesh fixture"));
					return;
				}

				TSharedPtr<FFaceState> FaceState = SkelMeshToolTest::RequireArchetypeFaceState(*this);
				if (!FaceState.IsValid())
				{
					return;
				}

				// Normalize the face, then merge: the merged LOD0 pairs body LOD0 with face LOD1, and the
				// face-state overload routes the FaceVertexMap, so the reproduce below must cover LOD1 (All).
				MeshOps::ReproduceFaceMesh(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, *FaceState, FaceState->Evaluate(), ELodUpdateOption::All, nullptr, nullptr);
				const TArray<FVector3f> FaceBaselineLod0 = SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0);

				UE::MetaHuman::FMergedMeshMapping Mapping;
				USkeletalMesh* Merged = FMetaHumanCharacterMeshMerge::MergeHeadAndBody_CreateTransient(
					Fixture.FaceMesh.Get(), Fixture.BodyMesh.Get(), GetTransientPackage(), ELodUpdateOption::LOD0Only, &Mapping);
				if (!Merged || !Merged->HasMeshDescription(0))
				{
					AddError(TEXT("The transient merge (or its LOD0 mesh description) is unavailable, so the preview-merged path cannot be exercised."));
					return;
				}
				TStrongObjectPtr<USkeletalMesh> MergedOwner(Merged);

				const TArray<FVector3f> MergedBefore = SkelMeshToolTest::ReadMeshDescriptionVertices(Merged, 0);

				TSharedPtr<FFaceState> Moved = MakeMovedFaceState(*FaceState);
				if (!Moved.IsValid())
				{
					return;
				}
				const FMetaHumanRigEvaluatedState MovedEval = Moved->Evaluate();
				if (!AssertEvaluationsDiffer(TEXT(""), FaceState->Evaluate(), MovedEval))
				{
					return;
				}

				MeshOps::ReproduceFaceMesh(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, *Moved, MovedEval, ELodUpdateOption::All, Merged, &Mapping);

				TestTrue(TEXT("The face mesh itself still moved"),
					SkelMeshToolTest::VerticesDiffer(FaceBaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0), ChangedTolerance));
				TestTrue(TEXT("The merged preview's mesh description followed the face edit"),
					SkelMeshToolTest::VerticesDiffer(MergedBefore, SkelMeshToolTest::ReadMeshDescriptionVertices(Merged, 0), ChangedTolerance));
			});
		});

		Describe("Body reproduce", [this]()
		{
			It("ELodUpdateOption::LOD0Only, no DNA: vertices move, DNA and ref pose do not", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FBodyState> BaseState;
				TArray<FVector3f> BaselineLod0;
				if (!PrepareBodyFixture(Fixture, BaseState, BaselineLod0))
				{
					return;
				}

				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BaseState);
				if (!Reshaped.IsValid())
				{
					return;
				}
				if (!PrivateBodyDna.IsValid())
				{
					return;
				}
				const FMetaHumanRigEvaluatedState ReshapedEval = Reshaped->GetVerticesAndVertexNormals();

				const TArray<FVector3f> DnaBefore = SkelMeshToolTest::ReadMeshDnaVertices(Fixture.BodyMesh.Get());
				const TArray<FTransform> RefPoseBefore = SkelMeshToolTest::SnapshotRefPose(Fixture.BodyMesh.Get());
				const int32 LastLod = Fixture.BodyMesh->GetLODNum() - 1;
				const TArray<FVector3f> BaselineLastLod = (LastLod >= 1) ? SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), LastLod) : TArray<FVector3f>();

				MeshOps::ReproduceBodyMesh(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap.ToSharedRef(), *Reshaped, ReshapedEval,
					ELodUpdateOption::LOD0Only, /*bInUpdateDnaState*/ false, nullptr, nullptr, SharedModels->BodyArchetypeDna.ToSharedRef());

				TestTrue(TEXT("LOD0 vertices moved"),
					SkelMeshToolTest::VerticesDiffer(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0), ChangedTolerance));
				TestTrue(TEXT("The mesh DNA user data is byte-untouched on the Minimal path"),
					SkelMeshToolTest::CompareVertices(DnaBefore, SkelMeshToolTest::ReadMeshDnaVertices(Fixture.BodyMesh.Get()), UntouchedTolerance));

				// The "Only" half of LOD0Only: the top body LOD must be byte-untouched (proves the same
				// for the face path).
				if (LastLod >= 1)
				{
					TestTrue(FString::Printf(TEXT("Body LOD%d vertices are byte-untouched under LOD0Only"), LastLod),
						SkelMeshToolTest::CompareVertices(BaselineLastLod, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), LastLod), UntouchedTolerance));
				}

				// The neutral-joint pass is update-then-revert (only the head needs the joint update for
				// grooms), so its net effect on the ref skeleton must be zero.
				TestTrue(TEXT("The ref pose is restored (within tolerance) after the neutral-joint update/revert"),
					SkelMeshToolTest::RefPosesMatch(RefPoseBefore, SkelMeshToolTest::SnapshotRefPose(Fixture.BodyMesh.Get()), RefPoseTolerance));
			});

			It("ELodUpdateOption::All, with DNA: the mesh DNA is rewritten through the caller's shared map", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FBodyState> BaseState;
				TArray<FVector3f> BaselineLod0;
				if (!PrepareBodyFixture(Fixture, BaseState, BaselineLod0))
				{
					return;
				}

				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BaseState);
				if (!Reshaped.IsValid())
				{
					return;
				}
				if (!PrivateBodyDna.IsValid())
				{
					return;
				}
				const FMetaHumanRigEvaluatedState ReshapedEval = Reshaped->GetVerticesAndVertexNormals();

				const TArray<FVector3f> DnaBefore = SkelMeshToolTest::ReadMeshDnaVertices(Fixture.BodyMesh.Get());

				MeshOps::ReproduceBodyMesh(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap.ToSharedRef(), *Reshaped, ReshapedEval,
					ELodUpdateOption::All, /*bInUpdateDnaState*/ true, nullptr, nullptr, PrivateBodyDna.ToSharedRef());

				TestTrue(TEXT("LOD0 vertices moved"),
					SkelMeshToolTest::VerticesDiffer(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0), ChangedTolerance));
				TestTrue(TEXT("The mesh DNA user data was rewritten from the state on the Full path"),
					SkelMeshToolTest::VerticesDiffer(DnaBefore, SkelMeshToolTest::ReadMeshDnaVertices(Fixture.BodyMesh.Get()), ChangedTolerance));
			});

			It("UpdateBodyMeshNeutralJointsFromState affects only the ref-pose", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FBodyState> BaseState;
				TArray<FVector3f> BaselineLod0;
				if (!PrepareBodyFixture(Fixture, BaseState, BaselineLod0))
				{
					return;
				}

				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BaseState);
				if (!Reshaped.IsValid())
				{
					return;
				}

				const TArray<FTransform> RefPoseBefore = SkelMeshToolTest::SnapshotRefPose(Fixture.BodyMesh.Get());
				const TArray<FVector3f> DnaBefore = SkelMeshToolTest::ReadMeshDnaVertices(Fixture.BodyMesh.Get());

				// Limitation: update-then-revert and never-ran are indistinguishable on these channels, so an empty implementation also passes this row. 
				MeshOps::UpdateBodyMeshNeutralJointsFromState(Fixture.BodyMesh.Get(), *Reshaped, SharedModels->BodyArchetypeDna.ToSharedRef());

				TestTrue(TEXT("Ref pose restored after the standalone neutral-joint update/revert"),
					SkelMeshToolTest::RefPosesMatch(RefPoseBefore, SkelMeshToolTest::SnapshotRefPose(Fixture.BodyMesh.Get()), RefPoseTolerance));
				TestTrue(TEXT("LOD0 vertices untouched"),
					SkelMeshToolTest::CompareVertices(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0), UntouchedTolerance));
				TestTrue(TEXT("Mesh DNA untouched"),
					SkelMeshToolTest::CompareVertices(DnaBefore, SkelMeshToolTest::ReadMeshDnaVertices(Fixture.BodyMesh.Get()), UntouchedTolerance));
			});

			It("Body mesh without DNA user data still writes geometry; the DNA write is skipped with a warning", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FBodyState> BaseState;
				TArray<FVector3f> BaselineLod0;
				if (!PrepareBodyFixture(Fixture, BaseState, BaselineLod0))
				{
					return;
				}

				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BaseState);
				if (!Reshaped.IsValid())
				{
					return;
				}
				if (!PrivateBodyDna.IsValid())
				{
					return;
				}
				const FMetaHumanRigEvaluatedState ReshapedEval = Reshaped->GetVerticesAndVertexNormals();

				if (!StripDnaUserData(Fixture.BodyMesh.Get()))
				{
					return;
				}

				// Reproduction uses supplied DNA; missing mesh DNA instead warns when UpdateSkelMeshFromDNA skips its DNA write.
				// Map initialization and rejection of the empty replacement map each warn too.
				AddExpectedMessage(TEXT("carries no DNA user data; the DNA channel update is skipped"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
				AddExpectedMessage(TEXT("Could not find DNAAsset user data"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
				AddExpectedMessage(TEXT("has no DNA user data to rebuild the skel-mesh map from"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

				MeshOps::ReproduceBodyMesh(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap.ToSharedRef(), *Reshaped, ReshapedEval,
					ELodUpdateOption::All, /*bInUpdateDnaState*/ true, nullptr, nullptr, PrivateBodyDna.ToSharedRef());

				// The vertex update precedes the DNA branch, so the geometry still lands.
				TestTrue(TEXT("LOD0 vertices still moved despite the missing DNA"),
					SkelMeshToolTest::VerticesDiffer(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0), ChangedTolerance));

				TestFalse(TEXT("No DNA user data was (re)created by the skipped DNA write"),
					USkelMeshDNAUtils::GetDNAReader(Fixture.BodyMesh.Get()).IsValid());

				TestTrue(TEXT("The caller's shared DNA map was not clobbered by the failed resync"),
					!Fixture.BodyDnaMap->ImportDNAVtxToUEVtxIndex.IsEmpty());
			});

			It("Neutral-joint update runs from the caller-supplied archetype reader when the mesh has no DNA", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FBodyState> BaseState;
				TArray<FVector3f> BaselineLod0;
				if (!PrepareBodyFixture(Fixture, BaseState, BaselineLod0))
				{
					return;
				}

				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BaseState);
				if (!Reshaped.IsValid())
				{
					return;
				}

				if (!StripDnaUserData(Fixture.BodyMesh.Get()))
				{
					return;
				}

				// Joints come from the supplied archetype, so missing mesh DNA does not skip update/revert.
				// These checks cannot distinguish update/revert from no work; this row adds the DNA-less case.
				const TArray<FTransform> RefPoseBefore = SkelMeshToolTest::SnapshotRefPose(Fixture.BodyMesh.Get());
				MeshOps::UpdateBodyMeshNeutralJointsFromState(Fixture.BodyMesh.Get(), *Reshaped, SharedModels->BodyArchetypeDna.ToSharedRef());

				TestTrue(TEXT("Ref pose has net-zero change after the update/revert on a DNA-less mesh"),
					SkelMeshToolTest::RefPosesMatch(RefPoseBefore, SkelMeshToolTest::SnapshotRefPose(Fixture.BodyMesh.Get()), RefPoseTolerance));
				TestTrue(TEXT("LOD0 vertices untouched"),
					SkelMeshToolTest::CompareVertices(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0), UntouchedTolerance));
				TestFalse(TEXT("The op did not install DNA user data on the mesh"),
					USkelMeshDNAUtils::GetDNAReader(Fixture.BodyMesh.Get()).IsValid());
			});
		});

		Describe("Rollback", [this]()
		{
			It("Reproducing the snapshot restores the geometry; a no-op rollback changes nothing", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FFaceState> Snapshot;
				TArray<FVector3f> BaselineLod0;
				if (!PrepareFaceFixture(Fixture, Snapshot, BaselineLod0))
				{
					return;
				}

				float MaxDelta = 0.0f;
				const FMetaHumanRigEvaluatedState SnapshotEval = Snapshot->Evaluate();

				// "Rollback without any operation": re-reproducing the unchanged snapshot must not move the mesh.
				MeshOps::ReproduceFaceMesh(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, *Snapshot, SnapshotEval, ELodUpdateOption::All, nullptr, nullptr);
				const bool bNoOpRollbackClean = SkelMeshToolTest::CompareVertices(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0), RestoredTolerance, MaxDelta);
				TestTrue(FString::Printf(TEXT("A rollback with no prior edit changes nothing (max delta %f)"), MaxDelta), bNoOpRollbackClean);

				// Drag (LOD0Only, the interactive shape) ...
				TSharedPtr<FFaceState> Moved = MakeMovedFaceState(*Snapshot);
				if (!Moved.IsValid())
				{
					return;
				}
				MeshOps::ReproduceFaceMesh(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, *Moved, Moved->Evaluate(), ELodUpdateOption::LOD0Only, nullptr, nullptr);
				if (!TestTrue(TEXT("the edit moved LOD0"),
					SkelMeshToolTest::VerticesDiffer(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0), ChangedTolerance)))
				{
					return;
				}

				// ... then the undo path re-commits the snapshot (asset tooling FFaceStateCommandChange shape).
				MeshOps::ReproduceFaceMesh(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, *Snapshot, SnapshotEval, ELodUpdateOption::All, nullptr, nullptr);
				const bool bRestored = SkelMeshToolTest::CompareVertices(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0), RestoredTolerance, MaxDelta);
				TestTrue(FString::Printf(TEXT("The snapshot re-commit restored the baseline (max delta %f)"), MaxDelta), bRestored);
			});
		});

		Describe("Face from body", [this]()
		{
			It("ReproduceFaceAfterBody with bUpdateNeutral=false never touches the face ref pose", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FFaceState> FaceState;
				TSharedPtr<FBodyState> BodyState;
				if (!PrepareDualFixture(Fixture, FaceState, BodyState))
				{
					return;
				}

				// Normalize the face to its archetype state, then set the face-from-body result the way
				// the UCLASS does. Setting the state is the caller's job; MeshOps only reproduces.
				MeshOps::ReproduceFaceMesh(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, *FaceState, FaceState->Evaluate(), ELodUpdateOption::All, nullptr, nullptr);
				const TArray<FVector3f> BaselineLod0 = SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0);

				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BodyState);
				if (!Reshaped.IsValid())
				{
					return;
				}

				const TSharedRef<FFaceState> NewFace = StateOps::FaceFromBodyCore(*FaceState, *Reshaped);
				const FMetaHumanRigEvaluatedState NewFaceEval = NewFace->Evaluate();
				if (!AssertEvaluationsDiffer(TEXT("(face-from-body against a reshaped body)"), FaceState->Evaluate(), NewFaceEval))
				{
					return;
				}

				const TArray<FTransform> FaceRefPoseBefore = SkelMeshToolTest::SnapshotRefPose(Fixture.FaceMesh.Get());

				// Supply a bind-pose source even though bInUpdateNeutral=false leaves it unused.
				MeshOps::FFaceBindPoseSource BindPoseSource;
				BindPoseSource.CombinedOrBodyMesh = Fixture.BodyMesh.Get();
				BindPoseSource.ArchetypeBodyDna = SharedModels->BodyArchetypeDna;
				MeshOps::ReproduceFaceAfterBody(Fixture.FaceMesh.Get(), BindPoseSource, Fixture.FaceDnaMap,
					*NewFace, NewFaceEval, ELodUpdateOption::All, /*bInUpdateNeutral*/ false, nullptr, nullptr);

				TestTrue(TEXT("The face followed the reshaped body"),
					SkelMeshToolTest::VerticesDiffer(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0), ChangedTolerance));
				TestTrue(TEXT("The face ref pose is untouched (within tolerance) when bUpdateNeutral is false"),
					SkelMeshToolTest::RefPosesMatch(FaceRefPoseBefore, SkelMeshToolTest::SnapshotRefPose(Fixture.FaceMesh.Get()), RefPoseTolerance));
			});

			It("bUpdateNeutral=true pulls the bind pose from the (rebuilt) body", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FFaceState> FaceState;
				TSharedPtr<FBodyState> BodyState;
				if (!PrepareDualFixture(Fixture, FaceState, BodyState))
				{
					return;
				}
				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BodyState);
				if (!Reshaped.IsValid())
				{
					return;
				}

				if (!PrivateBodyDna.IsValid())
				{
					return;
				}

				// Rebuild the body Full first (the commit order: body then face-from-body), so the body
				// ref pose differs and the bind-pose pull has something to copy.
				const TArray<FTransform> BodyRefPoseBefore = SkelMeshToolTest::SnapshotRefPose(Fixture.BodyMesh.Get());
				MeshOps::ReproduceBodyMesh(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap.ToSharedRef(), *Reshaped, Reshaped->GetVerticesAndVertexNormals(),
					ELodUpdateOption::All, /*bInUpdateDnaState*/ true, nullptr, nullptr, PrivateBodyDna.ToSharedRef());
				if (!TestFalse(TEXT("the Full body rebuild changed the body ref pose"),
					SkelMeshToolTest::RefPosesMatch(BodyRefPoseBefore, SkelMeshToolTest::SnapshotRefPose(Fixture.BodyMesh.Get()), RefPoseTolerance)))
				{
					return;
				}

				const TSharedRef<FFaceState> NewFace = StateOps::FaceFromBodyCore(*FaceState, *Reshaped);
				const TArray<FTransform> FaceRefPoseBefore = SkelMeshToolTest::SnapshotRefPose(Fixture.FaceMesh.Get());

				// Test mesh-sourced sync using the rebuilt body and archetype joint-name filter; this fixture expects all
				// shared bones to match.
				MeshOps::FFaceBindPoseSource BindPoseSource;
				BindPoseSource.CombinedOrBodyMesh = Fixture.BodyMesh.Get();
				BindPoseSource.ArchetypeBodyDna = SharedModels->BodyArchetypeDna;
				MeshOps::ReproduceFaceAfterBody(Fixture.FaceMesh.Get(), BindPoseSource, Fixture.FaceDnaMap,
					*NewFace, NewFace->Evaluate(), ELodUpdateOption::All, /*bInUpdateNeutral*/ true, nullptr, nullptr);

				// Check shared face bones against the rebuilt body's local poses by name.
				// A no-op sync fails this check when a shared bone differs from the prior face pose.
				const FReferenceSkeleton& FaceRefSkeleton = Fixture.FaceMesh->GetRefSkeleton();
				const FReferenceSkeleton& BodyRefSkeleton = Fixture.BodyMesh->GetRefSkeleton();
				const TArray<FTransform>& BodyRawPose = BodyRefSkeleton.GetRawRefBonePose();
				const TArray<FTransform> FaceRawPoseAfter = SkelMeshToolTest::SnapshotRefPose(Fixture.FaceMesh.Get());

				int32 NumSharedBones = 0;
				bool bAnySharedBoneMovedOnBody = false;
				bool bAllSharedBonesMatchBody = true;
				for (int32 FaceBoneIndex = 0; FaceBoneIndex < FaceRefSkeleton.GetRawBoneNum(); ++FaceBoneIndex)
				{
					const FName BoneName = FaceRefSkeleton.GetRawRefBoneInfo()[FaceBoneIndex].Name;
					const int32 BodyBoneIndex = BodyRefSkeleton.FindRawBoneIndex(BoneName);
					if (BodyBoneIndex == INDEX_NONE)
					{
						continue;
					}
					++NumSharedBones;
					bAnySharedBoneMovedOnBody |= !BodyRawPose[BodyBoneIndex].Equals(FaceRefPoseBefore[FaceBoneIndex], RefPoseTolerance);
					bAllSharedBonesMatchBody &= FaceRawPoseAfter[FaceBoneIndex].Equals(BodyRawPose[BodyBoneIndex], RefPoseTolerance);
				}

				TestTrue(TEXT("The face and body skeletons share bones"), NumSharedBones > 0);
				TestTrue(TEXT("Every shared face bone matches the rebuilt body bind pose after the pull"), bAllSharedBonesMatchBody);
				if (!bAnySharedBoneMovedOnBody)
				{
					AddInfo(TEXT("The body rebuild left every shared joint at the face's prior pose, so the match assertion above could not distinguish the pull from a no-op on this fixture."));
				}
			});

			It("BindFaceJointsToStateDna binds the face-only joints to the state DNA without moving a vertex or a body joint", [this]()
			{
				if (!SharedModels || !PristineMeshes || !SharedModels->BodyArchetypeDna.IsValid())
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FFaceState> FaceState;
				TSharedPtr<FBodyState> BodyState;
				if (!PrepareDualFixture(Fixture, FaceState, BodyState))
				{
					return;
				}
				const UMetaHumanSkeletalMeshEditToolConfig* Config = SkelMeshToolTest::GetSharedTestIdentityConfig();
				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BodyState);
				if (!TestNotNull(TEXT("Shared identity config"), Config) || !Reshaped.IsValid())
				{
					return;
				}

				// A face fitted to a reshaped body has its own eye and face joints, while the mesh keeps the archetype's.
				const TSharedRef<FFaceState> FittedFace = StateOps::FaceFromBodyCore(*FaceState, *Reshaped);
				const TSharedPtr<IDNAReader> StateDna = StateOps::FaceStateToDna(*FittedFace, USkelMeshDNAUtils::GetDNAReader(Fixture.FaceMesh.Get()));
				if (!TestTrue(TEXT("The fitted face state builds a DNA"), StateDna.IsValid()))
				{
					return;
				}

				USkeletalMesh* FaceMesh = Fixture.FaceMesh.Get();
				const FReferenceSkeleton& RefSkeleton = FaceMesh->GetRefSkeleton();
				TSet<FName> BodyJointNames;
				for (uint16 JointIndex = 0; JointIndex < SharedModels->BodyArchetypeDna->GetJointCount(); ++JointIndex)
				{
					BodyJointNames.Add(FName(*SharedModels->BodyArchetypeDna->GetJointName(JointIndex)));
				}

				// Expected local pose of each face-only joint, read from the state DNA as UE::MetaHuman::UpdateJoints reads it.
				TMap<int32, FTransform> ExpectedFaceOnlyPoses;
				const TArray<FTransform> RefPoseBefore = SkelMeshToolTest::SnapshotRefPose(FaceMesh);
				int32 NumJointsThatMove = 0;
				for (uint16 JointIndex = 0; JointIndex < StateDna->GetJointCount(); ++JointIndex)
				{
					const uint16 ParentJointIndex = StateDna->GetJointParentIndex(JointIndex);
					const FName JointName(*StateDna->GetJointName(JointIndex));
					const int32 BoneIndex = RefSkeleton.FindRawBoneIndex(JointName);
					if (ParentJointIndex == JointIndex || BodyJointNames.Contains(JointName) || BoneIndex == INDEX_NONE)
					{
						continue;
					}
					const FVector Rotation = StateDna->GetNeutralJointRotation(JointIndex);
					FTransform Expected(FRotator(Rotation.X, Rotation.Y, Rotation.Z), StateDna->GetNeutralJointTranslation(JointIndex));
					Expected.NormalizeRotation();
					ExpectedFaceOnlyPoses.Add(BoneIndex, Expected);
					NumJointsThatMove += RefPoseBefore[BoneIndex].Equals(Expected, ChangedTolerance) ? 0 : 1;
				}
				if (!TestTrue(TEXT("PREMISE: the fitted state moves face-only joints away from the mesh bind pose"), NumJointsThatMove > 0))
				{
					return;
				}

				// The mesh rebuild may reorder the LOD model's vertices and split seam vertices, and rebuilds the DNA map for that, so
				// every DNA vertex is read through the map of its own side.
				TSharedRef<FDNAToSkelMeshMap> FaceDnaMap = Fixture.FaceDnaMap.ToSharedRef();
				const auto ReadDnaVertices = [this, FaceMesh, &FaceDnaMap](const TCHAR* InSide)
				{
					TMap<TPair<int32, int32>, TArray<FVector3f>> Vertices;
					for (int32 LodIndex = 0; LodIndex < FaceDnaMap->ImportDNAVtxToUEVtxIndex.Num(); ++LodIndex)
					{
						for (int32 MeshIndex = 0; MeshIndex < FaceDnaMap->ImportDNAVtxToUEVtxIndex[LodIndex].Num(); ++MeshIndex)
						{
							if (FaceDnaMap->ImportDNAVtxToUEVtxIndex[LodIndex][MeshIndex].IsEmpty())
							{
								continue;
							}
							TArray<FVector3f>& MeshVertices = Vertices.Add({ LodIndex, MeshIndex });
							TestTrue(*FString::Printf(TEXT("%s: LOD %d DNA mesh %d reads through the DNA map"), InSide, LodIndex, MeshIndex),
								FMetaHumanSkeletalMeshUtils::GetSkeletalMeshVertices(FaceMesh, LodIndex, &FaceDnaMap.Get(), MeshIndex, MeshVertices));
						}
					}
					return Vertices;
				};
				const TMap<TPair<int32, int32>, TArray<FVector3f>> VerticesBefore = ReadDnaVertices(TEXT("Before"));
				if (!TestFalse(TEXT("The face has DNA-mapped vertices"), VerticesBefore.IsEmpty()))
				{
					return;
				}

				const int32 NumBound = MeshOps::BindFaceJointsToStateDna(FaceMesh, FaceDnaMap, StateDna.ToSharedRef(), *SharedModels->BodyArchetypeDna,
					Config->GetCharacterOrientation());
				TestEqual(TEXT("Every face-only joint is bound"), NumBound, ExpectedFaceOnlyPoses.Num());

				const TMap<TPair<int32, int32>, TArray<FVector3f>> VerticesAfter = ReadDnaVertices(TEXT("After"));
				TestEqual(TEXT("The same DNA meshes are mapped"), VerticesAfter.Num(), VerticesBefore.Num());
				for (const TPair<TPair<int32, int32>, TArray<FVector3f>>& Before : VerticesBefore)
				{
					const TArray<FVector3f>* After = VerticesAfter.Find(Before.Key);
					float MaxDelta = 0.0f;
					const bool bSamePositions = After && SkelMeshToolTest::CompareVertices(Before.Value, *After, UntouchedTolerance, MaxDelta);
					TestTrue(*FString::Printf(TEXT("LOD %d DNA mesh %d vertices do not move (largest move %g cm)"), Before.Key.Key, Before.Key.Value, MaxDelta),
						bSamePositions);
				}

				const TArray<FTransform>& RefPoseAfter = RefSkeleton.GetRawRefBonePose();
				bool bFaceOnlyJointsMatchState = true;
				bool bOtherJointsUntouched = true;
				for (int32 BoneIndex = 0; BoneIndex < RefPoseAfter.Num(); ++BoneIndex)
				{
					if (const FTransform* Expected = ExpectedFaceOnlyPoses.Find(BoneIndex))
					{
						bFaceOnlyJointsMatchState &= RefPoseAfter[BoneIndex].Equals(*Expected, RefPoseTolerance);
					}
					else
					{
						bOtherJointsUntouched &= RefPoseAfter[BoneIndex].Equals(RefPoseBefore[BoneIndex], UntouchedTolerance);
					}
				}
				TestTrue(TEXT("Face-only joints take the state DNA's neutral pose"), bFaceOnlyJointsMatchState);
				TestTrue(TEXT("Joints shared with the body and the root keep their bind pose"), bOtherJointsUntouched);

				// Skinning at rest leaves every vertex in place only if the inverse bind matrices follow the new bind pose.
				TArray<FTransform> ComponentPose;
				FAnimationRuntime::FillUpComponentSpaceTransforms(RefSkeleton, RefPoseAfter, ComponentPose);
				const TArray<FMatrix44f>& InverseBindMatrices = FaceMesh->GetRefBasesInvMatrix();
				bool bInverseBindMatchesBindPose = InverseBindMatrices.Num() == ComponentPose.Num();
				for (int32 BoneIndex = 0; bInverseBindMatchesBindPose && BoneIndex < ComponentPose.Num(); ++BoneIndex)
				{
					const FMatrix44f RestSkinning = InverseBindMatrices[BoneIndex] * FMatrix44f(ComponentPose[BoneIndex].ToMatrixWithScale());
					bInverseBindMatchesBindPose = RestSkinning.Equals(FMatrix44f::Identity, RestoredTolerance);
				}
				TestTrue(TEXT("Inverse bind matrices match the new bind pose"), bInverseBindMatchesBindPose);

				const TSharedPtr<IDNAReader> MeshDna = USkelMeshDNAUtils::GetDNAReader(FaceMesh);
				bool bMeshCarriesStateDna = MeshDna.IsValid() && MeshDna->GetJointCount() == StateDna->GetJointCount();
				for (uint16 JointIndex = 0; bMeshCarriesStateDna && JointIndex < StateDna->GetJointCount(); ++JointIndex)
				{
					bMeshCarriesStateDna = MeshDna->GetNeutralJointTranslation(JointIndex).Equals(StateDna->GetNeutralJointTranslation(JointIndex), RefPoseTolerance)
						&& MeshDna->GetNeutralJointRotation(JointIndex).Equals(StateDna->GetNeutralJointRotation(JointIndex), RefPoseTolerance);
				}
				TestTrue(TEXT("The mesh carries the state DNA, so RigLogic's neutral pose is the bind pose"), bMeshCarriesStateDna);
			});

			It("Each reproduce touches only its own mesh and never the caller's states", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FFaceState> FaceState;
				TSharedPtr<FBodyState> BodyState;
				if (!PrepareDualFixture(Fixture, FaceState, BodyState))
				{
					return;
				}

				TSharedPtr<FFaceState> MovedFace = MakeMovedFaceState(*FaceState);
				if (!MovedFace.IsValid())
				{
					return;
				}
				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BodyState);
				if (!Reshaped.IsValid())
				{
					return;
				}

				const FSharedBuffer FaceStateBefore = SkelMeshToolTest::SerializeFaceState(*MovedFace);
				const FSharedBuffer BodyStateBefore = SkelMeshToolTest::SerializeBodyState(*Reshaped);
				const TArray<FVector3f> BodyBefore = SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0);

				// Face reproduce: the body mesh is not even a parameter, but proving the isolation is what
				// makes composing the two per frame safe (drag loops interleave them).
				MeshOps::ReproduceFaceMesh(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, *MovedFace, MovedFace->Evaluate(), ELodUpdateOption::LOD0Only, nullptr, nullptr);
				TestTrue(TEXT("The body mesh is byte-untouched by a face reproduce"),
					SkelMeshToolTest::CompareVertices(BodyBefore, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0), UntouchedTolerance));

				if (!PrivateBodyDna.IsValid())
				{
					return;
				}

				const TArray<FVector3f> FaceAfterOwnEdit = SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0);
				MeshOps::ReproduceBodyMesh(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap.ToSharedRef(), *Reshaped, Reshaped->GetVerticesAndVertexNormals(), ELodUpdateOption::LOD0Only, false, nullptr, nullptr, PrivateBodyDna.ToSharedRef());
				TestTrue(TEXT("The face mesh is byte-untouched by a body reproduce"),
					SkelMeshToolTest::CompareVertices(FaceAfterOwnEdit, SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0), UntouchedTolerance));

				// Neither op may write back into the caller's states (both are const parameters; a hidden
				// const_cast would show up here).
				TestTrue(TEXT("The face state is byte-unchanged"),
					SkelMeshToolTest::AreBuffersEqual(FaceStateBefore, SkelMeshToolTest::SerializeFaceState(*MovedFace)));
				TestTrue(TEXT("The body state is byte-unchanged"),
					SkelMeshToolTest::AreBuffersEqual(BodyStateBefore, SkelMeshToolTest::SerializeBodyState(*Reshaped)));
			});
		});

		Describe("Neck adapt", [this]()
		{
			It("SnapshotNeckAdaptInputs reads without modifying, and AdaptNeckState copies without modifying", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				if (!SharedModels->CombinedArchetypeDna.IsValid())
				{
					AddError(TEXT("The shared models carry no combined archetype DNA"));
					return;
				}

				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(true, true);
				if (!Fixture.HasFace() || !Fixture.HasBody())
				{
					AddError(TEXT("Failed to build the working mesh fixture"));
					return;
				}

				// LOD0Only pairing only needs body LOD0 + face LOD1, which the archetype meshes have.
				USkeletalMesh* Combined = FMetaHumanCharacterMeshMerge::MergeHeadAndBody_CreateTransient(
					Fixture.FaceMesh.Get(), Fixture.BodyMesh.Get(), GetTransientPackage(), ELodUpdateOption::LOD0Only);
				if (!Combined)
				{
					AddWarning(TEXT("SKIPPED: MergeHeadAndBody_CreateTransient failed (LOD pairing or geometry-script asset creation unavailable)."));
					return;
				}
				TStrongObjectPtr<USkeletalMesh> CombinedOwner(Combined);

				// Premise: the snapshot reads the imported model and the LOD0 mesh description, and the
				// transient merge path is documented as building an incomplete mesh. Prove both pieces
				// exist before drawing conclusions.
				const FSkeletalMeshModel* CombinedModel = Combined->GetImportedModel();
				if (!CombinedModel || CombinedModel->LODModels.IsEmpty() || !Combined->HasMeshDescription(0))
				{
					AddWarning(TEXT("SKIPPED: the transient merged mesh lacks an imported model or LOD0 mesh description, so SnapshotNeckAdaptInputs cannot be fed safely. Real callers pass complete MHC content meshes."));
					return;
				}

				// The transient merge stores geometry ONLY in the mesh description: AddLODFromMeshDescription
				// adds an EMPTY FSkeletalMeshLODModel (no sections, so no soft vertices) alongside it. The
				// LOD-model channel therefore reads empty here, and CompareVertices refuses empty reads as a
				// double read failure -- observe the channel that actually carries the transient data.
				const TArray<FVector3f> CombinedVertsBefore = SkelMeshToolTest::ReadMeshDescriptionVertices(Combined, 0);
				if (!TestTrue(TEXT("The combined mesh has LOD0 mesh-description vertices"), !CombinedVertsBefore.IsEmpty()))
				{
					return;
				}

				TSharedPtr<FFaceState> FaceState = SkelMeshToolTest::RequireArchetypeFaceState(*this);
				if (!FaceState.IsValid())
				{
					return;
				}
				TArray<FVector3f> DirectBaseline;
				if (!ReadDirectNeckTargets(Combined, DirectBaseline))
				{
					return;
				}
				const MeshOps::FNeckAdaptInputs Inputs = MeshOps::SnapshotNeckAdaptInputs(
					Combined, SharedModels->CombinedArchetypeDna.ToSharedRef(), FaceState->GetModelOrientation(), SharedModels->FaceArchetypeDna.Get());
				if (!TestTrue(TEXT("Fixture with a complete head prefix produced nonempty snapshot targets"), !Inputs.CombinedVertices.IsEmpty()))
				{
					return;
				}

				const int32 JointCount = SharedModels->CombinedArchetypeDna->GetJointCount();
				TestTrue(TEXT("Snapshot produced body joints"), Inputs.BodyJoints.Num() > 0);
				TestTrue(FString::Printf(TEXT("Body joints (%d) do not exceed the combined DNA joint count (%d)"), Inputs.BodyJoints.Num(), JointCount),
					Inputs.BodyJoints.Num() <= JointCount);
				TestEqual(TEXT("Combined vertices match the LOD0 mesh description"),
					Inputs.CombinedVertices.Num(), Combined->GetMeshDescription(0)->Vertices().Num());

				const MeshOps::FNeckAdaptInputs YUpInputs = MeshOps::SnapshotNeckAdaptInputs(
					Combined, SharedModels->CombinedArchetypeDna.ToSharedRef(), EMetaHumanCharacterOrientation::Y_UP, SharedModels->FaceArchetypeDna.Get());
				const MeshOps::FNeckAdaptInputs ZUpInputs = MeshOps::SnapshotNeckAdaptInputs(
					Combined, SharedModels->CombinedArchetypeDna.ToSharedRef(), EMetaHumanCharacterOrientation::Z_UP, SharedModels->FaceArchetypeDna.Get());
				TestEqual(TEXT("Y-up snapshot vertex count"), YUpInputs.CombinedVertices.Num(), CombinedVertsBefore.Num());
				TestEqual(TEXT("Z-up snapshot vertex count"), ZUpInputs.CombinedVertices.Num(), CombinedVertsBefore.Num());
				for (int32 VertexIndex = 0; VertexIndex < CombinedVertsBefore.Num(); ++VertexIndex)
				{
					const FVector3f Position = DirectBaseline[VertexIndex];
					if (YUpInputs.CombinedVertices.IsValidIndex(VertexIndex) && ZUpInputs.CombinedVertices.IsValidIndex(VertexIndex))
					{
						TestTrue(TEXT("Y-up vertex maps UE (X,Y,Z) to (X,Z,Y)"),
							YUpInputs.CombinedVertices[VertexIndex].Equals(FVector3f(Position.X, Position.Z, Position.Y), RestoredTolerance));
						TestTrue(TEXT("Z-up vertex preserves the existing Y sign flip"),
							ZUpInputs.CombinedVertices[VertexIndex].Equals(FVector3f(Position.X, -Position.Y, Position.Z), RestoredTolerance));
					}
				}

				TArray<FTransform> ComponentTransforms;
				FAnimationRuntime::FillUpComponentSpaceTransforms(Combined->GetRefSkeleton(),
					Combined->GetRefSkeleton().GetRawRefBonePose(), ComponentTransforms);
				int32 SnapshotJointIndex = 0;
				for (int32 JointIndex = 0; JointIndex < JointCount; ++JointIndex)
				{
					const FName JointName(*SharedModels->CombinedArchetypeDna->GetJointName(JointIndex));
					const int32 BoneIndex = Combined->GetRefSkeleton().FindBoneIndex(JointName);
					if (!ComponentTransforms.IsValidIndex(BoneIndex))
					{
						continue;
					}
					if (YUpInputs.BodyJoints.IsValidIndex(SnapshotJointIndex) && ZUpInputs.BodyJoints.IsValidIndex(SnapshotJointIndex))
					{
						const FVector Translation = ComponentTransforms[BoneIndex].GetTranslation();
						TestTrue(TEXT("Y-up joint translation uses the same axes as vertices"),
							YUpInputs.BodyJoints[SnapshotJointIndex].GetOrigin().Equals(
								FVector3f(Translation.X, Translation.Z, Translation.Y), RestoredTolerance));
						FTransform LegacyTransform = ComponentTransforms[BoneIndex];
						const FQuat LegacyRotation(FRotator(0.0f, 180.0f, 0.0f));
						LegacyTransform.SetLocation(LegacyRotation.RotateVector(LegacyTransform.GetLocation()));
						LegacyTransform.ConcatenateRotation(LegacyRotation);
						LegacyTransform.NormalizeRotation();
						TestTrue(TEXT("Z-up joint matrix preserves the existing conversion"),
							ZUpInputs.BodyJoints[SnapshotJointIndex].Equals(FMatrix44f(LegacyTransform.ToMatrixWithScale()), RestoredTolerance));
					}
					++SnapshotJointIndex;
				}
				TestEqual(TEXT("Y-up snapshot joint count"), YUpInputs.BodyJoints.Num(), SnapshotJointIndex);
				TestEqual(TEXT("Z-up snapshot joint count"), ZUpInputs.BodyJoints.Num(), SnapshotJointIndex);

				TestTrue(TEXT("Snapshotting left the combined mesh byte-untouched"),
					SkelMeshToolTest::CompareVertices(CombinedVertsBefore, SkelMeshToolTest::ReadMeshDescriptionVertices(Combined, 0), UntouchedTolerance));

				// AdaptNeckState is pure state math over the snapshot: new state out, input untouched.
				const FSharedBuffer FaceBefore = SkelMeshToolTest::SerializeFaceState(*FaceState);

				const TSharedRef<FFaceState> Adapted = MeshOps::AdaptNeckState(*FaceState, Inputs);

				TestTrue(TEXT("The input face state is byte-unchanged"),
					SkelMeshToolTest::AreBuffersEqual(FaceBefore, SkelMeshToolTest::SerializeFaceState(*FaceState)));
				TestFalse(TEXT("AdaptNeckState returned a distinct state object"), &Adapted.Get() == FaceState.Get());
				if (!SkelMeshToolTest::BuffersDiffer(FaceBefore, SkelMeshToolTest::SerializeFaceState(*Adapted)))
				{
					// Against an archetype-shaped combined mesh the adapt may be a near-identity: report it
					// instead of pinning either outcome (characterize, don't pin).
					AddInfo(TEXT("AdaptNeckState returned a byte-identical state for the archetype-shaped inputs (identity adapt)."));
				}
			});

			It("AdaptNeckState's result survives a Serialize/Deserialize round trip: a body-matched target evaluates identically", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}
				if (!SharedModels->CombinedArchetypeDna.IsValid())
				{
					AddError(TEXT("The shared models carry no combined archetype DNA"));
					return;
				}
				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(true, true);
				if (!Fixture.HasFace() || !Fixture.HasBody())
				{
					AddError(TEXT("Failed to build the working mesh fixture"));
					return;
				}
				USkeletalMesh* Combined = FMetaHumanCharacterMeshMerge::MergeHeadAndBody_CreateTransient(
					Fixture.FaceMesh.Get(), Fixture.BodyMesh.Get(), GetTransientPackage(), ELodUpdateOption::LOD0Only);
				if (!Combined)
				{
					AddWarning(TEXT("SKIPPED: MergeHeadAndBody_CreateTransient failed (LOD pairing or geometry-script asset creation unavailable)."));
					return;
				}
				TStrongObjectPtr<USkeletalMesh> CombinedOwner(Combined);
				const FSkeletalMeshModel* CombinedModel = Combined->GetImportedModel();
				if (!CombinedModel || CombinedModel->LODModels.IsEmpty() || !Combined->HasMeshDescription(0))
				{
					AddWarning(TEXT("SKIPPED: the transient merged mesh lacks an imported model or LOD0 mesh description, so SnapshotNeckAdaptInputs cannot be fed safely."));
					return;
				}
				TSharedPtr<FFaceState> FaceState = SkelMeshToolTest::RequireArchetypeFaceState(*this);
				if (!FaceState.IsValid())
				{
					return;
				}
				TArray<FVector3f> DirectBaseline;
				if (!ReadDirectNeckTargets(Combined, DirectBaseline))
				{
					return;
				}
				const MeshOps::FNeckAdaptInputs Inputs = MeshOps::SnapshotNeckAdaptInputs(
					Combined, SharedModels->CombinedArchetypeDna.ToSharedRef(), FaceState->GetModelOrientation(), SharedModels->FaceArchetypeDna.Get());
				if (!TestTrue(TEXT("Fixture with a complete head prefix produced nonempty snapshot targets"), !Inputs.CombinedVertices.IsEmpty()))
				{
					return;
				}

				const TSharedRef<FFaceState> Adapted = MeshOps::AdaptNeckState(*FaceState, Inputs);

				// Serialization retains neck-adapted per-patch scale, translation, rotation, PCA, and deltas.
				// Fitted body state, joints, scale, and compatibility settings come from the restore target, not the
				// archive.
				const FSharedBuffer Archive = SkelMeshToolTest::SerializeFaceState(*Adapted);
				if (!TestTrue(TEXT("The adapted face state serialized"), Archive.GetSize() > 0))
				{
					return;
				}

				// Before setting body joints/vertices, enable compatibility evaluation so the first combine uses per-patch
				// arithmetic, not blend-mask baking.
				// These calls restore unserialized body state/joints/scale/deltas without repeating AdaptNeck;
				// LockBodyFaceState already defaults to false.
				TSharedRef<FFaceState> Target = MakeShared<FFaceState>(*FaceState);
				FMetaHumanCharacterIdentity::FSettings TargetSettings = Target->GetSettings();
				TargetSettings.SetCompatibilityEvaluation(true);
				Target->SetSettings(TargetSettings);
				Target->SetBodyJointsAndBodyFaceVertices(Inputs.BodyJoints, Inputs.CombinedVertices);

				if (!TestTrue(TEXT("The archive deserialized into the body-matched target"), Target->Deserialize(Archive)))
				{
					return;
				}

				TestTrue(TEXT("Re-serializing the round-tripped state reproduces the archive bytes"),
					SkelMeshToolTest::AreBuffersEqual(Archive, SkelMeshToolTest::SerializeFaceState(*Target)));

				// With matching body context, the restored face should produce identical evaluated vertices and normals.
				const FMetaHumanRigEvaluatedState EvaluatedBefore = Adapted->Evaluate();
				const FMetaHumanRigEvaluatedState EvaluatedAfter = Target->Evaluate();
				TestTrue(TEXT("Evaluate vertices are identical after the round trip"),
					SkelMeshToolTest::CompareVertices(EvaluatedBefore.Vertices, EvaluatedAfter.Vertices, UntouchedTolerance));
				TestTrue(TEXT("Evaluate vertex normals are identical after the round trip"),
					SkelMeshToolTest::CompareVertices(EvaluatedBefore.VertexNormals, EvaluatedAfter.VertexNormals, UntouchedTolerance));

				// Report byte-identical adaptation so a passing round trip is not mistaken for a nontrivial adaptation test.
				if (!SkelMeshToolTest::BuffersDiffer(SkelMeshToolTest::SerializeFaceState(*FaceState), Archive))
				{
					AddInfo(TEXT("The adapt was byte-identity for the archetype-shaped inputs; the round trip is exercised but the adapt payload is trivial."));
				}
			});
		});

		Describe("DNA apply", [this]()
		{
			It("UpdateBodyMeshFromDnaInPlace writes DNA, joints and base mesh for compatible DNA", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FBodyState> BaseState;
				TArray<FVector3f> BaselineLod0;
				if (!PrepareBodyFixture(Fixture, BaseState, BaselineLod0))
				{
					return;
				}

				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BaseState);
				if (!Reshaped.IsValid())
				{
					return;
				}

				// Builds edited body DNA over a private archetype for fixture consistency; StateToDna itself does not need a private base.
				TSharedPtr<IDNAReader> PrivateBaseDna = MakePrivateArchetypeDna(/*bInFace*/ false);
				if (!PrivateBaseDna.IsValid())
				{
					return;
				}
				TSharedPtr<IDNAReader> StateDna = StateOps::BodyStateToDna(*Reshaped, PrivateBaseDna);
				if (!StateDna.IsValid())
				{
					AddError(TEXT("BodyStateToDna returned no reader for the reshaped state"));
					return;
				}

				const TArray<FVector3f> DnaBefore = SkelMeshToolTest::ReadMeshDnaVertices(Fixture.BodyMesh.Get());
				if (!TestTrue(TEXT("The state DNA differs from the DNA on the mesh"),
					SkelMeshToolTest::VerticesDiffer(DnaBefore, SkelMeshToolTest::ReadDnaLod0Vertices(StateDna), ChangedTolerance)))
				{
					return;
				}

				const bool bUpdated = MeshOps::UpdateBodyMeshFromDnaInPlace(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap, StateDna.ToSharedRef());

				TestTrue(TEXT("The in-place update reported success"), bUpdated);
				TestTrue(TEXT("The mesh DNA user data was rewritten"),
					SkelMeshToolTest::VerticesDiffer(DnaBefore, SkelMeshToolTest::ReadMeshDnaVertices(Fixture.BodyMesh.Get()), ChangedTolerance));
				// This variant sets EUpdateFlags::BaseMesh, so the LOD geometry must follow the DNA.
				TestTrue(TEXT("The base mesh followed the DNA"),
					SkelMeshToolTest::VerticesDiffer(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0), ChangedTolerance));
			});

			It("Incompatible DNA is rejected with no partial write on any channel", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FBodyState> BaseState;
				TArray<FVector3f> BaselineLod0;
				if (!PrepareBodyFixture(Fixture, BaseState, BaselineLod0))
				{
					return;
				}

				const TArray<FVector3f> DnaBefore = SkelMeshToolTest::ReadMeshDnaVertices(Fixture.BodyMesh.Get());
				const TArray<FTransform> RefPoseBefore = SkelMeshToolTest::SnapshotRefPose(Fixture.BodyMesh.Get());

				// Face DNA against a body mesh: the compatibility guard logs the joint mismatch and refuses.
				// Occurrences=0 (at-least-once, count unpinned)
				AddExpectedMessage(TEXT("Joint count mismatch"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
				const bool bUpdated = MeshOps::UpdateBodyMeshFromDnaInPlace(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap, SharedModels->FaceArchetypeDna.ToSharedRef());

				TestFalse(TEXT("The incompatible update reported failure"), bUpdated);

				// Failure must not half-write: geometry, DNA and ref pose all stay byte-identical. Returning
				// false while having changed the mesh is the "reports failure but broke the invariants"
				// variant of the failure mode the observable-side-effect rule targets.
				TestTrue(TEXT("LOD0 vertices untouched after the rejected update"),
					SkelMeshToolTest::CompareVertices(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0), UntouchedTolerance));
				TestTrue(TEXT("Mesh DNA untouched after the rejected update"),
					SkelMeshToolTest::CompareVertices(DnaBefore, SkelMeshToolTest::ReadMeshDnaVertices(Fixture.BodyMesh.Get()), UntouchedTolerance));
				TestTrue(TEXT("Ref pose untouched after the rejected update"),
					SkelMeshToolTest::RefPosesMatch(RefPoseBefore, SkelMeshToolTest::SnapshotRefPose(Fixture.BodyMesh.Get()), RefPoseTolerance));
			});

			It("ApplyDnaToFaceMeshJointsOnly self-apply smoke (base-mesh omission is unprovable in-tier)", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FFaceState> UnusedBaseState;      // required out-param; this smoke row derives nothing from it
				TArray<FVector3f> UnusedBaselineLod0;        // required out-param; the rebuild below re-chunks vertices, so it is incomparable
				if (!PrepareFaceFixture(Fixture, UnusedBaseState, UnusedBaselineLod0))
				{
					return;
				}

				// This smoke test uses archetype face DNA; it does not test DNA from an edited face state.
				TSharedPtr<IDNAReader> PrivateFaceDna = MakePrivateArchetypeDna(/*bInFace*/ true);
				if (!PrivateFaceDna.IsValid())
				{
					return;
				}
				MeshOps::ApplyDnaToFaceMeshJointsOnly(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, PrivateFaceDna.ToSharedRef());

				// UpdateSkelMeshFromDNA always resyncs the map through a full mesh rebuild (PostEditChange),
				// which can reorder and resize the render vertices for any flag combination, not only when
				// BaseMesh is set -- so the pre-apply baseline is incomparable and the smoke reads a fresh capture.
				const TArray<FVector3f> AfterApplyLod0 = SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0);
				TestTrue(TEXT("The mesh still has LOD0 vertices after the joints-only apply"), AfterApplyLod0.Num() > 0);
				TestTrue(TEXT("The mesh still carries readable DNA"), USkelMeshDNAUtils::GetDNAReader(Fixture.FaceMesh.Get()).IsValid());
			});

			It("UpdateBodyMeshFromDnaForBuild writes geometry, DNA and the mesh description", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FBodyState> BaseState;
				TArray<FVector3f> BaselineLod0;
				if (!PrepareBodyFixture(Fixture, BaseState, BaselineLod0))
				{
					return;
				}

				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BaseState);
				if (!Reshaped.IsValid())
				{
					return;
				}

				// StateToDna only reads the base reader; the private copy is kept for consistency with the mesh rows.
				TSharedPtr<IDNAReader> PrivateBaseDna = MakePrivateArchetypeDna(/*bInFace*/ false);
				if (!PrivateBaseDna.IsValid())
				{
					return;
				}
				TSharedPtr<IDNAReader> StateDna = StateOps::BodyStateToDna(*Reshaped, PrivateBaseDna);
				if (!StateDna.IsValid())
				{
					AddError(TEXT("BodyStateToDna returned no reader for the reshaped state"));
					return;
				}

				const TArray<FVector3f> DnaBefore = SkelMeshToolTest::ReadMeshDnaVertices(Fixture.BodyMesh.Get());
				const TArray<FVector3f> DescriptionBefore = SkelMeshToolTest::ReadMeshDescriptionVertices(Fixture.BodyMesh.Get(), 0);
				if (!TestTrue(TEXT("the fixture mesh has readable LOD0 description vertices"), !DescriptionBefore.IsEmpty()))
				{
					return;
				}

				MeshOps::UpdateBodyMeshFromDnaForBuild(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap, StateDna.ToSharedRef(), *Reshaped);

				float MaxDelta = 0.0f;
				TestTrue(TEXT("LOD0 vertices moved"),
					SkelMeshToolTest::VerticesDiffer(BaselineLod0, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0), ChangedTolerance));
				TestTrue(TEXT("Mesh DNA was rewritten"),
					SkelMeshToolTest::VerticesDiffer(DnaBefore, SkelMeshToolTest::ReadMeshDnaVertices(Fixture.BodyMesh.Get()), ChangedTolerance));
				// The build path commits the updated LOD model into the mesh description before asset save.
				const bool bDescriptionFollowed = SkelMeshToolTest::VerticesDiffer(DescriptionBefore, SkelMeshToolTest::ReadMeshDescriptionVertices(Fixture.BodyMesh.Get(), 0), ChangedTolerance, MaxDelta);
				TestTrue(FString::Printf(TEXT("The mesh description followed the build update (max delta %f)"), MaxDelta), bDescriptionFollowed);
			});
		});

		Describe("Conform iteration", [this]()
		{
			It("Single iteration writes LOD0 of both meshes and returns debug bones", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FFaceState> FaceState;
				TSharedPtr<FBodyState> BodyState;
				if (!PrepareDualFixture(Fixture, FaceState, BodyState))
				{
					return;
				}

				// Normalize both meshes, then build a different iteration payload: a moved face and
				// a reshaped body, exactly what an autorig iteration hands back.
				MeshOps::ReproduceFaceMesh(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, *FaceState, FaceState->Evaluate(), ELodUpdateOption::All, nullptr, nullptr);
				MeshOps::ReproduceBodyMesh(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap.ToSharedRef(), *BodyState, BodyState->GetVerticesAndVertexNormals(), ELodUpdateOption::All, false, nullptr, nullptr, SharedModels->BodyArchetypeDna.ToSharedRef());
				const TArray<FVector3f> FaceBaseline = SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0);
				const TArray<FVector3f> BodyBaseline = SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0);
				const int32 FaceLastLod = Fixture.FaceMesh->GetLODNum() - 1;
				const int32 BodyLastLod = Fixture.BodyMesh->GetLODNum() - 1;
				const TArray<FVector3f> FaceLastBaseline = (FaceLastLod >= 1) ? SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), FaceLastLod) : TArray<FVector3f>();
				const TArray<FVector3f> BodyLastBaseline = (BodyLastLod >= 1) ? SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), BodyLastLod) : TArray<FVector3f>();

				TSharedPtr<FFaceState> MovedFace = MakeMovedFaceState(*FaceState);
				if (!MovedFace.IsValid())
				{
					return;
				}
				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BodyState);
				if (!Reshaped.IsValid())
				{
					return;
				}

				TArray<FVector3f> JointTranslations;
				TArray<FRotator3f> JointRotations;
				Reshaped->GetNeutralJointTransforms(Reshaped->CopyComponentPose(), JointTranslations, JointRotations);
				if (!TestTrue(TEXT("the body state yields joint transforms"), JointTranslations.Num() > 0 && JointTranslations.Num() == JointRotations.Num()))
				{
					return;
				}

				TArray<FTransform> DebugBones;
				const bool bResult = MeshOps::UpdateMeshesFromConformIteration(
					Fixture.FaceMesh.Get(), Fixture.BodyMesh.Get(), Fixture.FaceDnaMap, Fixture.BodyDnaMap,
					*MovedFace, *Reshaped,
					Reshaped->GetVerticesAndVertexNormals(), MovedFace->Evaluate(),
					JointTranslations, JointRotations, SharedModels->BodyArchetypeDna.ToSharedRef(), DebugBones);

				TestTrue(TEXT("The iteration reported success"), bResult);
				TestTrue(TEXT("Debug bone transforms were produced"), DebugBones.Num() > 0);
				AddInfo(FString::Printf(TEXT("Debug bones: %d for %d state joints"), DebugBones.Num(), JointTranslations.Num()));

				TestTrue(TEXT("Body LOD0 moved"),
					SkelMeshToolTest::VerticesDiffer(BodyBaseline, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0), ChangedTolerance));
				TestTrue(TEXT("Face LOD0 moved"),
					SkelMeshToolTest::VerticesDiffer(FaceBaseline, SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0), ChangedTolerance));

				// The iteration is hard-coded LOD0Only in the tier: the top LODs must be byte-untouched.
				if (FaceLastLod >= 1)
				{
					TestTrue(FString::Printf(TEXT("Face LOD%d is byte-untouched (the iteration is LOD0Only)"), FaceLastLod),
						SkelMeshToolTest::CompareVertices(FaceLastBaseline, SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), FaceLastLod), UntouchedTolerance));
				}
				if (BodyLastLod >= 1)
				{
					TestTrue(FString::Printf(TEXT("Body LOD%d is byte-untouched (the iteration is LOD0Only)"), BodyLastLod),
						SkelMeshToolTest::CompareVertices(BodyLastBaseline, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), BodyLastLod), UntouchedTolerance));
				}
			});

			It("Body with no DNA iterates successfully from the archetype reader", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture;
				TSharedPtr<FFaceState> FaceState;
				TSharedPtr<FBodyState> BodyState;
				if (!PrepareDualFixture(Fixture, FaceState, BodyState))
				{
					return;
				}

				// Normalize both meshes first so the movement below is attributable to the iteration payload.
				MeshOps::ReproduceFaceMesh(Fixture.FaceMesh.Get(), Fixture.FaceDnaMap, *FaceState, FaceState->Evaluate(), ELodUpdateOption::All, nullptr, nullptr);
				MeshOps::ReproduceBodyMesh(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap.ToSharedRef(), *BodyState, BodyState->GetVerticesAndVertexNormals(), ELodUpdateOption::All, false, nullptr, nullptr, SharedModels->BodyArchetypeDna.ToSharedRef());

				// Strip mesh DNA after normalization and before iteration to prove the supplied archetype reader is sufficient.
				if (!StripDnaUserData(Fixture.BodyMesh.Get()))
				{
					return;
				}

				const TArray<FVector3f> FaceBaseline = SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0);
				const TArray<FVector3f> BodyBaseline = SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0);

				TSharedPtr<FFaceState> MovedFace = MakeMovedFaceState(*FaceState);
				if (!MovedFace.IsValid())
				{
					return;
				}
				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BodyState);
				if (!Reshaped.IsValid())
				{
					return;
				}

				TArray<FVector3f> JointTranslations;
				TArray<FRotator3f> JointRotations;
				Reshaped->GetNeutralJointTransforms(Reshaped->CopyComponentPose(), JointTranslations, JointRotations);
				if (!TestTrue(TEXT("the body state yields joint transforms"), JointTranslations.Num() > 0 && JointTranslations.Num() == JointRotations.Num()))
				{
					return;
				}

				// Pre-seed the out-array: success must replace it wholesale (reset-on-entry), not append.
				TArray<FTransform> DebugBones;
				DebugBones.Add(FTransform::Identity);

				const bool bResult = MeshOps::UpdateMeshesFromConformIteration(
					Fixture.FaceMesh.Get(), Fixture.BodyMesh.Get(), Fixture.FaceDnaMap, Fixture.BodyDnaMap,
					*MovedFace, *Reshaped,
					Reshaped->GetVerticesAndVertexNormals(), MovedFace->Evaluate(),
					JointTranslations, JointRotations, SharedModels->BodyArchetypeDna.ToSharedRef(), DebugBones);

				// The iteration consults only the archetype reader: a DNA-less body is not a failure input.
				TestTrue(TEXT("The iteration reported success for a DNA-less body"), bResult);

				// Debug transforms use the reference skeleton and archetype joint table; the result must replace the seeded entry.
				const int32 JointCount = SharedModels->BodyArchetypeDna->GetJointCount();
				TestEqual(TEXT("Debug bones were produced and the pre-seed was replaced (mesh DNA was not consulted)"), DebugBones.Num(), JointCount);

				TestTrue(TEXT("Body LOD0 moved without mesh DNA"),
					SkelMeshToolTest::VerticesDiffer(BodyBaseline, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0), ChangedTolerance));
				TestTrue(TEXT("Face LOD0 moved without mesh DNA"),
					SkelMeshToolTest::VerticesDiffer(FaceBaseline, SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0), ChangedTolerance));
			});

			It("GetDebugBoneTransforms produces transforms and preserves the shared map object", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(false, true);
				if (!Fixture.HasBody())
				{
					AddError(TEXT("Failed to build the working body fixture"));
					return;
				}

				TSharedPtr<FBodyState> BodyState = SkelMeshToolTest::RequireArchetypeBodyState(*this);
				if (!BodyState.IsValid())
				{
					return;
				}

				// The joint-mapping refresh is an explicit change to the shared map. Pass-by-value makes
				// pointer identity vacuous, so prove the refreshed map is still fully usable instead: a
				// second call through it must produce identical transforms.
				TArray<FTransform> DebugBones;
				MeshOps::GetDebugBoneTransforms(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap, *BodyState, SharedModels->BodyArchetypeDna.ToSharedRef(), DebugBones);

				TestTrue(TEXT("Debug bone transforms were produced"), DebugBones.Num() > 0);

				TArray<FTransform> DebugBonesSecond;
				MeshOps::GetDebugBoneTransforms(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap, *BodyState, SharedModels->BodyArchetypeDna.ToSharedRef(), DebugBonesSecond);
				if (TestEqual(TEXT("A second call through the refreshed map produces the same transform count"), DebugBonesSecond.Num(), DebugBones.Num()))
				{
					bool bSameTransforms = true;
					for (int32 BoneIndex = 0; BoneIndex < DebugBones.Num(); ++BoneIndex)
					{
						bSameTransforms &= DebugBones[BoneIndex].Equals(DebugBonesSecond[BoneIndex], 1.0e-6);
					}
					TestTrue(TEXT("A second call through the refreshed map produces identical transforms"), bSameTransforms);
				}
			});

			It("GetDebugBoneTransforms sources joints from the caller-supplied archetype reader regardless of mesh DNA user data", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(false, true);
				if (!Fixture.HasBody())
				{
					AddError(TEXT("Failed to build the working body fixture"));
					return;
				}
				TSharedPtr<FBodyState> BodyState = SkelMeshToolTest::RequireArchetypeBodyState(*this);
				if (!BodyState.IsValid())
				{
					return;
				}

				// Baseline while the mesh still carries its DNA user data.
				TArray<FTransform> WithDna;
				MeshOps::GetDebugBoneTransforms(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap, *BodyState, SharedModels->BodyArchetypeDna.ToSharedRef(), WithDna);
				if (!TestTrue(TEXT("Debug bone transforms were produced with mesh DNA attached"), WithDna.Num() > 0))
				{
					return;
				}

				if (!StripDnaUserData(Fixture.BodyMesh.Get()))
				{
					return;
				}

				// Seed the output to verify successful population replaces it; count equality catches an appended result.
				TArray<FTransform> WithoutDna;
				WithoutDna.Add(FTransform::Identity);
				MeshOps::GetDebugBoneTransforms(Fixture.BodyMesh.Get(), Fixture.BodyDnaMap, *BodyState, SharedModels->BodyArchetypeDna.ToSharedRef(), WithoutDna);

				// The joint source is the caller-supplied archetype reader; mesh-embedded DNA is never read.
				if (TestEqual(TEXT("A DNA-less body produces the same transform count as the with-DNA baseline"), WithoutDna.Num(), WithDna.Num()))
				{
					bool bSameTransforms = true;
					for (int32 BoneIndex = 0; BoneIndex < WithDna.Num(); ++BoneIndex)
					{
						bSameTransforms &= WithDna[BoneIndex].Equals(WithoutDna[BoneIndex], 1.0e-6);
					}
					TestTrue(TEXT("A DNA-less body produces identical transforms to the with-DNA baseline"), bSameTransforms);
				}
			});
		});

		Describe("Physics update", [this]()
		{
			It("Body volumes drive the sphyl and box elements", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(false, true);
				if (!Fixture.HasBody())
				{
					AddError(TEXT("Failed to build the working body fixture"));
					return;
				}

				TSharedPtr<FBodyState> BaseState = SkelMeshToolTest::RequireArchetypeBodyState(*this);
				if (!BaseState.IsValid())
				{
					return;
				}
				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BaseState);
				if (!Reshaped.IsValid())
				{
					return;
				}

				FPhysicsFixture Physics;
				if (!BuildPhysicsFixture(Fixture.BodyMesh.Get(), *Reshaped, /*InUpdatePassCount*/ 1, Physics))
				{
					return;
				}

				MeshOps::UpdatePhysicsAssetFromBodyState(Physics.PhysicsAsset.Get(), *Reshaped);

				// Volume 0 lands on the sphyl: its transform is set to the volume center verbatim.
				const FKSphylElem& UpdatedSphyl = Physics.BodySetup->AggGeom.SphylElems[0];
				TestTrue(FString::Printf(TEXT("Sphyl 0 was moved to the volume center (%s vs %s)"),
					*UpdatedSphyl.GetTransform().GetTranslation().ToString(), *Physics.Volumes[0].Center.ToString()),
					UpdatedSphyl.GetTransform().GetTranslation().Equals(Physics.Volumes[0].Center, 1.0e-3));

				// The sphyl started at the identity transform, so the axis-selection branch is the Z one. The
				// expected sizes are derived from the producer's semantics rather than transcribed from the
				// implementation: Titan reports Extent as a full size (boxMax - boxMin in
				// MetaHumanCreatorBodyAPI::GetPhysicsBodyBoundingBox). The capsule radius is therefore half
				// the larger horizontal size, and the cylinder length is the vertical size minus both
				// hemisphere caps. Idempotence (its own row below) cannot catch a consistently wrong
				// formula; this can.
				{
					const FVector Extent = Physics.Volumes[0].Extent;
					const float ExpectedRadius = static_cast<float>(FMath::Max(FMath::Abs(Extent.X), FMath::Abs(Extent.Y)) * 0.5);
					const float ExpectedLength = static_cast<float>(FMath::Max(FMath::Abs(Extent.Z) - (2.0 * ExpectedRadius), 0.0));
					TestTrue(FString::Printf(TEXT("Sphyl 0 radius follows the volume extent (%f vs expected %f)"), UpdatedSphyl.Radius, ExpectedRadius),
						FMath::IsNearlyEqual(UpdatedSphyl.Radius, ExpectedRadius, 1.0e-3f));
					TestTrue(FString::Printf(TEXT("Sphyl 0 length follows the volume extent (%f vs expected %f)"), UpdatedSphyl.Length, ExpectedLength),
						FMath::IsNearlyEqual(UpdatedSphyl.Length, ExpectedLength, 1.0e-3f));
				}

				if (Physics.Volumes.Num() > 1)
				{
					// Volume 1: the single sphyl consumed volume 0, so the boxes continue at index 0 (the box
					// index is offset by the sphyl count, which keeps the leading boxes reachable).
					const FKBoxElem& UpdatedBox = Physics.BodySetup->AggGeom.BoxElems[0];
					TestTrue(TEXT("Box 0 extents follow volume 1 (Titan Extent and FKBoxElem are both full sizes)"),
						FVector(UpdatedBox.X, UpdatedBox.Y, UpdatedBox.Z).Equals(Physics.Volumes[1].Extent, 1.0e-3));
					TestTrue(FString::Printf(TEXT("Box 0 was moved to the volume center (%s vs %s)"),
						*UpdatedBox.GetTransform().GetTranslation().ToString(), *Physics.Volumes[1].Center.ToString()),
						UpdatedBox.GetTransform().GetTranslation().Equals(Physics.Volumes[1].Center, 1.0e-3));
				}
				else
				{
					AddInfo(TEXT("The state reports a single volume for the fixture bone, so the box branch was not exercised in this run."));
				}
				if (Physics.Volumes.Num() == 2)
				{
					// Volumes exhausted before the second box: it must keep its authored 1x1x1 size.
					const FKBoxElem& UntouchedBox = Physics.BodySetup->AggGeom.BoxElems[1];
					TestTrue(TEXT("Box 1 is untouched when the volumes are exhausted before it"),
						UntouchedBox.X == 1.0f && UntouchedBox.Y == 1.0f && UntouchedBox.Z == 1.0f);
				}
			});

			It("User constraints are exempt from the snap by name", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(false, true);
				if (!Fixture.HasBody())
				{
					AddError(TEXT("Failed to build the working body fixture"));
					return;
				}

				TSharedPtr<FBodyState> BaseState = SkelMeshToolTest::RequireArchetypeBodyState(*this);
				if (!BaseState.IsValid())
				{
					return;
				}
				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BaseState);
				if (!Reshaped.IsValid())
				{
					return;
				}

				FPhysicsFixture Physics;
				if (!BuildPhysicsFixture(Fixture.BodyMesh.Get(), *Reshaped, /*InUpdatePassCount*/ 1, Physics))
				{
					return;
				}

				const FTransform UserFrameBefore = Physics.UserConstraint->DefaultInstance.GetRefFrame(EConstraintFrame::Frame1);
				const FTransform User0FrameBefore = Physics.UserConstraint0->DefaultInstance.GetRefFrame(EConstraintFrame::Frame1);
				const FTransform RegularFrameBefore = Physics.RegularConstraint->DefaultInstance.GetRefFrame(EConstraintFrame::Frame1);

				MeshOps::UpdatePhysicsAssetFromBodyState(Physics.PhysicsAsset.Get(), *Reshaped);

				TestTrue(TEXT("The user constraint frame is untouched"),
					Physics.UserConstraint->DefaultInstance.GetRefFrame(EConstraintFrame::Frame1).Equals(UserFrameBefore, 1.0e-6));
				TestTrue(TEXT("The UserConstraint_0 frame is untouched (the second exempt name)"),
					Physics.UserConstraint0->DefaultInstance.GetRefFrame(EConstraintFrame::Frame1).Equals(User0FrameBefore, 1.0e-6));
				TestFalse(TEXT("The regular constraint frame was snapped (the exemption is name-gated, not blanket)"),
					Physics.RegularConstraint->DefaultInstance.GetRefFrame(EConstraintFrame::Frame1).Equals(RegularFrameBefore, 1.0e-6));
			});

			It("A second update pass is a no-op on the element geometry", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(false, true);
				if (!Fixture.HasBody())
				{
					AddError(TEXT("Failed to build the working body fixture"));
					return;
				}

				TSharedPtr<FBodyState> BaseState = SkelMeshToolTest::RequireArchetypeBodyState(*this);
				if (!BaseState.IsValid())
				{
					return;
				}
				TSharedPtr<FBodyState> Reshaped = SkelMeshToolTest::RequireDistinctPreset(*this, *BaseState);
				if (!Reshaped.IsValid())
				{
					return;
				}

				FPhysicsFixture Physics;
				if (!BuildPhysicsFixture(Fixture.BodyMesh.Get(), *Reshaped, /*InUpdatePassCount*/ 2, Physics))
				{
					return;
				}

				// The update derives everything from the state, so a second pass must land on exactly the
				// same element geometry (the double-commit shape).
				MeshOps::UpdatePhysicsAssetFromBodyState(Physics.PhysicsAsset.Get(), *Reshaped);
				const FTransform SphylAfterFirst = Physics.BodySetup->AggGeom.SphylElems[0].GetTransform();
				const float RadiusAfterFirst = Physics.BodySetup->AggGeom.SphylElems[0].Radius;
				const float LengthAfterFirst = Physics.BodySetup->AggGeom.SphylElems[0].Length;

				MeshOps::UpdatePhysicsAssetFromBodyState(Physics.PhysicsAsset.Get(), *Reshaped);
				TestTrue(TEXT("A second pass is idempotent on the sphyl transform"),
					Physics.BodySetup->AggGeom.SphylElems[0].GetTransform().Equals(SphylAfterFirst, 1.0e-6));
				TestTrue(TEXT("A second pass is idempotent on the sphyl size"),
					FMath::IsNearlyEqual(Physics.BodySetup->AggGeom.SphylElems[0].Radius, RadiusAfterFirst, 1.0e-6f) &&
					FMath::IsNearlyEqual(Physics.BodySetup->AggGeom.SphylElems[0].Length, LengthAfterFirst, 1.0e-6f));
			});
		});

		Describe("Combined face and body mesh", [this]()
		{
			It("The merge produces a combined asset without changing its inputs", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(true, true);
				if (!Fixture.HasFace() || !Fixture.HasBody())
				{
					AddError(TEXT("Failed to build the working mesh fixture"));
					return;
				}

				// The asset merge (what MeshOps forwards to) uses the full body/face LOD pairing.
				// Premise-check the LOD counts rather than let the merge fail opaquely.
				if (Fixture.FaceMesh->GetLODNum() < MergeRequiredFaceLods || Fixture.BodyMesh->GetLODNum() < MergeRequiredBodyLods)
				{
					AddWarning(FString::Printf(TEXT("SKIPPED: the merge LOD pairing needs face>=%d/body>=%d LODs, fixture has %d/%d."),
						MergeRequiredFaceLods, MergeRequiredBodyLods, Fixture.FaceMesh->GetLODNum(), Fixture.BodyMesh->GetLODNum()));
					return;
				}
				if (!Fixture.FaceMesh->HasMeshDescription(1) || !Fixture.BodyMesh->HasMeshDescription(0))
				{
					AddWarning(TEXT("SKIPPED: the fixture meshes lack the mesh descriptions the merge reads."));
					return;
				}

				const TArray<FVector3f> FaceBefore = SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0);
				const TArray<FVector3f> BodyBefore = SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0);

				const FString AssetPath = FString::Printf(TEXT("/Temp/MetaHumanTechToolsTests/Combined_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
				USkeletalMesh* Combined = MeshOps::CreateCombinedFaceAndBodyMesh(Fixture.FaceMesh.Get(), Fixture.BodyMesh.Get(), AssetPath);

				if (!TestNotNull(TEXT("The merge produced a combined mesh"), Combined))
				{
					return;
				}
				TStrongObjectPtr<USkeletalMesh> CombinedOwner(Combined);

				TestTrue(TEXT("The combined mesh is a distinct object"), Combined != Fixture.FaceMesh.Get() && Combined != Fixture.BodyMesh.Get());

				// LOD0 pairing is body LOD0 + face LOD1, appended without welding, so the mesh-description
				// vertex counts must sum exactly.
				if (Combined->HasMeshDescription(0))
				{
					const int32 ExpectedVerts =
						Fixture.BodyMesh->GetMeshDescription(0)->Vertices().Num() +
						Fixture.FaceMesh->GetMeshDescription(1)->Vertices().Num();
					TestEqual(TEXT("Combined LOD0 vertex count is the exact sum of body LOD0 + face LOD1"),
						Combined->GetMeshDescription(0)->Vertices().Num(), ExpectedVerts);
				}
				else
				{
					AddWarning(TEXT("The combined mesh has no LOD0 mesh description to count against."));
				}

				// Measurement user-data attachment is the callers' job. The merge itself must not touch its
				// inputs in any observable way.
				TestTrue(TEXT("The face input is byte-untouched"),
					SkelMeshToolTest::CompareVertices(FaceBefore, SkelMeshToolTest::ReadLodModelVertices(Fixture.FaceMesh.Get(), 0), UntouchedTolerance));
				TestTrue(TEXT("The body input is byte-untouched"),
					SkelMeshToolTest::CompareVertices(BodyBefore, SkelMeshToolTest::ReadLodModelVertices(Fixture.BodyMesh.Get(), 0), UntouchedTolerance));

				// Release and collect so repeated runs do not accumulate /Temp asset packages.
				CombinedOwner.Reset();
				CollectGarbage(RF_NoFlags);
			});
		});

		Describe("Data extract for conforming", [this]()
		{
			It("Skeletal template yields the requested parts with model-sized vertex sets", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(true, false);
				if (!Fixture.HasFace())
				{
					AddError(TEXT("Failed to build the working face fixture"));
					return;
				}

				// The archetype face mesh is its own valid conforming template (the round-trip callers do
				// exactly this when re-importing an exported mesh).
				UMetaHumanSkeletalMeshEditTool::FConformTemplateMeshes TemplateMeshes{ Fixture.FaceMesh.Get() };
				// Asks for every part the standard layout carries; the extraction skips any the character lacks.
				UMetaHumanSkeletalMeshEditTool::FImportFromTemplateParams ImportParams;
				ImportParams.PartsToFit = { SkelMeshToolTest::LeftEyePartName, SkelMeshToolTest::RightEyePartName, SkelMeshToolTest::TeethPartName };

				TMap<FName, TArray<FVector3f>> Vertices;
				SkelMeshToolTest::TestImportErrorCode(*this, TEXT("Skeletal template extraction"),
					MeshOps::GetDataForConforming(*SharedModels, TemplateMeshes, ImportParams, Vertices),
					UMetaHumanSkeletalMeshEditTool::EImportErrorCode::Success);

				if (const TArray<FVector3f>* HeadVertices = Vertices.Find(SkelMeshToolTest::HeadPartName))
				{
					TestEqual(TEXT("Head vertex count matches the identity model's LOD0 head"),
						HeadVertices->Num(), StateOps::GetNumFaceLOD0MeshVertices(*SharedModels, SkelMeshToolTest::HeadPartName));
				}
				else
				{
					AddError(TEXT("Extraction succeeded without a Head entry"));
				}
				TestTrue(TEXT("Left eye extracted"), Vertices.Contains(SkelMeshToolTest::LeftEyePartName));
				TestTrue(TEXT("Right eye extracted"), Vertices.Contains(SkelMeshToolTest::RightEyePartName));
				TestTrue(TEXT("Teeth extracted"), Vertices.Contains(SkelMeshToolTest::TeethPartName));

				// PartsToFit gates the outputs: head only when nothing else is asked for.
				ImportParams.PartsToFit.Reset();
				TMap<FName, TArray<FVector3f>> HeadOnly;
				SkelMeshToolTest::TestImportErrorCode(*this, TEXT("Head-only extraction"),
					MeshOps::GetDataForConforming(*SharedModels, TemplateMeshes, ImportParams, HeadOnly),
					UMetaHumanSkeletalMeshEditTool::EImportErrorCode::Success);
				TestEqual(TEXT("Only the head is extracted when no other parts are asked for"), HeadOnly.Num(), 1);
				TestTrue(TEXT("And that one entry is the head"), HeadOnly.Contains(SkelMeshToolTest::HeadPartName));
			});

			It("A template that is neither skeletal nor static fails cleanly with empty outs", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				// Plain UObject and UDataAsset are both marked abstract in this engine build and cannot be
				// constructed directly, so UPhysicsAsset (already used elsewhere in this file) stands in for
				// a concrete, non-mesh UObject.
				UObject* NotAMesh = NewObject<UPhysicsAsset>(GetTransientPackage());
				UMetaHumanSkeletalMeshEditTool::FConformTemplateMeshes TemplateMeshes{ NotAMesh };
				UMetaHumanSkeletalMeshEditTool::FImportFromTemplateParams ImportParams;

				AddExpectedError(TEXT("Template Mesh is invalid"), EAutomationExpectedErrorFlags::Contains, 1);

				TMap<FName, TArray<FVector3f>> Vertices;
				// Pre-seed to prove the out-param hygiene: failure must leave it empty, not merely unchanged.
				Vertices.Add(SkelMeshToolTest::HeadPartName, { FVector3f::ZeroVector });

				SkelMeshToolTest::TestImportErrorCode(*this, TEXT("Invalid template"),
					MeshOps::GetDataForConforming(*SharedModels, TemplateMeshes, ImportParams, Vertices),
					UMetaHumanSkeletalMeshEditTool::EImportErrorCode::InvalidInputData);
				TestEqual(TEXT("Out map is empty on failure"), Vertices.Num(), 0);
			});

			It("Body joints extract against a body mesh with joint-count-sized arrays", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(false, true);
				if (!Fixture.HasBody())
				{
					AddError(TEXT("Failed to build the working body fixture"));
					return;
				}

				TArray<FVector3f> Translations;
				TArray<FVector3f> Rotations;
				SkelMeshToolTest::TestImportErrorCode(*this, TEXT("Joint extraction from the body mesh"),
					MeshOps::GetJointsForBodyConformingFromMesh(*SharedModels, Fixture.BodyMesh.Get(), Translations, Rotations),
					UMetaHumanSkeletalMeshEditTool::EImportErrorCode::Success);

				const int32 JointCount = SharedModels->BodyArchetypeDna->GetJointCount();
				TestEqual(TEXT("Translation count matches the body archetype DNA joint count"), Translations.Num(), JointCount);

				// Size outputs by DNA joints, not skeleton bones, so no entries remain unwritten.
				TestEqual(TEXT("Rotation count matches the translation count (joint-count sizing)"), Rotations.Num(), Translations.Num());
			});

			It("Joint extraction from a face mesh reports InvalidInputBones", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(true, false);
				if (!Fixture.HasFace())
				{
					AddError(TEXT("Failed to build the working face fixture"));
					return;
				}

				AddExpectedError(TEXT("must be consistent with MetaHuman topology"), EAutomationExpectedErrorFlags::Contains, 1);

				TArray<FVector3f> Translations;
				TArray<FVector3f> Rotations;
				SkelMeshToolTest::TestImportErrorCode(*this, TEXT("Joint extraction from a face mesh"),
					MeshOps::GetJointsForBodyConformingFromMesh(*SharedModels, Fixture.FaceMesh.Get(), Translations, Rotations),
					UMetaHumanSkeletalMeshEditTool::EImportErrorCode::InvalidInputBones);

				// This path honors the same "empty on every non-Success return" contract as the DNA-based
				TestTrue(TEXT("Both out-arrays are empty on the non-Success return"), Translations.IsEmpty() && Rotations.IsEmpty());
			});

			It("Null inputs report GeneralError with the documented logs", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				// Both null-input guards log a "... not provided." error. The pattern is registered once for
				// both hits (registering the same pattern twice is itself an automation error).
				AddExpectedError(TEXT("not provided"), EAutomationExpectedErrorFlags::Contains, 2);

				{
					TArray<FVector3f> Translations;
					TArray<FVector3f> Rotations;
					SkelMeshToolTest::TestImportErrorCode(*this, TEXT("Joint extraction from a null mesh"),
						MeshOps::GetJointsForBodyConformingFromMesh(*SharedModels, nullptr, Translations, Rotations),
						UMetaHumanSkeletalMeshEditTool::EImportErrorCode::GeneralError);
					TestTrue(TEXT("Outs are empty for the null-mesh guard"), Translations.IsEmpty() && Rotations.IsEmpty());
				}

				{
					TArray<FVector3f> Vertices;
					SkelMeshToolTest::TestImportErrorCode(*this, TEXT("Body-mesh extraction with a null body template"),
						MeshOps::GetMeshForBodyConformingFromMeshes(*SharedModels, nullptr, nullptr, /*bMatchVerticesByUVs*/ false, Vertices),
						UMetaHumanSkeletalMeshEditTool::EImportErrorCode::GeneralError);
					TestTrue(TEXT("Out vertices are empty for the null-template guard"), Vertices.IsEmpty());
				}
			});

			It("Body+head meshes combine into the combined-DNA vertex layout", [this]()
			{
				if (!SharedModels || !PristineMeshes)
				{
					return;
				}

				if (!SharedModels->CombinedArchetypeDna.IsValid())
				{
					AddError(TEXT("The shared models carry no combined archetype DNA"));
					return;
				}

				FFixture Fixture = SkelMeshToolTest::MakeWorkingMeshes(true, true);
				if (!Fixture.HasFace() || !Fixture.HasBody())
				{
					AddError(TEXT("Failed to build the working mesh fixture"));
					return;
				}

				TArray<FVector3f> Vertices;
				SkelMeshToolTest::TestImportErrorCode(*this, TEXT("Body+head extraction"),
					MeshOps::GetMeshForBodyConformingFromMeshes(*SharedModels, Fixture.BodyMesh.Get(), Fixture.FaceMesh.Get(), /*bMatchVerticesByUVs*/ false, Vertices),
					UMetaHumanSkeletalMeshEditTool::EImportErrorCode::Success);

				// The head verts are remapped into the combined layout via GetBodyToCombinedMapping, so the
				// final array must be sized to the body model's own combined LOD0 count. That is the same
				// source the mapping and the DNA-based sibling extraction use, and it is not guaranteed to
				// agree with the combined archetype DNA reader's own raw vertex count.
				TestEqual(TEXT("Output is sized to the combined LOD0 vertex count"),
					Vertices.Num(), StateOps::GetNumBodyLOD0MeshVertices(*SharedModels, /*bInCombined*/ true));

				// Size alone cannot catch a misplaced scatter. Extract the body alone (null head template) and
				// verify every mapped index of the combined output carries exactly that body vertex. This is
				// the same per-index oracle the StateOps suite uses for the DNA variant.
				TArray<FVector3f> BodyOnly;
				SkelMeshToolTest::TestImportErrorCode(*this, TEXT("Body-only extraction (scatter oracle)"),
					MeshOps::GetMeshForBodyConformingFromMeshes(*SharedModels, Fixture.BodyMesh.Get(), nullptr, /*bMatchVerticesByUVs*/ false, BodyOnly),
					UMetaHumanSkeletalMeshEditTool::EImportErrorCode::Success);

				const TArray<int32> Mapping = StateOps::GetBodyToCombinedMapping(*SharedModels);
				if (TestEqual(TEXT("The body-to-combined mapping is body-count sized"), Mapping.Num(), BodyOnly.Num()))
				{
					// Exact equality on purpose: the scatter is a verbatim copy of the same deterministic
					// reads, so any difference is a wrong index, not float noise. First mismatch reported
					// for diagnosability.
					int32 FirstMismatch = INDEX_NONE;
					for (int32 VertexIndex = 0; VertexIndex < Mapping.Num(); ++VertexIndex)
					{
						if (!Vertices.IsValidIndex(Mapping[VertexIndex]) || Vertices[Mapping[VertexIndex]] != BodyOnly[VertexIndex])
						{
							FirstMismatch = VertexIndex;
							break;
						}
					}
					TestTrue(FString::Printf(TEXT("Every mapped combined index carries exactly its body vertex (first mismatch: %d)"), FirstMismatch),
						FirstMismatch == INDEX_NONE);
				}
			});
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
