// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/MeshPaintGpuTestUtils.h"

#include "Algo/AnyOf.h"
#include "AssetCompilingManager.h"
#include "Components/StaticMeshComponent.h"
#include "Editor.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "ImageCore.h"
#include "ImageCoreUtils.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialInstanceBuildData.h"
#include "Materials/MaterialInstanceConstantBuildData.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#include "Materials/MaterialInstanceConstant.h"
#include "MeshDescription.h"
#include "MeshPaintTextureData.h"
#include "MeshPaintGpuSubsystem.h"
#include "MeshPaintStrokeUtils.h"
#include "MeshPaintGpuUtils.h"
#include "RHIShaderPlatform.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshResources.h"
#include "Templates/Function.h"
#include "UObject/Package.h"

#if WITH_EDITORONLY_DATA
#include "RenderCooker/TextureBuildData.h"
#endif

#if WITH_EDITOR
#include "Materials/MaterialExpressionStaticSwitchParameter.h"
#endif

namespace UE::MeshPaintingGpu::Tests
{
	FImage GetSourceImage(UTexture* InTexture)
	{
		FImage Image;
		InTexture->GetPartial<FTextureBuildData>().Source.GetMipImage(Image, 0);
		return Image;
	}

	int32 CountDifferentTexels(FImage const& InA, FImage const& InB, const int32 InTolerance)
	{
		// Two images that could not be read are both empty, and are not the same for that.
		if (InA.Format != ERawImageFormat::BGRA8 || InB.Format != ERawImageFormat::BGRA8 || InA.SizeX != InB.SizeX || InA.SizeY != InB.SizeY
			|| InA.SizeX <= 0 || InA.SizeY <= 0)
		{
			return -1;
		}

		int32 NumDifferent = 0;
		const TArrayView64<const FColor> TexelsA = InA.AsBGRA8();
		const TArrayView64<const FColor> TexelsB = InB.AsBGRA8();
		for (int64 TexelIndex = 0; TexelIndex < TexelsA.Num(); ++TexelIndex)
		{
			FColor const& A = TexelsA[TexelIndex];
			FColor const& B = TexelsB[TexelIndex];
			if (FMath::Abs((int32)A.R - B.R) > InTolerance || FMath::Abs((int32)A.G - B.G) > InTolerance || FMath::Abs((int32)A.B - B.B) > InTolerance || FMath::Abs((int32)A.A - B.A) > InTolerance)
			{
				++NumDifferent;
			}
		}
		return NumDifferent;
	}

	bool IsNearColor(FColor const& InA, FColor const& InB, const int32 InTolerance)
	{
		return FMath::Abs((int32)InA.R - InB.R) <= InTolerance && FMath::Abs((int32)InA.G - InB.G) <= InTolerance
			&& FMath::Abs((int32)InA.B - InB.B) <= InTolerance && FMath::Abs((int32)InA.A - InB.A) <= InTolerance;
	}

	FMeshPaintBrush MakeHardBrush(const float InRadius)
	{
		FMeshPaintBrush Brush;
		Brush.Radius = InRadius;
		Brush.Strength = 1.0f;
		Brush.Falloff = 0.0f;
		Brush.PaintColor = FLinearColor(1.0f, 0.0f, 0.0f, 1.0f);
		return Brush;
	}

	TArray<FMeshPaintDab> MakeDabLine(FVector const& InCenter, FVector const& InNormal, const int32 InNumDabs, const double InSpacing)
	{
		TArray<FMeshPaintDab> Dabs;
		for (int32 DabIndex = 0; DabIndex < InNumDabs; ++DabIndex)
		{
			FMeshPaintDab& Dab = Dabs.AddDefaulted_GetRef();
			Dab.Location = InCenter + FVector(((double)DabIndex - (double)(InNumDabs - 1) * 0.5) * InSpacing, 0.0, 0.0);
			Dab.Normal = InNormal;
		}
		return Dabs;
	}

	FMeshPaintBrush MakeTestBrush(const float InFalloff)
	{
		FMeshPaintBrush Brush;
		Brush.Radius = 30.0f;
		Brush.Strength = 0.5f;
		Brush.Falloff = InFalloff;
		Brush.PaintColor = FLinearColor(1.0f, 0.2f, 0.0f, 1.0f);
		return Brush;
	}

