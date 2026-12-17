// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshPaintTextureAssets.h"
#include "Algo/BinarySearch.h"

#include "Components/SkeletalMeshComponent.h"
#include "Components/MeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "GeometryCollection/GeometryCollectionComponent.h"
#include "GeometryCollection/GeometryCollectionObject.h"
#include "IMeshPaintComponentAdapter.h"
#include "Materials/Material.h"
#if WITH_EDITORONLY_DATA
#include "Materials/MaterialBuildData.h"
#endif
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTextureSampleParameter.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInterface.h"
#include "MaterialShared.h"
#include "MeshPaintNaniteFallbackOverride.h"
#include "StaticMeshResources.h"

#if WITH_EDITORONLY_DATA
#include "RenderCooker/TextureBuildData.h"
#endif

#define LOCTEXT_NAMESPACE "MeshPaintTextureAssets"

namespace UE::MeshPaintingCore
{
	ETextureAssetPaintSupport GetTextureAssetPaintSupport(UTexture2D const* InTexture)
	{
		if (InTexture == nullptr)
		{
			return ETextureAssetPaintSupport::NoTexture;
		}
		FTextureSource const& Source = InTexture->GetPartial<FTextureBuildData>().Source;
		if (!Source.IsValid())
		{
			return ETextureAssetPaintSupport::NoSource;
		}
		if (Source.GetNumBlocks() != 1 || Source.GetNumLayers() != 1 || Source.GetNumSlices() != 1)
		{
			return ETextureAssetPaintSupport::UnsupportedLayout;
		}
		if (InTexture->IsNormalMap())
		{
			return ETextureAssetPaintSupport::NormalMap;
		}
		if (Source.GetSizeX() > GMaxTextureAssetPaintSize || Source.GetSizeY() > GMaxTextureAssetPaintSize)
		{
			return ETextureAssetPaintSupport::TooLarge;
		}
		return ETextureAssetPaintSupport::Paintable;
	}

	FText GetTextureAssetPaintSupportText(const ETextureAssetPaintSupport InSupport)
	{
		switch (InSupport)
		{
		case ETextureAssetPaintSupport::NoTexture:
			return LOCTEXT("NoTexture", "No texture is selected.");
		case ETextureAssetPaintSupport::NoSource:
			return LOCTEXT("NoSource", "The texture has no source data.");
		case ETextureAssetPaintSupport::UnsupportedLayout:
			return LOCTEXT("UnsupportedLayout", "Only textures with a single block, layer and slice can be painted.");
		case ETextureAssetPaintSupport::NormalMap:
			return LOCTEXT("NormalMap", "Normal maps can't be painted.");
		case ETextureAssetPaintSupport::TooLarge:
			return FText::Format(LOCTEXT("TooLarge", "Textures larger than {0} texels on a side can't be painted."), FText::AsNumber(GMaxTextureAssetPaintSize, &FNumberFormattingOptions::DefaultNoGrouping()));
		case ETextureAssetPaintSupport::Paintable:
		default:
			return FText::GetEmpty();
		}
	}

	bool FMeshPaintTextureSections::ContainsTriangle(const int32 InTriangleIndex) const
	{
		// A mesh whose material slots alternate gives a range per triangle, so not a linear scan.
		const int32 RangeIndex = Algo::UpperBoundBy(TriangleRanges, InTriangleIndex, &FMeshPaintTriangleRange::FirstTriangle) - 1;
		return TriangleRanges.IsValidIndex(RangeIndex) && InTriangleIndex < TriangleRanges[RangeIndex].FirstTriangle + TriangleRanges[RangeIndex].NumTriangles;
	}

	namespace TextureAssetsPrivate
	{
		/** Whether one of the material's texture parameters holds the texture, its value read without transient overrides. */
		static bool DoesMaterialHoldTextureIgnoringOverrides(UMaterialInterface const* InMaterial, UTexture const* InTexture)
		{
			FMaterialResource const* Resource = InMaterial->GetMaterialResource(GMaxRHIShaderPlatform);
			if (Resource == nullptr)
			{
				return false;
			}
			for (int32 TypeIndex = 0; TypeIndex < NumMaterialTextureParameterTypes; ++TypeIndex)
			{
				for (FMaterialTextureParameterInfo const& Parameter : Resource->GetUniformTextureExpressions((EMaterialTextureParameterType)TypeIndex))
				{
					UTexture* Value = nullptr;
					Parameter.GetGameThreadTextureValue(InMaterial, *Resource, Value);
					if (Value == InTexture)
					{
						return true;
					}
				}
			}
			return false;
		}
	}

