// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The Nanite and ray tracing proxy mesh build settings without Engine: their types resolve at /Script/Engine, their
// defaults and comparisons are pinned, and the Nanite assembly data writes a pinned DDC key layout.

#if WITH_LOW_LEVEL_TESTS

#include "Engine/MeshNaniteSettings.h"
#include "Engine/NaniteAssemblyData.h"
#include "Engine/Texture2D.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "TestHarness.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace UE::RenderAssets::Tests
{

TEST_CASE("RenderAssets::MeshNaniteSettings::TypesKeepEnginePath", "[RenderAssets][MeshNaniteSettings]")
{
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.MeshNaniteSettings")) == FMeshNaniteSettings::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.MeshRayTracingProxySettings")) == FMeshRayTracingProxySettings::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.MeshDisplacementMap")) == FMeshDisplacementMap::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.NaniteAssemblyData")) == FNaniteAssemblyData::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.NaniteAssemblyPart")) == FNaniteAssemblyPart::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.NaniteAssemblyNode")) == FNaniteAssemblyNode::StaticStruct());
	CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.NaniteAssemblyBoneInfluence")) == FNaniteAssemblyBoneInfluence::StaticStruct());
	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/Engine.ENaniteGenerateFallback")) == StaticEnum<ENaniteGenerateFallback>());
	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/Engine.ENaniteFallbackTarget")) == StaticEnum<ENaniteFallbackTarget>());
	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/Engine.ENaniteShapePreservation")) == StaticEnum<ENaniteShapePreservation>());
	CHECK(FindObject<UEnum>(nullptr, TEXT("/Script/Engine.ENaniteAssemblyNodeTransformSpace")) == StaticEnum<ENaniteAssemblyNodeTransformSpace>());

	// Properties are bound to the /Script/Engine types
	const UScriptStruct* Settings = FMeshNaniteSettings::StaticStruct();
	const FStructProperty* AssemblyProperty = CastField<FStructProperty>(Settings->FindPropertyByName(TEXT("NaniteAssemblyData")));
	REQUIRE(AssemblyProperty);
	CHECK(AssemblyProperty->Struct == FNaniteAssemblyData::StaticStruct());
	const FArrayProperty* MapsProperty = CastField<FArrayProperty>(Settings->FindPropertyByName(TEXT("DisplacementMaps")));
	REQUIRE(MapsProperty);
	const FStructProperty* MapProperty = CastField<FStructProperty>(MapsProperty->Inner);
	REQUIRE(MapProperty);
	CHECK(MapProperty->Struct == FMeshDisplacementMap::StaticStruct());
	const FObjectPropertyBase* TextureProperty = CastField<FObjectPropertyBase>(FMeshDisplacementMap::StaticStruct()->FindPropertyByName(TEXT("Texture")));
	REQUIRE(TextureProperty);
	CHECK(TextureProperty->PropertyClass == UTexture2D::StaticClass());
	const FEnumProperty* TargetProperty = CastField<FEnumProperty>(FMeshRayTracingProxySettings::StaticStruct()->FindPropertyByName(TEXT("FallbackTarget")));
	REQUIRE(TargetProperty);
	CHECK(TargetProperty->GetEnum() == StaticEnum<ENaniteFallbackTarget>());
}

TEST_CASE("RenderAssets::MeshNaniteSettings::DefaultsAndComparisons", "[RenderAssets][MeshNaniteSettings]")
{
	FMeshNaniteSettings Nanite;
	CHECK(!Nanite.bEnabled);
	CHECK(!Nanite.bExplicitTangents);
	CHECK(Nanite.bLerpUVs);
	CHECK(!Nanite.bSeparable);
	CHECK(Nanite.bVoxelNDF);
	CHECK(!Nanite.bVoxelOpacity);
	CHECK(Nanite.ShapePreservation == ENaniteShapePreservation::None);
	CHECK(Nanite.PositionPrecision == MIN_int32);
	CHECK(Nanite.NormalPrecision == -1);
	CHECK(Nanite.TangentPrecision == -1);
	CHECK(Nanite.BoneWeightPrecision == -1);
	CHECK(Nanite.TargetMinimumResidencyInKB == 0u);
	CHECK(Nanite.KeepPercentTriangles == 1.0f);
	CHECK(Nanite.TrimRelativeError == 0.0f);
	CHECK(Nanite.GenerateFallback == ENaniteGenerateFallback::PlatformDefault);
	CHECK(Nanite.FallbackTarget == ENaniteFallbackTarget::Auto);
	CHECK(Nanite.FallbackPercentTriangles == 1.0f);
	CHECK(Nanite.FallbackRelativeError == 1.0f);
	CHECK(Nanite.MaxEdgeLengthFactor == 0.0f);
	CHECK(Nanite.NumRays == 64);
	CHECK(Nanite.VoxelLevel == 0);
	CHECK(Nanite.RayBackUp == 0.0f);
	CHECK(Nanite.DisplacementUVChannel == 0);
	CHECK(Nanite.DisplacementMaps.IsEmpty());
	CHECK(!Nanite.NaniteAssemblyData.IsValid());
	// Auto may reduce; a full-percentage target with no trimming does not
	CHECK(Nanite.IsFallbackPotentiallyReduced());
	Nanite.FallbackTarget = ENaniteFallbackTarget::PercentTriangles;
	CHECK(!Nanite.IsFallbackPotentiallyReduced());

	FMeshNaniteSettings Other = Nanite;
	CHECK(Other == Nanite);
	Other.DisplacementMaps.AddDefaulted();
	CHECK(Other != Nanite);
	Other = Nanite;
	Other.NaniteAssemblyData.Parts.AddDefaulted();
	Other.NaniteAssemblyData.Nodes.AddDefaulted();
	CHECK(Other != Nanite);
	// A valid assembly always may reduce
	CHECK(Other.IsFallbackPotentiallyReduced());

	FMeshRayTracingProxySettings Proxy;
	CHECK(!Proxy.bEnabled);
	CHECK(Proxy.FallbackTarget == ENaniteFallbackTarget::Auto);
	CHECK(Proxy.FallbackPercentTriangles == 1.0f);
	CHECK(Proxy.FallbackRelativeError == 2.0f);
	CHECK(Proxy.FoliageOverOcclusionBias == 0.0f);
	CHECK(Proxy.IsPotentiallyReduced());
	Proxy.FallbackTarget = ENaniteFallbackTarget::RelativeError;
	Proxy.FallbackRelativeError = 0.0f;
	CHECK(!Proxy.IsPotentiallyReduced());
	CHECK(!(Proxy == FMeshRayTracingProxySettings()));
}