	template<typename ExpressionType>
	static ExpressionType* AddTestExpression(UMaterial& InOutMaterial)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&InOutMaterial);
		InOutMaterial.GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Expression);
		Expression->Material = &InOutMaterial;
		return Expression;
	}

	UMaterial* MakeTestMaterial(TConstArrayView<FTestTextureSample> InSamples, const bool bInStaticSwitch, const bool bInRuntimeVirtualTextureOutput)
	{
		UMaterial* Material = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);

		UMaterialExpression* Sum = nullptr;
		for (FTestTextureSample const& Sample : InSamples)
		{
			UMaterialExpressionTextureSample* SampleExpression = nullptr;
			if (Sample.ParameterName.IsNone())
			{
				SampleExpression = AddTestExpression<UMaterialExpressionTextureSample>(*Material);
			}
			else
			{
				UMaterialExpressionTextureSampleParameter2D* Parameter = AddTestExpression<UMaterialExpressionTextureSampleParameter2D>(*Material);
				Parameter->ParameterName = Sample.ParameterName;
				SampleExpression = Parameter;
			}
			SampleExpression->Texture = Sample.Texture;
			SampleExpression->AutoSetSampleType();
			SampleExpression->IsDefaultMeshpaintTexture = Sample.bDefaultPaintTexture;
			if (Sample.bCoordinateNode)
			{
				UMaterialExpressionTextureCoordinate* Coordinate = AddTestExpression<UMaterialExpressionTextureCoordinate>(*Material);
				Coordinate->CoordinateIndex = Sample.UVChannel;
				SampleExpression->Coordinates.Connect(0, Coordinate);
			}
			else
			{
				SampleExpression->ConstCoordinate = (uint8)Sample.UVChannel;
			}

			if (Sum == nullptr)
			{
				Sum = SampleExpression;
			}
			else
			{
				UMaterialExpressionAdd* Add = AddTestExpression<UMaterialExpressionAdd>(*Material);
				Add->A.Connect(0, Sum);
				Add->B.Connect(0, SampleExpression);
				Sum = Add;
			}
		}
		if (Sum != nullptr && bInStaticSwitch)
		{
			UMaterialExpressionStaticSwitchParameter* Switch = AddTestExpression<UMaterialExpressionStaticSwitchParameter>(*Material);
			Switch->ParameterName = GTestStaticSwitchName;
			Switch->DefaultValue = false;
			Switch->A.Connect(0, Sum);
			Switch->B.Connect(0, Sum);
			Sum = Switch;
		}
		if (Sum != nullptr)
		{
			Material->GetEditorOnlyData()->EmissiveColor.Connect(0, Sum);
		}
		if (bInRuntimeVirtualTextureOutput)
		{
			// The expression class is not exported, so it is found by name. Its presence alone makes the material write to a runtime
			// virtual texture.
			UClass* OutputClass = FindObject<UClass>(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("MaterialExpressionRuntimeVirtualTextureOutput")));
			if (OutputClass == nullptr)
			{
				// A test that asks for the output fails without it, rather than skipping.
				UE_LOGF(LogMeshPaintGpu, Display, "Test material: the runtime virtual texture output class was not found.");
				return nullptr;
			}
			UMaterialExpression* Output = NewObject<UMaterialExpression>(Material, OutputClass);
			Material->GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Output);
			Output->Material = Material;
		}

		// The engine plane is a Nanite mesh, and a material without the usage logs a warning when the plane uses it. The usage
		// can't be added once the material is compiled.
		Material->SetUsageByFlag(MATUSAGE_Nanite, true);
		Material->PreEditChange(nullptr);
		Material->PostEditChange();
		FAssetCompilingManager::Get().FinishAllCompilation();

		for (FTestTextureSample const& Sample : InSamples)
		{
			if (!DoesMaterialUseTexture(Material, Sample.Texture))
			{
				return nullptr;
			}
		}
		return Material;
	}

	UMaterialInstanceConstant* MakeTestMaterialInstance(UMaterialInterface* InParent, const FName InParameterName, UTexture* InTexture, const bool bInOwnStaticPermutation)
	{
		UMaterialInstanceConstant* Instance = NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient);
		Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(InParent);
		if (!InParameterName.IsNone())
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetTextureParameterValueEditorOnly(FMaterialParameterInfo(InParameterName), InTexture);
		}
		if (bInOwnStaticPermutation)
		{
			Instance->GetPartial<FMaterialInstanceBuildData>().SetStaticSwitchParameterValueEditorOnly(FMaterialParameterInfo(GTestStaticSwitchName), true);
			Instance->UpdateStaticPermutation();
		}
		Instance->PostEditChange();
		FAssetCompilingManager::Get().FinishAllCompilation();
		return Instance;
	}

	UTexture* GetMaterialTextureOverride(UMaterialInterface* InMaterial, UTexture const* InTexture)
	{
		FMaterialResource const* Resource = (InMaterial != nullptr) ? InMaterial->GetMaterialResource(GMaxRHIShaderPlatform) : nullptr;
		if (Resource == nullptr || InTexture == nullptr)
		{
			return nullptr;
		}

		// FUniformParameterOverrides isn't exported, so the override is read as the uniform expression value with and without overrides.
		const FMaterialUniformView UniformExpressions = Resource->GetUniforms();
		for (int32 TypeIndex = 0; TypeIndex < NumMaterialTextureParameterTypes; ++TypeIndex)
		{
			const EMaterialTextureParameterType Type = (EMaterialTextureParameterType)TypeIndex;
			const TArrayView<const FMaterialTextureParameterInfo> Parameters = Resource->GetUniformTextureExpressions(Type);
			for (int32 ParameterIndex = 0; ParameterIndex < Parameters.Num(); ++ParameterIndex)
			{
				// As UMaterial::OverrideTexture matches a parameter, by the default texture of its slot.
				if (Resource->GetMatDefaultTextureAtIdx(Parameters[ParameterIndex].TextureIndex).Get() != InTexture)
				{
					continue;
				}
				UTexture* Value = nullptr;
				UTexture* ValueWithoutOverride = nullptr;
				UniformExpressions.GetGameThreadTextureValue(Type, ParameterIndex, InMaterial, *Resource, Value, true);
				UniformExpressions.GetGameThreadTextureValue(Type, ParameterIndex, InMaterial, *Resource, ValueWithoutOverride, false);
				if (Value != nullptr && Value != ValueWithoutOverride)
				{
					return Value;
				}
			}
		}
		return nullptr;
	}

	/** A fast build leaves the source bounds of the LODs empty, and spline meshes read them to deform the mesh. */
	static void FillSourceMeshBounds(UStaticMesh& InOutMesh)
	{
		FStaticMeshRenderData* RenderData = InOutMesh.GetRenderData();
		if (RenderData == nullptr)
		{
			return;
		}
		for (FStaticMeshLODResources& LOD : RenderData->LODResources)
		{
			if (LOD.SourceMeshBounds.SphereRadius <= 0.0)
			{
				LOD.SourceMeshBounds = RenderData->Bounds;
			}
		}
	}

	UStaticMesh* MakeTestSectionedStaticMesh(TConstArrayView<FTestSectionGeometry> InSections)
	{
		const bool bThreeUVChannels = Algo::AnyOf(InSections, [](FTestSectionGeometry const& InSection)
		{
			return !InSection.UVs2.IsEmpty();
		});
		const bool bTwoUVChannels = bThreeUVChannels || Algo::AnyOf(InSections, [](FTestSectionGeometry const& InSection)
		{
			return !InSection.UVs1.IsEmpty();
		});

		FMeshDescription MeshDescription;
		FStaticMeshAttributes Attributes(MeshDescription);
		Attributes.Register();
		TVertexAttributesRef<FVector3f> VertexPositions = Attributes.GetVertexPositions();
		TVertexInstanceAttributesRef<FVector3f> VertexInstanceNormals = Attributes.GetVertexInstanceNormals();
		TVertexInstanceAttributesRef<FVector3f> VertexInstanceTangents = Attributes.GetVertexInstanceTangents();
		TVertexInstanceAttributesRef<float> VertexInstanceBinormalSigns = Attributes.GetVertexInstanceBinormalSigns();
		TVertexInstanceAttributesRef<FVector2f> VertexInstanceUVs = Attributes.GetVertexInstanceUVs();
		VertexInstanceUVs.SetNumChannels(bThreeUVChannels ? 3 : (bTwoUVChannels ? 2 : 1));

		UStaticMesh* Mesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
		for (int32 SectionIndex = 0; SectionIndex < InSections.Num(); ++SectionIndex)
		{
			FUVAtlasGeometry const& Geometry = InSections[SectionIndex].Geometry;
			TArray<FVector2f> const& UVs1 = InSections[SectionIndex].UVs1;
			TArray<FVector2f> const& UVs2 = InSections[SectionIndex].UVs2;
			const FName SlotName(*FString::Printf(TEXT("Slot%d"), SectionIndex));
			const FPolygonGroupID PolygonGroup = MeshDescription.CreatePolygonGroup();
			Attributes.GetPolygonGroupMaterialSlotNames()[PolygonGroup] = SlotName;
			Mesh->GetStaticMaterials().Add(FStaticMaterial(nullptr, SlotName, SlotName));

			// One vertex instance per geometry vertex, so the render vertices keep the order of the geometry.
			TArray<FVertexInstanceID> VertexInstances;
			VertexInstances.Reserve(Geometry.Positions.Num());
			for (int32 VertexIndex = 0; VertexIndex < Geometry.Positions.Num(); ++VertexIndex)
			{
				const FVertexID Vertex = MeshDescription.CreateVertex();
				VertexPositions[Vertex] = Geometry.Positions[VertexIndex];
				const FVertexInstanceID VertexInstance = MeshDescription.CreateVertexInstance(Vertex);
				VertexInstanceNormals[VertexInstance] = FVector3f::UpVector;
				VertexInstanceTangents[VertexInstance] = FVector3f::ForwardVector;
				VertexInstanceBinormalSigns[VertexInstance] = 1.0f;
				VertexInstanceUVs.Set(VertexInstance, 0, Geometry.UVs[VertexIndex]);
				if (bTwoUVChannels)
				{
					VertexInstanceUVs.Set(VertexInstance, 1, UVs1.IsValidIndex(VertexIndex) ? UVs1[VertexIndex] : FVector2f::ZeroVector);
				}
				if (bThreeUVChannels)
				{
					VertexInstanceUVs.Set(VertexInstance, 2, UVs2.IsValidIndex(VertexIndex) ? UVs2[VertexIndex] : FVector2f::ZeroVector);
				}
				VertexInstances.Add(VertexInstance);
			}
			for (int32 Index = 0; Index + 2 < Geometry.Indices.Num(); Index += 3)
			{
				const FVertexInstanceID Corners[3] = { VertexInstances[Geometry.Indices[Index]], VertexInstances[Geometry.Indices[Index + 1]], VertexInstances[Geometry.Indices[Index + 2]] };
				MeshDescription.CreateTriangle(PolygonGroup, Corners);
			}
		}

		UStaticMesh::FBuildMeshDescriptionsParams Params;
		Params.bMarkPackageDirty = false;
		Params.bAllowCpuAccess = true;
		Params.bCommitMeshDescription = false;
		// The fast build keeps the vertices as they are and the paint adapter reads them on the CPU.
		Params.bFastBuild = true;
		if (!Mesh->BuildFromMeshDescriptions({ &MeshDescription }, Params))
		{
			return nullptr;
		}
		FillSourceMeshBounds(*Mesh);
		return Mesh;
	}

	UStaticMesh* MakeTwoSectionTestMesh(const bool bInThirdUVChannel, const FVector2f InUVOffset)
	{
		constexpr float HalfSize = 50.0f;
		TArray<FVector3f> Positions[2];
		TArray<FVector2f> UVs0[2];
		FTestSectionGeometry Sections[2];
		// The paint code takes (V2 - V0) x (V1 - V0) as the front normal, which is +Z with this winding.
		static constexpr uint32 QuadIndices[6] = { 0, 2, 1, 1, 2, 3 };
		for (int32 SectionIndex = 0; SectionIndex < 2; ++SectionIndex)
		{
			for (int32 CornerIndex = 0; CornerIndex < 4; ++CornerIndex)
			{
				const float X = (SectionIndex == 0 ? -HalfSize : 0.0f) + (float)(CornerIndex & 1) * HalfSize;
				const float Y = (CornerIndex >> 1) != 0 ? HalfSize : -HalfSize;
				const float U0 = (SectionIndex == 0) ? 0.75f * (X + HalfSize) / HalfSize : 0.25f + 0.75f * X / HalfSize;
				const float V = (Y + HalfSize) / (2.0f * HalfSize);
				Positions[SectionIndex].Add(FVector3f(X, Y, 0.0f));
				UVs0[SectionIndex].Add(FVector2f(U0, V) + InUVOffset);
				Sections[SectionIndex].UVs1.Add(FVector2f((X + HalfSize) / (2.0f * HalfSize), 1.0f - V) + InUVOffset);
			}
			Sections[SectionIndex].Geometry.Positions = Positions[SectionIndex];
			Sections[SectionIndex].Geometry.UVs = UVs0[SectionIndex];
			Sections[SectionIndex].Geometry.Indices = QuadIndices;
			if (bInThirdUVChannel)
			{
				Sections[SectionIndex].UVs2 = Sections[SectionIndex].UVs1;
			}
		}
		return MakeTestSectionedStaticMesh(Sections);
	}

	UTexture2D* MakeTestTextureOfFormat(const FIntPoint InSize, const ETextureSourceFormat InFormat, FLinearColor const& InFill, const bool bInSRGB)
	{
		FImage LinearImage(InSize.X, InSize.Y, ERawImageFormat::RGBA32F, EGammaSpace::Linear);
		for (FLinearColor& Texel : LinearImage.AsRGBA32F())
		{
			Texel = InFill;
		}
		const ERawImageFormat::Type RawFormat = FImageCoreUtils::ConvertToRawImageFormat(InFormat);
		const EGammaSpace GammaSpace = (bInSRGB && ERawImageFormat::GetFormatNeedsGammaSpace(RawFormat)) ? EGammaSpace::sRGB : EGammaSpace::Linear;
		FImage SourceImage;
		LinearImage.CopyTo(SourceImage, RawFormat, GammaSpace);

		UTexture2D* Texture = NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient);
		Texture->SRGB = bInSRGB;
		Texture->CompressionSettings = TC_VectorDisplacementmap;
		Texture->GetPartial<FTextureBuildData>().MipGenSettings = TMGS_NoMipmaps;
		Texture->GetPartial<FTextureBuildData>().Source.Init(SourceImage);
		Texture->UpdateResource();
		return Texture;
	}

	FUVAtlasGeometry MakeFragmentedGeometry(const FIntPoint InSize, const float InIslandTexels, const float InGapTexels, FTestGeometryStorage& OutStorage)
	{
		// World index to UV index. World neighbours end up 4 or 5 islands apart in UV space.
		constexpr int32 Permutation[GFragmentedQuadsPerSide] = { 1, 3, 5, 7, 0, 2, 4, 6 };
		const float Pitch = InIslandTexels + InGapTexels;
		const float Extent = GFragmentedQuadsPerSide * InIslandTexels + (GFragmentedQuadsPerSide - 1) * InGapTexels;
		const FVector2f Origin(FMath::FloorToFloat((InSize.X - Extent) * 0.5f), FMath::FloorToFloat((InSize.Y - Extent) * 0.5f));

		OutStorage.Positions.Reset();
		OutStorage.UVs.Reset();
		OutStorage.Indices.Reset();
		for (int32 WorldY = 0; WorldY < GFragmentedQuadsPerSide; ++WorldY)
		{
			for (int32 WorldX = 0; WorldX < GFragmentedQuadsPerSide; ++WorldX)
			{
				const FVector3f Corner(WorldX * GFragmentedQuadSize, WorldY * GFragmentedQuadSize, 0.0f);
				const FVector2f UVCorner = Origin + FVector2f(Permutation[WorldX] * Pitch, Permutation[WorldY] * Pitch);
				const uint32 FirstVertex = (uint32)OutStorage.Positions.Num();
				for (int32 CornerIndex = 0; CornerIndex < 4; ++CornerIndex)
				{
					const FVector2f CornerOffset((float)(CornerIndex & 1), (float)(CornerIndex >> 1));
					OutStorage.Positions.Add(Corner + FVector3f(CornerOffset.X, CornerOffset.Y, 0.0f) * GFragmentedQuadSize);
					OutStorage.UVs.Add((UVCorner + CornerOffset * InIslandTexels) / FVector2f(InSize));
				}
				// The paint code takes (V2 - V0) x (V1 - V0) as the front normal, which is +Z with this winding.
				OutStorage.Indices.Append({ FirstVertex, FirstVertex + 2, FirstVertex + 1, FirstVertex + 1, FirstVertex + 2, FirstVertex + 3 });
			}
		}

		FUVAtlasGeometry Geometry;
		Geometry.Positions = OutStorage.Positions;
		Geometry.UVs = OutStorage.UVs;
		Geometry.Indices = OutStorage.Indices;
		return Geometry;
	}

	FUVAtlasGeometry MakeBoxGeometry(FTestGeometryStorage& OutStorage)
	{
		// Each face is spanned by two axes whose cross product is its normal, so the winding below makes it face out.
		struct FBoxFace
		{
			FVector3f Normal;
			FVector3f AxisA;
			FVector3f AxisB;
		};
		const FBoxFace Faces[6] =
		{
			{ FVector3f(0.0f, 0.0f, 1.0f), FVector3f(1.0f, 0.0f, 0.0f), FVector3f(0.0f, 1.0f, 0.0f) },
			{ FVector3f(0.0f, 0.0f, -1.0f), FVector3f(0.0f, 1.0f, 0.0f), FVector3f(1.0f, 0.0f, 0.0f) },
			{ FVector3f(1.0f, 0.0f, 0.0f), FVector3f(0.0f, 1.0f, 0.0f), FVector3f(0.0f, 0.0f, 1.0f) },
			{ FVector3f(-1.0f, 0.0f, 0.0f), FVector3f(0.0f, 0.0f, 1.0f), FVector3f(0.0f, 1.0f, 0.0f) },
			{ FVector3f(0.0f, 1.0f, 0.0f), FVector3f(0.0f, 0.0f, 1.0f), FVector3f(1.0f, 0.0f, 0.0f) },
			{ FVector3f(0.0f, -1.0f, 0.0f), FVector3f(1.0f, 0.0f, 0.0f), FVector3f(0.0f, 0.0f, 1.0f) },
		};
		// Islands keep a margin from the cell edges, wider than any seam gutter.
		const FVector2f CellSize(1.0f / 3.0f, 1.0f / 2.0f);
		const FVector2f Margin = CellSize * 0.05f;

		OutStorage.Positions.Reset();
		OutStorage.UVs.Reset();
		OutStorage.Indices.Reset();
		for (int32 FaceIndex = 0; FaceIndex < UE_ARRAY_COUNT(Faces); ++FaceIndex)
		{
			FBoxFace const& Face = Faces[FaceIndex];
			const FVector2f CellOrigin((float)(FaceIndex % 3) * CellSize.X, (float)(FaceIndex / 3) * CellSize.Y);
			const uint32 FirstVertex = (uint32)OutStorage.Positions.Num();
			for (int32 CornerIndex = 0; CornerIndex < 4; ++CornerIndex)
			{
				const FVector2f CornerOffset((float)(CornerIndex & 1), (float)(CornerIndex >> 1));
				const FVector3f Position = Face.Normal + Face.AxisA * (CornerOffset.X * 2.0f - 1.0f) + Face.AxisB * (CornerOffset.Y * 2.0f - 1.0f);
				OutStorage.Positions.Add(Position * GBoxHalfSize);
				OutStorage.UVs.Add(CellOrigin + Margin + CornerOffset * (CellSize - Margin * 2.0f));
			}
			OutStorage.Indices.Append({ FirstVertex, FirstVertex + 2, FirstVertex + 1, FirstVertex + 1, FirstVertex + 2, FirstVertex + 3 });
		}

		FUVAtlasGeometry Geometry;
		Geometry.Positions = OutStorage.Positions;
		Geometry.UVs = OutStorage.UVs;
		Geometry.Indices = OutStorage.Indices;
		return Geometry;
	}

	/** One vertex instance per geometry vertex, one polygon group in the slot. */
	static FMeshDescription MakeTestMeshDescription(FUVAtlasGeometry const& InGeometry, const FName InSlotName)
	{
		FMeshDescription MeshDescription;
		FStaticMeshAttributes Attributes(MeshDescription);
		Attributes.Register();
		TVertexAttributesRef<FVector3f> VertexPositions = Attributes.GetVertexPositions();
		TVertexInstanceAttributesRef<FVector3f> VertexInstanceNormals = Attributes.GetVertexInstanceNormals();
		TVertexInstanceAttributesRef<FVector3f> VertexInstanceTangents = Attributes.GetVertexInstanceTangents();
		TVertexInstanceAttributesRef<float> VertexInstanceBinormalSigns = Attributes.GetVertexInstanceBinormalSigns();
		TVertexInstanceAttributesRef<FVector2f> VertexInstanceUVs = Attributes.GetVertexInstanceUVs();
		VertexInstanceUVs.SetNumChannels(1);

		const FPolygonGroupID PolygonGroup = MeshDescription.CreatePolygonGroup();
		Attributes.GetPolygonGroupMaterialSlotNames()[PolygonGroup] = InSlotName;

		// One vertex instance per geometry vertex, so the render vertices keep the order of the geometry.
		TArray<FVertexInstanceID> VertexInstances;
		VertexInstances.Reserve(InGeometry.Positions.Num());
		for (int32 VertexIndex = 0; VertexIndex < InGeometry.Positions.Num(); ++VertexIndex)
		{
			const FVertexID Vertex = MeshDescription.CreateVertex();
			VertexPositions[Vertex] = InGeometry.Positions[VertexIndex];
			const FVertexInstanceID VertexInstance = MeshDescription.CreateVertexInstance(Vertex);
			VertexInstanceNormals[VertexInstance] = FVector3f::UpVector;
			VertexInstanceTangents[VertexInstance] = FVector3f::ForwardVector;
			VertexInstanceBinormalSigns[VertexInstance] = 1.0f;
			VertexInstanceUVs.Set(VertexInstance, 0, InGeometry.UVs[VertexIndex]);
			VertexInstances.Add(VertexInstance);
		}
		for (int32 Index = 0; Index + 2 < InGeometry.Indices.Num(); Index += 3)
		{
			const FVertexInstanceID Corners[3] = { VertexInstances[InGeometry.Indices[Index]], VertexInstances[InGeometry.Indices[Index + 1]], VertexInstances[InGeometry.Indices[Index + 2]] };
			MeshDescription.CreateTriangle(PolygonGroup, Corners);
		}

		return MeshDescription;
	}

	UStaticMesh* MakeTestStaticMesh(FUVAtlasGeometry const& InGeometry, const ETestMeshBuild InBuild)
	{
		const FName SlotName(TEXT("Default"));
		FMeshDescription MeshDescription = MakeTestMeshDescription(InGeometry, SlotName);

		UStaticMesh* Mesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
		Mesh->GetStaticMaterials().Add(FStaticMaterial(nullptr, SlotName, SlotName));
		UStaticMesh::FBuildMeshDescriptionsParams Params;
		Params.bMarkPackageDirty = false;
		Params.bAllowCpuAccess = true;
		if (InBuild == ETestMeshBuild::Nanite || InBuild == ETestMeshBuild::NaniteReducedFallback)
		{
			Mesh->GetNaniteSettings().bEnabled = true;
			if (InBuild == ETestMeshBuild::NaniteReducedFallback)
			{
				Mesh->GetNaniteSettings().FallbackTarget = ENaniteFallbackTarget::PercentTriangles;
				Mesh->GetNaniteSettings().FallbackPercentTriangles = 0.25f;
			}
			Params.bCommitMeshDescription = true;
			Params.bFastBuild = false;
		}
		else
		{
			Params.bCommitMeshDescription = false;
			// The fast build keeps the vertices as they are and the paint adapter reads them on the CPU.
			Params.bFastBuild = true;
		}
		if (!Mesh->BuildFromMeshDescriptions({ &MeshDescription }, Params))
		{
			return nullptr;
		}
		FillSourceMeshBounds(*Mesh);
		return Mesh;
	}

	UStaticMesh* MakeTwoLodTestStaticMesh(FUVAtlasGeometry const& InGeometry, FUVAtlasGeometry const& InLod1Geometry)
	{
		const FName SlotName(TEXT("Default"));
		FMeshDescription Lod0 = MakeTestMeshDescription(InGeometry, SlotName);
		FMeshDescription Lod1 = MakeTestMeshDescription(InLod1Geometry, SlotName);
		UStaticMesh* Mesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
		Mesh->GetStaticMaterials().Add(FStaticMaterial(nullptr, SlotName, SlotName));
		UStaticMesh::FBuildMeshDescriptionsParams Params;
		Params.bMarkPackageDirty = false;
		Params.bAllowCpuAccess = true;
		Params.bCommitMeshDescription = false;
		Params.bFastBuild = true;
		if (!Mesh->BuildFromMeshDescriptions({ &Lod0, &Lod1 }, Params))
		{
			return nullptr;
		}
		FillSourceMeshBounds(*Mesh);
		return Mesh;
	}

	UTexture2D* MakeTestTexture(const FIntPoint InSize, TFunctionRef<FColor(const int32 InX, const int32 InY)> InGetTexel)
	{
		TArray<FColor> Texels;
		Texels.SetNumUninitialized(InSize.X * InSize.Y);
		for (int32 Y = 0; Y < InSize.Y; ++Y)
		{
			for (int32 X = 0; X < InSize.X; ++X)
			{
				Texels[Y * InSize.X + X] = InGetTexel(X, Y);
			}
		}

		UTexture2D* Texture = NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient);
		// Linear 8 bit values go through the float working formats and back exactly, so a test can compare them bit for bit.
		Texture->SRGB = false;
		Texture->CompressionSettings = TC_VectorDisplacementmap;
		Texture->GetPartial<FTextureBuildData>().MipGenSettings = TMGS_NoMipmaps;
		// FColor is laid out as BGRA.
		Texture->GetPartial<FTextureBuildData>().Source.Init(InSize.X, InSize.Y, 1, 1, TSF_BGRA8, (uint8 const*)Texels.GetData());
		Texture->UpdateResource();
		return Texture;
	}

	UStaticMeshComponent* FTestPaintScene::SpawnComponent(FTransform const& InTransform, UClass* InComponentClass, UStaticMesh* InMesh)
	{
		UWorld* World = (GEditor != nullptr) ? GEditor->GetEditorWorldContext().World() : nullptr;
		UStaticMesh* Mesh = (InMesh != nullptr) ? InMesh : LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Plane.Plane"));
		if (World == nullptr || Mesh == nullptr)
		{
			UE_LOGF(LogMeshPaintGpu, Display, "Test paint scene: no editor world or no mesh.");
			return nullptr;
		}

		// The scene must not leave the level looking modified.
		bLevelWasDirty = World->GetOutermost()->IsDirty();

		FActorSpawnParameters SpawnParameters;
		SpawnParameters.ObjectFlags = RF_Transient;
		UStaticMeshComponent* MeshComponent = nullptr;
		if (InComponentClass == nullptr)
		{
			AStaticMeshActor* MeshActor = World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), InTransform, SpawnParameters);
			if (MeshActor != nullptr)
			{
				Actor = MeshActor;
				MeshComponent = MeshActor->GetStaticMeshComponent();
				MeshComponent->SetMobility(EComponentMobility::Movable);
				MeshComponent->SetStaticMesh(Mesh);
			}
		}
		else
		{
			AActor* PlainActor = World->SpawnActor<AActor>(AActor::StaticClass(), InTransform, SpawnParameters);
			if (PlainActor != nullptr)
			{
				Actor = PlainActor;
				MeshComponent = NewObject<UStaticMeshComponent>(PlainActor, InComponentClass, NAME_None, RF_Transient);
				MeshComponent->SetMobility(EComponentMobility::Movable);
				MeshComponent->SetStaticMesh(Mesh);
				PlainActor->SetRootComponent(MeshComponent);
				MeshComponent->SetWorldTransform(InTransform);
				MeshComponent->RegisterComponent();
			}
		}
		if (MeshComponent == nullptr)
		{
			UE_LOGF(LogMeshPaintGpu, Display, "Test paint scene: the actor could not be spawned.");
		}
		return MeshComponent;
	}

	FTestPaintScene::FTestPaintScene(UStaticMesh* InMesh, UTexture* InTexture)
	{
		if (InTexture == nullptr)
		{
			return;
		}
		UStaticMeshComponent* MeshComponent = SpawnComponent(FTransform::Identity, nullptr, InMesh);
		if (MeshComponent == nullptr)
		{
			return;
		}
		MeshComponent->SetMeshPaintTexture(InTexture);
		Component = MeshComponent;
		Texture = InTexture;
	}

	FTestPaintScene::FTestPaintScene(UStaticMesh* InMesh, TConstArrayView<UMaterialInterface*> InMaterials, FTransform const& InTransform, UClass* InComponentClass)
	{
		UStaticMeshComponent* MeshComponent = SpawnComponent(InTransform, InComponentClass, InMesh);
		if (MeshComponent == nullptr)
		{
			return;
		}
		for (int32 MaterialIndex = 0; MaterialIndex < InMaterials.Num(); ++MaterialIndex)
		{
			MeshComponent->SetMaterial(MaterialIndex, InMaterials[MaterialIndex]);
		}
		Component = MeshComponent;
	}

	FTestPaintScene::FTestPaintScene(FTransform const& InTransform, UClass* InComponentClass)
	{
		UStaticMeshComponent* MeshComponent = SpawnComponent(InTransform, InComponentClass, nullptr);
		if (MeshComponent == nullptr)
		{
			return;
		}
		// Several tiles in each direction, so strokes cross tile borders.
		MeshComponent->bOverrideMeshPaintTextureResolution = true;
		MeshComponent->OverriddenMeshPaintTextureResolution = 256;
		if (!UE::MeshPaintingCore::CreateComponentMeshPaintTexture(MeshComponent))
		{
			UE_LOGF(LogMeshPaintGpu, Display, "Test paint scene: the component can't have a mesh paint texture (CanMeshPaintTextureColors is %d).", MeshComponent->CanMeshPaintTextureColors() ? 1 : 0);
			return;
		}

		Component = MeshComponent;
		Texture = MeshComponent->GetMeshPaintTexture();

		// A new mesh paint texture has no defined content. Tests need a known, mid range start color.
		// PreEditChange waits for the build that creating the texture started.
		Texture->PreEditChange(nullptr);
		const int64 NumBytes = Texture->GetPartial<FTextureBuildData>().Source.CalcMipSize(0);
		if (uint8* MipData = Texture->GetPartial<FTextureBuildData>().Source.LockMip(0))
		{
			FMemory::Memset(MipData, 64, NumBytes);
		}
		Texture->GetPartial<FTextureBuildData>().Source.UnlockMip(0);
		Texture->PostEditChange();
	}

	FTestPaintScene::~FTestPaintScene()
	{
		DestroyActor();
	}

	void FTestPaintScene::DestroyActor()
	{
		if (AActor* SpawnedActor = Actor.Get())
		{
			UWorld* World = SpawnedActor->GetWorld();
			World->DestroyActor(SpawnedActor);
			World->GetOutermost()->SetDirtyFlag(bLevelWasDirty);
		}
		Actor.Reset();
	}

	int32 FTestPaintScene::CountWorkingTexelsDifferentFromSource(const float InTolerance) const
	{
		UMeshPaintGpuSubsystem& GpuSession = UMeshPaintGpuSubsystem::GetChecked();
		FGpuWorkingTexture const* WorkingTexture = GpuSession.FindWorkingTexture(Texture);
		FImage SourceImage;
		ERawImageFormat::Type SourceFormat = ERawImageFormat::BGRA8;
		EGammaSpace SourceGammaSpace = EGammaSpace::sRGB;
		if (WorkingTexture == nullptr || !UE::MeshPaintingCore::Private::DecodeTextureSource(Texture, SourceImage, SourceFormat, SourceGammaSpace))
		{
			return -1;
		}

		const TArray<FLinearColor> WorkingTexels = GpuSession.ReadRect(*WorkingTexture, FIntRect(FIntPoint::ZeroValue, WorkingTexture->Size));
		const TArrayView64<FLinearColor> SourceTexels = SourceImage.AsRGBA32F();
		if (WorkingTexels.Num() != SourceTexels.Num())
		{
			return -1;
		}

		int32 NumDifferent = 0;
		for (int32 TexelIndex = 0; TexelIndex < WorkingTexels.Num(); ++TexelIndex)
		{
			if (!WorkingTexels[TexelIndex].Equals(SourceTexels[TexelIndex], InTolerance))
			{
				++NumDifferent;
			}
		}
		return NumDifferent;
	}

	TBitArray<> FindAtlasTilesInSphere(FMeshPaintUVAtlas const& InAtlas, FSphere3f const& InSphere)
	{
		const FIntPoint Size = InAtlas.GetSize();
		const FIntPoint NumTiles(FMath::DivideAndRoundUp(Size.X, GAtlasTileSize), FMath::DivideAndRoundUp(Size.Y, GAtlasTileSize));
		const FIntPoint NumPages = GetNumAtlasPages(Size, InAtlas.GetPageSize());
		TBitArray<> Tiles(false, NumTiles.X * NumTiles.Y);

		TBitArray<> Pages(false, NumPages.X * NumPages.Y);
		InAtlas.FindPages(MakeArrayView(&InSphere, 1), Pages);
		TArray<uint32> PageTiles;
		InAtlas.AppendTilesOfPages(Pages, PageTiles);

		const TArray<FLinearColor> TileBounds = ReadTexture(InAtlas.GetTileBoundsTexture());
		if (TileBounds.Num() != NumTiles.X * NumTiles.Y)
		{
			return Tiles;
		}
		for (const uint32 Tile : PageTiles)
		{
			FLinearColor const& Bounds = TileBounds[(int32)Tile];
			const float Reach = InSphere.W + Bounds.A;
			if (Bounds.A >= 0.0f && FVector3f::DistSquared(FVector3f(Bounds.R, Bounds.G, Bounds.B), InSphere.Center) <= Reach * Reach)
			{
				Tiles[(int32)Tile] = true;
			}
		}
		return Tiles;
	}
}