	void FindMaterialIndicesSamplingTexture(UMeshComponent const* InComponent, UTexture const* InTexture, TArray<int32>& InOutMaterialIndices)
	{
		if (InComponent == nullptr || InTexture == nullptr)
		{
			return;
		}

		// A mesh paint texture is bound by the component, not sampled through a material texture.
		const bool bIsMeshPaintTexture = InComponent->GetMeshPaintTexture() == InTexture;
		const int32 NumMaterials = InComponent->GetNumMaterials();
		for (int32 MaterialIndex = 0; MaterialIndex < NumMaterials; ++MaterialIndex)
		{
			UMaterialInterface const* MaterialInterface = InComponent->GetMaterial(MaterialIndex);
			if (MaterialInterface == nullptr)
			{
				continue;
			}
			// While a preview overrides the texture, the material reports the preview texture in its place, so its parameter
			// values are read without the transient overrides. A child that holds another texture is then never counted.
			const bool bUsesTexture = bIsMeshPaintTexture
				? MaterialInterface->HasMeshPaintTexture()
				: (DoesMaterialUseTexture(MaterialInterface, InTexture) || TextureAssetsPrivate::DoesMaterialHoldTextureIgnoringOverrides(MaterialInterface, InTexture));
			if (bUsesTexture)
			{
				InOutMaterialIndices.AddUnique(MaterialIndex);
			}
		}
	}

	FMeshPaintTextureSections FindStaticMeshSections(UStaticMeshComponent const* InComponent, const int32 InLODIndex, TConstArrayView<int32> InMaterialIndices)
	{
		FMeshPaintTextureSections Result;
		UStaticMesh* ComponentStaticMesh = (InComponent != nullptr) ? InComponent->GetStaticMesh().Get() : nullptr;
		if (ComponentStaticMesh == nullptr)
		{
			return Result;
		}

		UStaticMesh const* GeometryStaticMesh = (InLODIndex == 0) ? FMeshPaintNaniteFallbackOverride::FindGeometryMesh(ComponentStaticMesh) : ComponentStaticMesh;
		FStaticMeshRenderData const* RenderData = GeometryStaticMesh->GetRenderData();
		if (RenderData == nullptr || !RenderData->LODResources.IsValidIndex(InLODIndex))
		{
			return Result;
		}

		FStaticMeshLODResources const& LODModel = RenderData->LODResources[InLODIndex];
		for (int32 SectionIndex = 0; SectionIndex < LODModel.Sections.Num(); ++SectionIndex)
		{
			FStaticMeshSection const& Section = LODModel.Sections[SectionIndex];
			if (InMaterialIndices.Contains(Section.MaterialIndex))
			{
				Result.SectionIndices.Add(SectionIndex);
				Result.TriangleRanges.Add({ (int32)(Section.FirstIndex / 3), (int32)Section.NumTriangles });
			}
		}
		Result.TriangleRanges.Sort([](FMeshPaintTriangleRange const& InA, FMeshPaintTriangleRange const& InB)
		{
			return InA.FirstTriangle < InB.FirstTriangle;
		});
		Result.bAllSections = !Result.SectionIndices.IsEmpty() && Result.SectionIndices.Num() == LODModel.Sections.Num();
		return Result;
	}