namespace
{
	/** Changes one scalar property of Value in place; returns false for properties it can't change (arrays, structs). */
	bool ChangeScalarProperty(const FProperty* Property, void* Value)
	{
		void* Data = Property->ContainerPtrToValuePtr<void>(Value);
		if (const FBoolProperty* Bool = CastField<FBoolProperty>(Property))
		{
			Bool->SetPropertyValue(Data, !Bool->GetPropertyValue(Data));
			return true;
		}
		const FNumericProperty* Numeric = CastField<FNumericProperty>(Property);
		if (const FEnumProperty* Enum = CastField<FEnumProperty>(Property))
		{
			Numeric = Enum->GetUnderlyingProperty();
		}
		if (!Numeric)
		{
			return false;
		}
		if (Numeric->IsFloatingPoint())
		{
			Numeric->SetFloatingPointPropertyValue(Data, Numeric->GetFloatingPointPropertyValue(Data) + 0.5);
		}
		else
		{
			Numeric->SetIntPropertyValue(Data, Numeric->GetSignedIntPropertyValue(Data) + 1);
		}
		return true;
	}

	/** Every scalar property takes part in operator==: changing any one of them makes the copy unequal. */
	template<typename T>
	int32 CountScalarPropertiesCompared()
	{
		int32 Compared = 0;
		for (TFieldIterator<FProperty> It(T::StaticStruct()); It; ++It)
		{
			T Original;
			T Changed = Original;
			if (ChangeScalarProperty(*It, &Changed))
			{
				INFO("Property " << TCHAR_TO_UTF8(*It->GetName()));
				CHECK(Changed != Original);
				++Compared;
			}
		}
		return Compared;
	}
}

TEST_CASE("RenderAssets::MeshNaniteSettings::EveryFieldCompared", "[RenderAssets][MeshNaniteSettings]")
{
	// 23 scalars, plus DisplacementMaps and NaniteAssemblyData, which DefaultsAndComparisons covers
	CHECK(CountScalarPropertiesCompared<FMeshNaniteSettings>() == 23);
	CHECK(CountScalarPropertiesCompared<FMeshRayTracingProxySettings>() == 5);
	CHECK(CountScalarPropertiesCompared<FMeshDisplacementMap>() == 2);

	// The texture, and a changed map inside the settings, take part too
	FMeshNaniteSettings Original;
	Original.DisplacementMaps.AddDefaulted();
	FMeshNaniteSettings Changed = Original;
	Changed.DisplacementMaps[0].Texture = UTexture2D::StaticClass()->GetDefaultObject<UTexture2D>();
	CHECK(Changed != Original);
	Changed = Original;
	Changed.DisplacementMaps[0].Magnitude = 1.0f;
	CHECK(Changed != Original);
}

TEST_CASE("RenderAssets::MeshNaniteSettings::AssemblyDDCBytes", "[RenderAssets][MeshNaniteSettings]")
{
	// An empty assembly writes only its validity
	{
		FNaniteAssemblyData Empty;
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes);
		Empty.SerializeForDDC(Writer);
		CHECK(Bytes.Num() == 4);
	}

	// A valid one writes the pinned assembly build-version GUID, then its parts and nodes
	FNaniteAssemblyData Data;
	FNaniteAssemblyPart& Part = Data.Parts.AddDefaulted_GetRef();
	Part.MeshObjectPath = FSoftObjectPath(TEXT("/Game/Mesh.Mesh"));
	Part.MaterialRemap = { 2, 3 };
	FNaniteAssemblyNode& Node = Data.Nodes.AddDefaulted_GetRef();
	Node.PartIndex = 0;
	Node.BoneInfluences.Add({ 4, 0.25f });

	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	Data.SerializeForDDC(Writer);

	FMemoryReader Reader(Bytes);
	bool bValid = false;
	FGuid Version;
	FString Path;
	TArray<int32> Remap;
	TArray<FNaniteAssemblyNode> Nodes;
	Reader << bValid << Version << Path << Remap << Nodes;
	CHECK(bValid);
	CHECK(Version == FGuid(TEXT("6B0E2D9A-4F3C-4E71-9A58-2C1D7B8E4F06")));
	CHECK(Path == TEXT("/Game/Mesh.Mesh"));
	CHECK(Remap == Part.MaterialRemap);
	CHECK(Nodes == Data.Nodes);
	CHECK(Reader.Tell() == Bytes.Num());
	CHECK(!Reader.IsError());
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