	FMeshPaintTextureSections FindSectionsSamplingTexture(UMeshComponent const* InComponent, UTexture const* InTexture, IMeshPaintComponentAdapter const* InAdapter)
	{
		if (InComponent == nullptr || InTexture == nullptr)
		{
			return FMeshPaintTextureSections();
		}
		TArray<int32> MaterialIndices;
		FindMaterialIndicesSamplingTexture(InComponent, InTexture, MaterialIndices);
		if (MaterialIndices.IsEmpty())
		{
			return FMeshPaintTextureSections();
		}
		if (UStaticMeshComponent const* StaticMeshComponent = Cast<UStaticMeshComponent>(InComponent))
		{
			return FindStaticMeshSections(StaticMeshComponent, 0, MaterialIndices);
		}
		if (InAdapter == nullptr)
		{
			return FMeshPaintTextureSections();
		}

		// Other meshes have no static mesh sections, the adapter names the material slot of each of its triangles.
		MaterialIndices.Sort();
		FMeshPaintTextureSections Sections;
		const int32 NumTriangles = InAdapter->GetMeshIndices().Num() / 3;
		bool bEveryTriangle = true;
		for (int32 TriangleIndex = 0; TriangleIndex < NumTriangles; ++TriangleIndex)
		{
			if (!MaterialIndices.Contains(InAdapter->GetTriangleMaterialIndex(TriangleIndex)))
			{
				bEveryTriangle = false;
				continue;
			}
			if (!Sections.TriangleRanges.IsEmpty() && Sections.TriangleRanges.Last().FirstTriangle + Sections.TriangleRanges.Last().NumTriangles == TriangleIndex)
			{
				++Sections.TriangleRanges.Last().NumTriangles;
			}
			else
			{
				Sections.TriangleRanges.Add({ TriangleIndex, 1 });
			}
		}
		if (Sections.TriangleRanges.IsEmpty())
		{
			return FMeshPaintTextureSections();
		}
		// The material slots stand in for sections, they are what tells two sets of triangles apart in the atlas key.
		Sections.SectionIndices = MoveTemp(MaterialIndices);
		Sections.bAllSections = bEveryTriangle;
		return Sections;
	}

	UObject const* GetGeometrySource(UMeshComponent const* InComponent, IMeshPaintComponentAdapter const& InAdapter)
	{
		if (InComponent == nullptr)
		{
			return nullptr;
		}
		return InAdapter.IsGeometryPerComponent() ? static_cast<UObject const*>(InComponent) : InAdapter.GetSourceAsset();
	}

	uint32 GetGeometryHash(IMeshPaintComponentAdapter const& InAdapter, const int32 InUVChannel)
	{
		if (!InAdapter.IsGeometryPerComponent())
		{
			return 0;
		}
		// The positions the bake reads, so any change of shape gives another hash.
		TArray<FVector> const& Vertices = InAdapter.GetMeshVertices();
		TArray<uint32> const& Indices = InAdapter.GetMeshIndices();
		// The indices too: hiding a geometry collection piece drops its triangles and keeps its vertices.
		const uint32 VertexHash = FCrc::MemCrc32(Vertices.GetData(), Vertices.Num() * sizeof(FVector));
		const uint32 IndexHash = FCrc::MemCrc32(Indices.GetData(), Indices.Num() * sizeof(uint32), VertexHash);
		// And the UVs the bake maps the positions through.
		if (InUVChannel < 0 || InUVChannel >= InAdapter.GetNumUVChannels())
		{
			return IndexHash;
		}
		TArray<FVector2D> UVs;
		UVs.SetNumUninitialized(Vertices.Num());
		for (int32 VertexIndex = 0; VertexIndex < Vertices.Num(); ++VertexIndex)
		{
			InAdapter.GetTextureCoordinate(VertexIndex, InUVChannel, UVs[VertexIndex]);
		}
		return FCrc::MemCrc32(UVs.GetData(), UVs.Num() * sizeof(FVector2D), IndexHash);
	}

	namespace Private
	{
		static void AddPaintableTextureFromMaterialExpression(UMaterialInterface const* InMaterial, UMaterialExpressionTextureBase const* InExpression, TFunctionRef<bool(UTexture const*)> InIsSuitable, int32& OutDefaultIndex, TArray<FPaintableTexture>& InOutTextures)
		{
			if (InExpression == nullptr || !InIsSuitable(InExpression->Texture))
			{
				return;
			}

			// Default UV channel to index 0.
			FPaintableTexture PaintableTexture(InExpression->Texture, 0);

			// Texture Samples can have UV's specified, check the first node for whether it has a custom UV channel set.
			// We only check the first as the Mesh paint mode does not support painting with UV's modified in the shader.
			if (UMaterialExpressionTextureSample const* TextureSampleExpression = Cast<UMaterialExpressionTextureSample>(InExpression))
			{
				if (UMaterialExpressionTextureCoordinate const* TextureCoordsExpression = Cast<UMaterialExpressionTextureCoordinate>(TextureSampleExpression->Coordinates.Expression))
				{
					// Store the uv channel, this is set when the texture is selected.
					PaintableTexture.UVChannelIndex = TextureCoordsExpression->CoordinateIndex;
				}
				else
				{
					PaintableTexture.UVChannelIndex = TextureSampleExpression->ConstCoordinate;
				}

				// Handle texture parameter expressions.
				if (UMaterialExpressionTextureSampleParameter const* TextureSampleParameterExpression = Cast<UMaterialExpressionTextureSampleParameter>(TextureSampleExpression))
				{
					// Grab the overridden texture if it exists.
					InMaterial->GetTextureParameterValue(TextureSampleParameterExpression->ParameterName, PaintableTexture.Texture);
				}
			}

			// Note that the same texture will be added again if its UV channel differs.
			const int32 TextureIndex = InOutTextures.AddUnique(PaintableTexture);

			// Cache the first default index, if there is no previous info this will be used as the selected texture.
			if ((OutDefaultIndex == INDEX_NONE) && InExpression->IsDefaultMeshpaintTexture)
			{
				OutDefaultIndex = TextureIndex;
			}
		}
	}

	void QueryMaterialTextures(UMeshComponent const* InComponent, const int32 InMaterialIndex, TFunctionRef<bool(UTexture const*)> InIsSuitable, int32& OutDefaultIndex, TArray<FPaintableTexture>& InOutTextures)
	{
		OutDefaultIndex = INDEX_NONE;
		if (InComponent == nullptr)
		{
			return;
		}

		// We already know the material we are painting on, take it off the component.
		UMaterialInterface const* Material = InComponent->GetMaterial(InMaterialIndex);
		while (Material != nullptr)
		{
			// First iterate top level material expressions.
			for (UMaterialExpression* MaterialExpression : Material->GetMaterial()->GetPartial<FMaterialBuildData>().GetExpressions())
			{
				if (UMaterialExpressionTextureBase* TextureExpression = Cast<UMaterialExpressionTextureBase>(MaterialExpression))
				{
					Private::AddPaintableTextureFromMaterialExpression(Material, TextureExpression, InIsSuitable, OutDefaultIndex, InOutTextures);
				}
			}

			// Now iterate material expressions from material functions.
			TArray<UMaterialFunctionInterface*> MaterialFunctions;
			Material->GetDependentFunctions(MaterialFunctions);
			for (UMaterialFunctionInterface* MaterialFunction : MaterialFunctions)
			{
				for (UMaterialExpression* MaterialExpression : MaterialFunction->GetExpressions())
				{
					if (UMaterialExpressionTextureBase* TextureExpression = Cast<UMaterialExpressionTextureBase>(MaterialExpression))
					{
						Private::AddPaintableTextureFromMaterialExpression(Material, TextureExpression, InIsSuitable, OutDefaultIndex, InOutTextures);
					}
				}
			}

			// Make sure to include all texture parameters.
			TMap<FMaterialParameterInfo, FMaterialParameterMetadata> ParameterValues;
			Material->GetAllParametersOfType(EMaterialParameterType::Texture, ParameterValues);
			for (TPair<FMaterialParameterInfo, FMaterialParameterMetadata> const& ParameterElem : ParameterValues)
			{
				UTexture* const ParameterTexture = ParameterElem.Value.Value.Texture;
				if (InIsSuitable(ParameterTexture))
				{
					// Default UV channel to index 0.
					InOutTextures.AddUnique(FPaintableTexture(ParameterTexture, 0));
				}
			}

			if (UMaterialInstance const* MaterialInstance = Cast<UMaterialInstance>(Material))
			{
				Material = MaterialInstance->Parent ? Cast<UMaterialInstance>(MaterialInstance->Parent) : nullptr;
			}
			else
			{
				// This prevents an infinite loop when Material isn't a material instance.
				break;
			}
		}

		// If the component has a mesh paint texture, then add it here.
		if (UTexture* MeshPaintTexture = InComponent->GetMeshPaintTexture())
		{
			const int32 CoordinateIndex = InComponent->GetMeshPaintTextureCoordinateIndex();
			InOutTextures.AddUnique(FPaintableTexture(MeshPaintTexture, CoordinateIndex, true));
		}
	}

	namespace Private
	{
		static bool IsTextureAssetSuitable(UTexture const* InTexture)
		{
			UTexture2D const* Texture2D = Cast<UTexture2D>(InTexture);
			return Texture2D != nullptr && GetTextureAssetPaintSupport(Texture2D) == ETextureAssetPaintSupport::Paintable;
		}

		/** The textures of every material slot of the component, and the first default texture found. */
		static void QueryComponentTextureAssets(UMeshComponent const* InComponent, TArray<FPaintableTexture>& OutTextures, FPaintableTexture& OutDefault)
		{
			const int32 NumMaterials = InComponent->GetNumMaterials();
			for (int32 MaterialIndex = 0; MaterialIndex < NumMaterials; ++MaterialIndex)
			{
				int32 DefaultIndex = INDEX_NONE;
				QueryMaterialTextures(InComponent, MaterialIndex, &IsTextureAssetSuitable, DefaultIndex, OutTextures);
				if (OutDefault.Texture == nullptr && OutTextures.IsValidIndex(DefaultIndex))
				{
					OutDefault = OutTextures[DefaultIndex];
				}
			}

			// The query also lists the parameter values of parent instances, including one the component's own instance
			// replaces. No section samples such a texture, so a stroke on it would paint nothing.
			OutTextures.RemoveAll([InComponent](FPaintableTexture const& InEntry)
			{
				if (InEntry.bIsMeshTexture)
				{
					return false;
				}
				TArray<int32> MaterialIndices;
				FindMaterialIndicesSamplingTexture(InComponent, InEntry.Texture, MaterialIndices);
				return MaterialIndices.IsEmpty();
			});
		}

		/** The entry of the texture with the UV channel, else the first entry of the texture with any channel. */
		static int32 FindTextureEntry(TConstArrayView<FPaintableTexture> InTextures, UTexture const* InTexture, const int32 InUVChannel)
		{
			if (InTexture == nullptr)
			{
				return INDEX_NONE;
			}
			const int32 ExactIndex = InTextures.IndexOfByPredicate([InTexture, InUVChannel](FPaintableTexture const& InEntry)
			{
				return InEntry.Texture == InTexture && InEntry.UVChannelIndex == InUVChannel;
			});
			if (ExactIndex != INDEX_NONE)
			{
				return ExactIndex;
			}
			return InTextures.IndexOfByPredicate([InTexture](FPaintableTexture const& InEntry)
			{
				return InEntry.Texture == InTexture;
			});
		}
	}

	FTextureAssetChoices FindPaintableTextureAssets(TConstArrayView<UMeshComponent*> InComponents, TFunctionRef<IMeshPaintComponentAdapter const*(UMeshComponent*)> InFindAdapter,
		UTexture2D const* InCurrentTexture, const int32 InCurrentUVChannel)
	{
		FTextureAssetChoices Choices;
		FPaintableTexture Default;
		bool bFirstComponent = true;
		for (UMeshComponent* Component : InComponents)
		{
			IMeshPaintComponentAdapter const* Adapter = (Component != nullptr) ? InFindAdapter(Component) : nullptr;
			if (Adapter == nullptr || !Adapter->SupportsGpuTexturePaint())
			{
				continue;
			}

			if (bFirstComponent)
			{
				Private::QueryComponentTextureAssets(Component, Choices.Textures, Default);
				bFirstComponent = false;
				continue;
			}

			// Only the textures every component samples.
			TArray<FPaintableTexture> ComponentTextures;
			Private::QueryComponentTextureAssets(Component, ComponentTextures, Default);
			ComponentTextures.RemoveAll([&Choices](FPaintableTexture const& InEntry)
			{
				return !Choices.Textures.Contains(InEntry);
			});
			Choices.Textures = MoveTemp(ComponentTextures);
		}

		// A parameter override is taken without the suitability test, so the list is checked again.
		Choices.Textures.RemoveAll([](FPaintableTexture const& InEntry)
		{
			return InEntry.bIsMeshTexture || !Private::IsTextureAssetSuitable(InEntry.Texture);
		});

		Choices.SelectedIndex = Private::FindTextureEntry(Choices.Textures, InCurrentTexture, InCurrentUVChannel);
		if (Choices.SelectedIndex == INDEX_NONE)
		{
			Choices.SelectedIndex = Private::FindTextureEntry(Choices.Textures, Default.Texture, Default.UVChannelIndex);
		}
		if (Choices.SelectedIndex == INDEX_NONE && !Choices.Textures.IsEmpty())
		{
			Choices.SelectedIndex = 0;
		}
		return Choices;
	}
}

#undef LOCTEXT_NAMESPACE
