// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialEngineData.h"
#include "Materials/MaterialInstanceConstantEngineData.h"
#include "Materials/MaterialInstanceDynamicEngineData.h"
#include "Materials/MaterialInstanceEngineData.h"
#include "Materials/MaterialInterfaceEngineData.h"

#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/NeuralProfile.h"
#include "Engine/SpecularProfile.h"
#include "Engine/SubsurfaceProfile.h"
#include "Engine/Texture.h"
#include "Engine/TextureCollection.h"
#include "Engine/TextureStreamingTypes.h"
#include "Engine/ToonProfile.h"
#include "MaterialCache/MaterialCacheField.h"
#include "MaterialCachedData.h"
#include "MaterialDomain.h"
#include "Materials/IMaterialHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInstanceSupport.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialRenderProxy.h"
#include "MaterialShared.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "PhysicalMaterials/PhysicalMaterialMask.h"
#include "Rendering/ToonProfileAtlas.h"
#include "RenderingThread.h"
#include "SceneManagement.h"
#include "SceneView.h"
#include "SparseVolumeTexture/SparseVolumeTexture.h"
#include "Streaming/StreamableRenderResourceState.h"
#include "Streaming/TextureStreamingHelpers.h"
#include "UObject/FortniteMainBranchObjectVersion.h"
#include "VT/RuntimeVirtualTexture.h"

#if WITH_EDITOR
#include "Materials/MaterialUpdateContext.h"
#include "ObjectCacheEventSink.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialEngineData)
#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialInstanceConstantEngineData)
#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialInstanceDynamicEngineData)
#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialInstanceEngineData)
#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialInterfaceEngineData)

static EMaterialGetParameterValueFlags MakeEngineParameterValueFlags(bool bOveriddenOnly)
{
	EMaterialGetParameterValueFlags Result = EMaterialGetParameterValueFlags::CheckInstanceOverrides;
	if (!bOveriddenOnly)
	{
		Result |= EMaterialGetParameterValueFlags::CheckNonOverrides;
	}
	return Result;
}

static FPostProcessMaterialNode* FindExistingBlendablePostProcessNode(const FFinalPostProcessSettings& Dest, const UMaterialInterface* Material, const UMaterial* Base)
{
	EBlendableLocation Location = Material->GetBlendableLocation(Base);
	int32 Priority = Material->GetBlendablePriority(Base);

	FBlendableEntry* Iterator = nullptr;

	for (FPostProcessMaterialNode* DataPtr = Dest.BlendableManager.IterateBlendables<FPostProcessMaterialNode>(Iterator); DataPtr; DataPtr = Dest.BlendableManager.IterateBlendables<FPostProcessMaterialNode>(Iterator))
	{
		// Only consider materials that are set as blendable, and only nodes with a MID: the caller blends into the node
		// through GetMID(). For a matching node built without a MID this returns null, and OverrideBlendableSettings pushes
		// a new node with a MID from View.State->GetReusableMID.
		if (DataPtr->GetIsBlendable() && DataPtr->HasMID() && DataPtr->GetLocation() == Location && DataPtr->GetPriority() == Priority && DataPtr->GetMID()->GetMaterial() == Base)
		{
			return DataPtr;
		}
	}

	return nullptr;
}

FMaterialInterfaceEngineData::FMaterialInterfaceEngineData() = default;
FMaterialInterfaceEngineData::~FMaterialInterfaceEngineData() = default;

UPhysicalMaterial* FMaterialInterfaceEngineData::GetPhysicalMaterial() const
{
	LowLevelFatalError(TEXT("Pure virtual not implemented (%s)"), TEXT("FMaterialInterfaceEngineData::GetPhysicalMaterial"));
	return nullptr;
}

UPhysicalMaterialMask* FMaterialInterfaceEngineData::GetPhysicalMaterialMask() const
{
	LowLevelFatalError(TEXT("Pure virtual not implemented (%s)"), TEXT("FMaterialInterfaceEngineData::GetPhysicalMaterialMask"));
	return nullptr;
}

UPhysicalMaterial* FMaterialInterfaceEngineData::GetPhysicalMaterialFromMap(int32 Index) const
{
	LowLevelFatalError(TEXT("Pure virtual not implemented (%s)"), TEXT("FMaterialInterfaceEngineData::GetPhysicalMaterialFromMap"));
	return nullptr;
}

void FMaterialInterfaceEngineData::OverrideBlendableSettings(FSceneView& View, float Weight) const
{
	check(Weight > 0.0f && Weight <= 1.0f);

	const UMaterialInterface& Owner = GetOwner();
	FFinalPostProcessSettings& Dest = View.FinalPostProcessSettings;

	const UMaterial* Base = Owner.GetMaterial();

	// should we use UMaterial::GetDefaultMaterial(Domain) instead of skipping the material

	if (!Base || Base->MaterialDomain != MD_PostProcess)
	{
		return;
	}

	if (View.IsRuntimeReflectionCapture())
	{
		// Runtime reflection captures support applying a post process material, even when no View.State is set.
		// These can't use a MID because they have no View.State to store it on, but since it's a singleton material,
		// it can't blend, and so it doesn't need one.  The "const_cast" is unavoidable here, as FPostProcessMaterialNode
		// supports modification of the material interface when it's a MID, forcing the member to be non-const, but it
		// won't actually be modified when not a MID.
		FPostProcessMaterialNode MaterialNode(const_cast<UMaterialInterface*>(&Owner), Owner.GetBlendableLocation(Base), 0, false);
		Dest.BlendableManager.PushBlendableData(1.0f, MaterialNode);
		return;
	}
	else if (!View.State)
	{
		return;
	}

	// Materials that write to UserSceneTexture outputs are automatically non-blendable
	bool bIsBlendable = Base->bIsBlendable && Owner.GetUserSceneTextureOutput(Base) == NAME_None;

	FPostProcessMaterialNode* DestNode = bIsBlendable ? FindExistingBlendablePostProcessNode(Dest, &Owner, Base) : nullptr;

	// is this the first one of this material?
	if (!DestNode)
	{
		UMaterialInstanceDynamic* InitialMID = View.State->GetReusableMID(const_cast<UMaterialInterface*>(&Owner));

		if (InitialMID)
		{
			// If the initial node is faded in partly we add the base material (it's assumed to be the neutral state, see docs)
			// and then blend in the material instance (it it's the base there is no need for that)
			const UMaterialInterface* SourceData = (Weight < 1.0f) ? Base : &Owner;

			InitialMID->CopyScalarAndVectorParameters(*SourceData, View.GetShaderPlatform());

			FPostProcessMaterialNode InitialNode(InitialMID, Owner.GetBlendableLocation(Base), Owner.GetBlendablePriority(Base), bIsBlendable);

			// no blending needed on this one
			FPostProcessMaterialNode* InitialDestNode = Dest.BlendableManager.PushBlendableData(1.0f, InitialNode);

			if (Weight < 1.0f && &Owner != Base)
			{
				// We are not done, we still need to fade with SrcMID
				DestNode = InitialDestNode;
			}
		}
	}

	if (DestNode)
	{
		// we apply this material on top of an existing one
		UMaterialInstanceDynamic* DestMID = DestNode->GetMID();
		check(DestMID);

		// The blending functions below only work on instances, so skip blending if we are just a material interface.
		// This can happen in two scenarios:
		// 1. A wrong material type is assigned into the post process material array.
		// 2. The same material is placed in twice.  The MID lookup code above won't create two separate MIDs for the same
		//    material resulting in this code trying to blend a MID w/ a MaterialInterface.
		if (Owner.IsA<UMaterialInstance>())
		{
			// Attempt to cast the UMaterialInterface to a UMaterialInstance pointer.
			UMaterialInstance* SrcMI = static_cast<UMaterialInstance*>(const_cast<UMaterialInterface*>(&Owner));
			check(SrcMI);

			// Here we could check for Weight=1.0 and use copy instead of interpolate but that case quite likely not intended anyway.

			// a material already exists, blend (Scalar and Vector parameters) with existing ones
			DestMID->K2_InterpolateMaterialInstanceParams(DestMID, SrcMI, Weight);
		}
	}
}

USubsurfaceProfile* FMaterialInterfaceEngineData::GetSubsurfaceProfile_Internal() const
{
	return nullptr;
}

USubsurfaceProfile* FMaterialInterfaceEngineData::GetSubsurfaceProfileRoot_Internal() const
{
	return nullptr;
}

uint32 FMaterialInterfaceEngineData::NumSubsurfaceProfileRoot_Internal() const
{
	return 0u;
}

USubsurfaceProfile* FMaterialInterfaceEngineData::GetSubsurfaceProfileRoot_Internal(uint32 Index) const
{
	return nullptr;
}

USubsurfaceProfile* FMaterialInterfaceEngineData::GetSubsurfaceProfileOverride_Internal() const
{
	return nullptr;
}

uint32 FMaterialInterfaceEngineData::NumSpecularProfile_Internal() const
{
	return 0u;
}

USpecularProfile* FMaterialInterfaceEngineData::GetSpecularProfile_Internal(uint32 Index) const
{
	return nullptr;
}

USpecularProfile* FMaterialInterfaceEngineData::GetSpecularProfileOverride_Internal() const
{
	return nullptr;
}

uint32 FMaterialInterfaceEngineData::NumToonProfile_Internal() const
{
	return 0u;
}

UToonProfile* FMaterialInterfaceEngineData::GetToonProfile_Internal(uint32 Index) const
{
	return nullptr;
}

const FDefaultToonProfileEntry* FMaterialInterfaceEngineData::GetToonProfileEntry_Internal(uint32 Index) const
{
	return nullptr;
}

UToonProfile* FMaterialInterfaceEngineData::GetToonProfileOverride_Internal() const
{
	return nullptr;
}

UNeuralProfile* FMaterialInterfaceEngineData::GetNeuralProfile_Internal() const
{
	return nullptr;
}

bool FMaterialInterfaceEngineData::GetTextureCollectionParameterValue(const FHashedMaterialParameterInfo& ParameterInfo, UTextureCollection*& OutValue, bool bOveriddenOnly) const
{
	FMaterialParameterMetadata Result;
	if (GetOwner().GetParameterValue(EMaterialParameterType::TextureCollection, ParameterInfo, Result, MakeEngineParameterValueFlags(bOveriddenOnly)))
	{
		OutValue = Result.Value.TextureCollection;
		return true;
	}
	return false;
}

bool FMaterialInterfaceEngineData::GetRuntimeVirtualTextureParameterValue(const FHashedMaterialParameterInfo& ParameterInfo, URuntimeVirtualTexture*& OutValue, bool bOveriddenOnly) const
{
	FMaterialParameterMetadata Result;
	if (GetOwner().GetParameterValue(EMaterialParameterType::RuntimeVirtualTexture, ParameterInfo, Result, MakeEngineParameterValueFlags(bOveriddenOnly)))
	{
		OutValue = Result.Value.RuntimeVirtualTexture;
		return true;
	}
	return false;
}

bool FMaterialInterfaceEngineData::GetSparseVolumeTextureParameterValue(const FHashedMaterialParameterInfo& ParameterInfo, USparseVolumeTexture*& OutValue, bool bOveriddenOnly) const
{
	FMaterialParameterMetadata Result;
	if (GetOwner().GetParameterValue(EMaterialParameterType::SparseVolumeTexture, ParameterInfo, Result, MakeEngineParameterValueFlags(bOveriddenOnly)))
	{
		OutValue = Result.Value.SparseVolumeTexture;
		return true;
	}
	return false;
}

bool FMaterialInterfaceEngineData::GetToonProfileParameterValue(const FHashedMaterialParameterInfo& ParameterInfo, UToonProfile*& OutValue, bool bOveriddenOnly) const
{
	FMaterialParameterMetadata Result;
	if (GetOwner().GetParameterValue(EMaterialParameterType::ToonProfile, ParameterInfo, Result, MakeEngineParameterValueFlags(bOveriddenOnly)))
	{
		OutValue = Result.Value.ToonProfile;
		return true;
	}
	return false;
}

bool FMaterialInterfaceEngineData::GetFontParameterValue(const FHashedMaterialParameterInfo& ParameterInfo, UFont*& OutFontValue, int32& OutFontPage, bool bOveriddenOnly) const
{
	FMaterialParameterMetadata Result;
	if (GetOwner().GetParameterValue(EMaterialParameterType::Font, ParameterInfo, Result, MakeEngineParameterValueFlags(bOveriddenOnly)))
	{
		OutFontValue = Result.Value.Font.Value;
		OutFontPage = Result.Value.Font.Page;
		return true;
	}
	return false;
}

void UE::MaterialEngine::GetStreamingRenderAssetPrimitiveInfo(
	const FMaterialCachedTexturesSamplingInfo& CachedSamplingInfo,
	const FBoxSphereBounds& ComponentBounds,
	const float ComponentScaling,
	const FMeshUVChannelInfo& InUVChannelData,
	const EMaterialQualityLevel::Type& MaterialQualityLevel,
	TArray<FStreamingRenderAssetPrimitiveInfo>& OutStreamingTextures)
{
	const TArray<uint16>& Mapping = CachedSamplingInfo.ShaderPlatformMapping.QualityMapping[MaterialQualityLevel];

	for (const uint16& SamplingInfoIndex : Mapping)
	{
		check(CachedSamplingInfo.TextureSamplingInfos.IsValidIndex(SamplingInfoIndex));
		const FTextureSamplingInfo& TextureSamplingInfo = CachedSamplingInfo.TextureSamplingInfos[SamplingInfoIndex];
		check(TextureSamplingInfo.Texture);

		const float TextureDensity = [&]
		{
			const float MaterialDensity = TextureSamplingInfo.GetTextureDensity(InUVChannelData);
			// fallback based on FStreamingTextureLevelContext::ProcessMaterial
			if (!MaterialDensity)
			{
				return InUVChannelData.LocalUVDensities[0];
			}
			return MaterialDensity;
		}();

		FStreamingRenderAssetPrimitiveInfo& Info = OutStreamingTextures.AddDefaulted_GetRef();
		Info.RenderAsset = TextureSamplingInfo.Texture;
		Info.TexelFactor = TextureDensity * ComponentScaling;
		Info.PackedRelativeBox = PackedRelativeBox_Identity;
		UnpackRelativeBox(ComponentBounds, Info.PackedRelativeBox, Info.Bounds);

		// checkSlow rather than ensure: this runs per-texture-per-primitive on every SSAM registration.
		// The invariant is that TextureDensity (from the cache or UV fallback) and ComponentScaling are finite;
		// non-finite values imply an upstream bug worth catching in Debug builds, not worth the per-call cost
		// in Development/Test/Shipping.
		checkSlow(FMath::IsFinite(Info.TexelFactor));
	}
}

FMaterialEngineData::FMaterialEngineData() = default;
FMaterialEngineData::~FMaterialEngineData() = default;

UPhysicalMaterial* FMaterialEngineData::GetPhysicalMaterial() const
{
	if (GEngine)
	{
		const FMaterialEngineProperties& EngineProps = GetOwner().GetPartial<FMaterialEngineProperties>();
		return (EngineProps.PhysMaterial != nullptr) ? EngineProps.PhysMaterial.Get() : GEngine->GetDefaultPhysMaterial();
	}
	return nullptr;
}

UPhysicalMaterialMask* FMaterialEngineData::GetPhysicalMaterialMask() const
{
	return GetOwner().GetPartial<FMaterialEngineProperties>().PhysMaterialMask;
}

UPhysicalMaterial* FMaterialEngineData::GetPhysicalMaterialFromMap(int32 Index) const
{
	if (Index >= 0 && Index < EPhysicalMaterialMaskColor::MAX)
	{
		return GetOwner().GetPartial<FMaterialEngineProperties>().PhysicalMaterialMap[Index];
	}
	return nullptr;
}

USubsurfaceProfile* FMaterialEngineData::GetSubsurfaceProfile_Internal() const
{
	checkSlow(IsInGameThread());
	return SubsurfaceProfile;
}

USubsurfaceProfile* FMaterialEngineData::GetSubsurfaceProfileRoot_Internal() const
{
	checkSlow(IsInGameThread());
	return SubsurfaceProfile;
}

uint32 FMaterialEngineData::NumSubsurfaceProfileRoot_Internal() const
{
	return SubsurfaceProfiles.Num();
}

USubsurfaceProfile* FMaterialEngineData::GetSubsurfaceProfileRoot_Internal(uint32 Index) const
{
	checkSlow(IsInGameThread());
	check(Index < uint32(SubsurfaceProfiles.Num()));
	return SubsurfaceProfiles[Index];
}

USubsurfaceProfile* FMaterialEngineData::GetSubsurfaceProfileOverride_Internal() const
{
	checkSlow(IsInGameThread());
	return nullptr; // No override for root material
}

uint32 FMaterialEngineData::NumSpecularProfile_Internal() const
{
	return SpecularProfiles.Num();
}

USpecularProfile* FMaterialEngineData::GetSpecularProfile_Internal(uint32 Index) const
{
	checkSlow(IsInGameThread());
	check(Index < uint32(SpecularProfiles.Num()));
	return SpecularProfiles[Index];
}

UNeuralProfile* FMaterialEngineData::GetNeuralProfile_Internal() const
{
	checkSlow(IsInGameThread());
	return NeuralProfile;
}

uint32 FMaterialEngineData::NumToonProfile_Internal() const
{
	return ToonProfiles.Num();
}

UToonProfile* FMaterialEngineData::GetToonProfile_Internal(uint32 Index) const
{
	checkSlow(IsInGameThread());
	check(Index < uint32(ToonProfiles.Num()));
	return ToonProfiles[Index].ToonProfile;
}

const FDefaultToonProfileEntry* FMaterialEngineData::GetToonProfileEntry_Internal(uint32 Index) const
{
	checkSlow(IsInGameThread());
	check(Index < uint32(ToonProfiles.Num()));
	return &ToonProfiles[Index];
}

TArrayView<const TObjectPtr<UPhysicalMaterial>> FMaterialEngineData::GetRenderTracePhysicalMaterialOutputs() const
{
	return MakeArrayView(GetOwner().GetPartial<FMaterialEngineProperties>().RenderTracePhysicalMaterialOutputs);
}

void FMaterialEngineData::SetRenderTracePhysicalMaterialOutputs(TArrayView<TObjectPtr<UPhysicalMaterial>> PhysicalMaterials)
{
	GetOwner().GetPartial<FMaterialEngineProperties>().RenderTracePhysicalMaterialOutputs = PhysicalMaterials;
}

FMaterialInstanceEngineData::FMaterialInstanceEngineData() = default;
FMaterialInstanceEngineData::~FMaterialInstanceEngineData() = default;

UPhysicalMaterial* FMaterialInstanceEngineData::GetPhysicalMaterial() const
{
	const UMaterialInstance& Owner = GetOwner();
	if (Owner.GetReentrantFlag())
	{
		return UMaterial::GetDefaultMaterial(MD_Surface)->GetPartial<FMaterialInterfaceEngineData>().GetPhysicalMaterial();
	}

	FMICReentranceGuard Guard(const_cast<UMaterialInstance*>(&Owner)); // should not need this to determine loop

	if (Owner.bOverridePhysMaterial)
	{
		const FMaterialInstanceEngineProperties& EngineProps = Owner.GetPartial<FMaterialInstanceEngineProperties>();
		if (EngineProps.PhysMaterial)
		{
			return EngineProps.PhysMaterial;
		}
		else
		{
			UPhysicalMaterial* DefaultPhysMaterial = GEngine->GetDefaultPhysMaterial();
			check(DefaultPhysMaterial != nullptr);
			return DefaultPhysMaterial;
		}
	}
	else if (Owner.Parent)
	{
		// If no physical material has been associated with this instance, simply use the parent's physical material.
		return Owner.Parent->GetPartial<FMaterialInterfaceEngineData>().GetPhysicalMaterial();
	}
	else
	{
		// no material specified and no parent, fall back to default physical material
		UPhysicalMaterial* DefaultPhysMaterial = GEngine->GetDefaultPhysMaterial();
		check(DefaultPhysMaterial != nullptr);
		return DefaultPhysMaterial;
	}
}

UPhysicalMaterialMask* FMaterialInstanceEngineData::GetPhysicalMaterialMask() const
{
	return nullptr;
}

UPhysicalMaterial* FMaterialInstanceEngineData::GetPhysicalMaterialFromMap(int32 Index) const
{
	if (Index < 0 || Index >= EPhysicalMaterialMaskColor::MAX)
	{
		return nullptr;
	}
	return GetOwner().GetPartial<FMaterialInstanceEngineProperties>().PhysicalMaterialMap[Index];
}

USubsurfaceProfile* FMaterialInstanceEngineData::GetSubsurfaceProfile_Internal() const
{
	checkSlow(IsInGameThread());
	const UMaterialInstance& Owner = GetOwner();
	if (Owner.bOverrideSubsurfaceProfile)
	{
		return SubsurfaceProfile;
	}

	// go up the chain if possible
	return Owner.Parent ? Owner.Parent->GetPartial<FMaterialInterfaceEngineData>().GetSubsurfaceProfile_Internal() : nullptr;
}

USubsurfaceProfile* FMaterialInstanceEngineData::GetSubsurfaceProfileRoot_Internal() const
{
	// Return the subsurface profile form the root material to create named parameters.
	checkSlow(IsInGameThread());
	const UMaterialInstance& Owner = GetOwner();
	return Owner.Parent ? Owner.Parent->GetPartial<FMaterialInterfaceEngineData>().GetSubsurfaceProfileRoot_Internal() : nullptr;
}

uint32 FMaterialInstanceEngineData::NumSubsurfaceProfileRoot_Internal() const
{
	// Return the subsurface profile count form the root material.
	checkSlow(IsInGameThread());
	const UMaterialInstance& Owner = GetOwner();
	return Owner.Parent ? Owner.Parent->GetPartial<FMaterialInterfaceEngineData>().NumSubsurfaceProfileRoot_Internal() : 0u;
}

USubsurfaceProfile* FMaterialInstanceEngineData::GetSubsurfaceProfileRoot_Internal(uint32 Index) const
{
	// Return the Subsurface profile from the root material.
	checkSlow(IsInGameThread());
	const UMaterialInstance& Owner = GetOwner();
	return Owner.Parent ? Owner.Parent->GetPartial<FMaterialInterfaceEngineData>().GetSubsurfaceProfileRoot_Internal(Index) : nullptr;
}

USubsurfaceProfile* FMaterialInstanceEngineData::GetSubsurfaceProfileOverride_Internal() const
{
	// Return the possible override for all the instance, but root material always return null as no override since in this case the material Profile itself will be used.
	// The single overriden SSSProbile will overide all the Probile from the root material.
	checkSlow(IsInGameThread());
	const UMaterialInstance& Owner = GetOwner();
	if (Owner.bOverrideSubsurfaceProfile)
	{
		return SubsurfaceProfile;
	}
	return Owner.Parent ? Owner.Parent->GetPartial<FMaterialInterfaceEngineData>().GetSubsurfaceProfileOverride_Internal() : nullptr;
}

uint32 FMaterialInstanceEngineData::NumSpecularProfile_Internal() const
{
	// Return the specular profile count form the root material.
	checkSlow(IsInGameThread());
	const UMaterialInstance& Owner = GetOwner();
	return Owner.Parent ? Owner.Parent->GetPartial<FMaterialInterfaceEngineData>().NumSpecularProfile_Internal() : 0u;
}

USpecularProfile* FMaterialInstanceEngineData::GetSpecularProfile_Internal(uint32 Index) const
{
	// Return the Specular profile from the root material.
	checkSlow(IsInGameThread());
	const UMaterialInstance& Owner = GetOwner();
	return Owner.Parent ? Owner.Parent->GetPartial<FMaterialInterfaceEngineData>().GetSpecularProfile_Internal(Index) : nullptr;
}

USpecularProfile* FMaterialInstanceEngineData::GetSpecularProfileOverride_Internal() const
{
	// Recursively look for override among the ancestors
	const UMaterialInstance& Owner = GetOwner();
	const FMaterialInstanceEngineProperties& EngineProps = Owner.GetPartial<FMaterialInstanceEngineProperties>();
	USpecularProfile* Out = nullptr;
	if (Owner.bOverrideSpecularProfile && EngineProps.SpecularProfileOverride)
	{
		Out = EngineProps.SpecularProfileOverride;
	}
	else if (Owner.Parent)
	{
		Out = Owner.Parent->GetPartial<FMaterialInterfaceEngineData>().GetSpecularProfileOverride_Internal();
	}
	return Out;
}

uint32 FMaterialInstanceEngineData::NumToonProfile_Internal() const
{
	// Return the toon profile count form the root material.
	checkSlow(IsInGameThread());
	return GetOwner().GetPartial<FMaterialInstanceEngineProperties>().MaterialInstanceToonProfiles.Num();
}

UToonProfile* FMaterialInstanceEngineData::GetToonProfile_Internal(uint32 Index) const
{
	// Return the Toon profile from the root material.
	checkSlow(IsInGameThread());
	const FMaterialInstanceEngineProperties& EngineProps = GetOwner().GetPartial<FMaterialInstanceEngineProperties>();
	check(Index < uint32(EngineProps.MaterialInstanceToonProfiles.Num()));
	return EngineProps.MaterialInstanceToonProfiles[Index].ToonProfile;
}

const FDefaultToonProfileEntry* FMaterialInstanceEngineData::GetToonProfileEntry_Internal(uint32 Index) const
{
	// Return the Toon profile from the root material.
	checkSlow(IsInGameThread());
	const FMaterialInstanceEngineProperties& EngineProps = GetOwner().GetPartial<FMaterialInstanceEngineProperties>();
	check(Index < uint32(EngineProps.MaterialInstanceToonProfiles.Num()));
	return &EngineProps.MaterialInstanceToonProfiles[Index];
}

UToonProfile* FMaterialInstanceEngineData::GetToonProfileOverride_Internal() const
{
	return nullptr;
}

FMaterialInstanceConstantEngineData::FMaterialInstanceConstantEngineData() = default;
FMaterialInstanceConstantEngineData::~FMaterialInstanceConstantEngineData() = default;

UPhysicalMaterialMask* FMaterialInstanceConstantEngineData::GetPhysicalMaterialMask() const
{
	return GetOwner().GetPartial<FMaterialInstanceConstantEngineProperties>().PhysMaterialMask;
}

UTextureCollection* FMaterialInstanceConstantEngineData::K2_GetTextureCollectionParameterValue(FName ParameterName)
{
	UTextureCollection* Result = nullptr;
	GetTextureCollectionParameterValue(ParameterName, Result);
	return Result;
}

namespace UE::Materials::Private
{
	void SetTextureCollectionParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UTextureCollection* Value);
	void SetParameterCollectionParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UMaterialParameterCollection* Value);
	void SetRuntimeVirtualTextureParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, URuntimeVirtualTexture* Value);
	void SetMaterialCacheFieldParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UMaterialCacheField* Value);
	void SetSparseVolumeTextureParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, USparseVolumeTexture* Value);
	void SetFontParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UFont* FontValue, int32 FontPage);
	void SetToonProfileParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UToonProfile* Value);
}

FMaterialInstanceDynamicEngineData::FMaterialInstanceDynamicEngineData() = default;
FMaterialInstanceDynamicEngineData::~FMaterialInstanceDynamicEngineData() = default;

void FMaterialInstanceDynamicEngineData::SetRuntimeVirtualTextureParameterValue(FName ParameterName, URuntimeVirtualTexture* Value)
{
	FMaterialParameterInfo ParameterInfo(ParameterName);
	UE::Materials::Private::SetRuntimeVirtualTextureParameterValueOnInstance(GetOwner(), ParameterInfo, Value);
}

void FMaterialInstanceDynamicEngineData::SetRuntimeVirtualTextureParameterValueByInfo(const FMaterialParameterInfo& ParameterInfo, URuntimeVirtualTexture* Value)
{
	UE::Materials::Private::SetRuntimeVirtualTextureParameterValueOnInstance(GetOwner(), ParameterInfo, Value);
}

void FMaterialInstanceDynamicEngineData::SetMaterialCacheFieldParameterValue(FName ParameterName, UMaterialCacheField* Value)
{
	FMaterialParameterInfo ParameterInfo(ParameterName);
	UE::Materials::Private::SetMaterialCacheFieldParameterValueOnInstance(GetOwner(), ParameterInfo, Value);
}

void FMaterialInstanceDynamicEngineData::SetMaterialCacheFieldParameterValueByInfo(const FMaterialParameterInfo& ParameterInfo, UMaterialCacheField* Value)
{
	UE::Materials::Private::SetMaterialCacheFieldParameterValueOnInstance(GetOwner(), ParameterInfo, Value);
}

void FMaterialInstanceDynamicEngineData::SetSparseVolumeTextureParameterValue(FName ParameterName, USparseVolumeTexture* Value)
{
	FMaterialParameterInfo ParameterInfo(ParameterName);
	UE::Materials::Private::SetSparseVolumeTextureParameterValueOnInstance(GetOwner(), ParameterInfo, Value);
}

void FMaterialInstanceDynamicEngineData::SetTextureCollectionParameterValueByInfo(const FMaterialParameterInfo& ParameterInfo, UTextureCollection* Value)
{
	UE::Materials::Private::SetTextureCollectionParameterValueOnInstance(GetOwner(), ParameterInfo, Value);
}

void FMaterialInstanceDynamicEngineData::SetTextureCollectionParameterValue(FName ParameterName, UTextureCollection* Value)
{
	FMaterialParameterInfo ParameterInfo(ParameterName);
	SetTextureCollectionParameterValueByInfo(ParameterInfo, Value);
}

UTextureCollection* FMaterialInstanceDynamicEngineData::K2_GetTextureCollectionParameterValueByInfo(const FMaterialParameterInfo& ParameterInfo)
{
	UTextureCollection* Result = nullptr;
	GetTextureCollectionParameterValue(ParameterInfo, Result);
	return Result;
}

UTextureCollection* FMaterialInstanceDynamicEngineData::K2_GetTextureCollectionParameterValue(FName ParameterName)
{
	FMaterialParameterInfo ParameterInfo(ParameterName);
	return K2_GetTextureCollectionParameterValueByInfo(ParameterInfo);
}

void FMaterialInstanceDynamicEngineData::SetFontParameterValue(const FMaterialParameterInfo& ParameterInfo, UFont* FontValue, int32 FontPage)
{
	UE::Materials::Private::SetFontParameterValueOnInstance(GetOwner(), ParameterInfo, FontValue, FontPage);
}

FFontParameterValue::ValueType FFontParameterValue::GetValue(const FFontParameterValue& Parameter)
{
	ValueType Value = NULL;
	if (Parameter.FontValue && Parameter.FontValue->Textures.IsValidIndex(Parameter.FontPage))
	{
		// get the texture for the font page
		Value = Parameter.FontValue->Textures[Parameter.FontPage];
	}
	return Value;
}

namespace UE::Materials::Private
{

struct FMaterialInstanceEngineAccess
{
	static void CacheTexturesSamplingInfo(UMaterialInstance& Instance)
	{
		Instance.CacheTexturesSamplingInfo();
	}
};

static bool IsSingleFontOverrideRedundant(const UMaterialInterface* Parent, const FFontParameterValue& Param)
{
	if (!Parent || Param.ParameterInfo.Association != EMaterialParameterAssociation::GlobalParameter)
	{
		return false;
	}
	UFont* ParentFont = nullptr;
	int32 ParentPage = 0;
	return Parent->GetPartial<FMaterialInterfaceEngineData>().GetFontParameterValue(Param.ParameterInfo, ParentFont, ParentPage)
		&& ParentFont == Param.FontValue
		&& ParentPage == Param.FontPage;
}

template <typename ParameterType>
static void GameThread_UpdateEngineMIParameter(UMaterialInstance& Instance, const ParameterType& Parameter, bool bSingleOverrideRedundant = false)
{
	FMaterialInstanceRenderProxy* RenderProxy = Instance.PrepareRenderProxyForParameterUpdate(bSingleOverrideRedundant);
	if (RenderProxy)
	{
		const FMaterialParameterInfo& ParameterInfo = Parameter.ParameterInfo;
		typename ParameterType::ValueType Value = ParameterType::GetValue(Parameter);
		ENQUEUE_RENDER_COMMAND(SetMIParameterValue)(
			[RenderProxy, ParameterInfo, Value](FRHICommandListImmediate& RHICmdList)
			{
				RenderProxy->RenderThread_UpdateParameter(ParameterInfo, Value);
				RenderProxy->CacheUniformExpressions(RHICmdList, false);
			});
	}
}

void SetTextureCollectionParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UTextureCollection* Value)
{
	LLM_SCOPE(ELLMTag::MaterialInstance);

	if (Value)
	{
		Value->ConditionalPostLoad();
	}

	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	FTextureCollectionParameterValue* ParameterValue = GameThread_FindParameterByName(EngineProps.TextureCollectionParameterValues, ParameterInfo);

	bool bForceUpdate = false;
	if (!ParameterValue)
	{
		// If there's no element for the named parameter in array yet, add one.
		ParameterValue = new(EngineProps.TextureCollectionParameterValues) FTextureCollectionParameterValue;
		ParameterValue->ParameterInfo = ParameterInfo;
		ParameterValue->ExpressionGUID.Invalidate();
		bForceUpdate = true;
	}

	// Don't enqueue an update if it isn't needed
	if (bForceUpdate || ParameterValue->ParameterValue != Value)
	{
		// set as an ensure, because it is somehow possible to accidentally pass non-textures into here via blueprints...
		if (Value && ensureMsgf(Value->IsA(UTextureCollection::StaticClass()), TEXT("Expecting a UTextureCollection! Value='%s' class='%s'"), *Value->GetName(), *Value->GetClass()->GetName()))
		{
			ParameterValue->ParameterValue = Value;
			Value->AddToCluster(&Instance, true);
			// Update the material instance data in the rendering thread.
			GameThread_UpdateEngineMIParameter(Instance, *ParameterValue);

			// The textures of the collection are part of the streaming-texture sampling cache,
			// so it must be rebuilt for the new collection.
			FMaterialInstanceEngineAccess::CacheTexturesSamplingInfo(Instance);

#if WITH_EDITOR
			FObjectCacheEventSink::NotifyMaterialChanged_Concurrent(&Instance);
#endif
		}
	}
}

void SetParameterCollectionParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UMaterialParameterCollection* Value)
{
	LLM_SCOPE(ELLMTag::MaterialInstance);

	if (Value)
	{
		Value->ConditionalPostLoad();
	}

	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	FParameterCollectionParameterValue* ParameterValue = GameThread_FindParameterByName(EngineProps.ParameterCollectionParameterValues, ParameterInfo);

	bool bForceUpdate = false;
	if (!ParameterValue)
	{
		// If there's no element for the named parameter in array yet, add one.
		ParameterValue = new(EngineProps.ParameterCollectionParameterValues) FParameterCollectionParameterValue;
		ParameterValue->ParameterInfo = ParameterInfo;
		ParameterValue->ExpressionGUID.Invalidate();
		bForceUpdate = true;
	}

	// Don't enqueue an update if it isn't needed
	if (bForceUpdate || ParameterValue->ParameterValue != Value)
	{
		// set as an ensure, because it is somehow possible to accidentally pass non-parameters into here via blueprints...
		if (Value && ensureMsgf(Value->IsA(UMaterialParameterCollection::StaticClass()), TEXT("Expecting a UMaterialParameterCollection! Value='%s' class='%s'"), *Value->GetName(), *Value->GetClass()->GetName()))
		{
			ParameterValue->ParameterValue = Value;
			Value->AddToCluster(&Instance, true);
			// Update the material instance data in the rendering thread.
			GameThread_UpdateEngineMIParameter(Instance, *ParameterValue);

#if WITH_EDITOR
			FObjectCacheEventSink::NotifyMaterialChanged_Concurrent(&Instance);
#endif
		}
	}
}

void SetRuntimeVirtualTextureParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, URuntimeVirtualTexture* Value)
{
	LLM_SCOPE(ELLMTag::MaterialInstance);

	if (Value)
	{
		Value->ConditionalPostLoad();
	}

	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	FRuntimeVirtualTextureParameterValue* ParameterValue = GameThread_FindParameterByName(EngineProps.RuntimeVirtualTextureParameterValues, ParameterInfo);

	bool bForceUpdate = false;
	if (!ParameterValue)
	{
		// If there's no element for the named parameter in array yet, add one.
		ParameterValue = new(EngineProps.RuntimeVirtualTextureParameterValues) FRuntimeVirtualTextureParameterValue;
		ParameterValue->ParameterInfo = ParameterInfo;
		ParameterValue->ExpressionGUID.Invalidate();
		bForceUpdate = true;
	}

	// Don't enqueue an update if it isn't needed
	if (bForceUpdate || ParameterValue->ParameterValue != Value)
	{
		// set as an ensure, because it is somehow possible to accidentally pass non-textures into here via blueprints...
		if (Value && ensureMsgf(Value->IsA(URuntimeVirtualTexture::StaticClass()), TEXT("Expecting a URuntimeVirtualTexture! Value='%s' class='%s'"), *Value->GetName(), *Value->GetClass()->GetName()))
		{
			ParameterValue->ParameterValue = Value;
			Value->AddToCluster(&Instance, true);
			// Update the material instance data in the rendering thread.
			GameThread_UpdateEngineMIParameter(Instance, *ParameterValue);

#if WITH_EDITOR
			FObjectCacheEventSink::NotifyMaterialChanged_Concurrent(&Instance);
#endif
		}
	}
}

void SetMaterialCacheFieldParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UMaterialCacheField* Value)
{
	LLM_SCOPE(ELLMTag::MaterialInstance);

	if (Value)
	{
		Value->ConditionalPostLoad();
	}

	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	FMaterialCacheFieldParameterValue* ParameterValue = GameThread_FindParameterByName(EngineProps.MaterialCacheFieldParameterValues, ParameterInfo);

	bool bForceUpdate = false;
	if (!ParameterValue)
	{
		// If there's no element for the named parameter in array yet, add one.
		ParameterValue = new(EngineProps.MaterialCacheFieldParameterValues) FMaterialCacheFieldParameterValue;
		ParameterValue->ParameterInfo = ParameterInfo;
		ParameterValue->ExpressionGUID.Invalidate();
		bForceUpdate = true;
	}

	// Don't enqueue an update if it isn't needed
	if (bForceUpdate || ParameterValue->ParameterValue != Value)
	{
		ParameterValue->ParameterValue = Value;

		// Update the material instance data in the rendering thread.
		GameThread_UpdateEngineMIParameter(Instance, *ParameterValue);

#if WITH_EDITOR
		FObjectCacheEventSink::NotifyMaterialChanged_Concurrent(&Instance);
#endif
	}
}

void SetSparseVolumeTextureParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, USparseVolumeTexture* Value)
{
	LLM_SCOPE(ELLMTag::MaterialInstance);

	if (Value)
	{
		Value->ConditionalPostLoad();
	}

	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	FSparseVolumeTextureParameterValue* ParameterValue = GameThread_FindParameterByName(EngineProps.SparseVolumeTextureParameterValues, ParameterInfo);

	bool bForceUpdate = false;
	if (!ParameterValue)
	{
		// If there's no element for the named parameter in array yet, add one.
		ParameterValue = new(EngineProps.SparseVolumeTextureParameterValues) FSparseVolumeTextureParameterValue;
		ParameterValue->ParameterInfo = ParameterInfo;
		ParameterValue->ExpressionGUID.Invalidate();
		bForceUpdate = true;
	}

	// Don't enqueue an update if it isn't needed
	if (bForceUpdate || ParameterValue->ParameterValue != Value)
	{
		// set as an ensure, because it is somehow possible to accidentally pass non-textures into here via blueprints...
		if (Value && ensureMsgf(Value->IsA(USparseVolumeTexture::StaticClass()), TEXT("Expecting a USparseVolumeTexture! Value='%s' class='%s'"), *Value->GetName(), *Value->GetClass()->GetName()))
		{
			ParameterValue->ParameterValue = Value;
			// Update the material instance data in the rendering thread.
			GameThread_UpdateEngineMIParameter(Instance, *ParameterValue);

#if WITH_EDITOR
			FObjectCacheEventSink::NotifyMaterialChanged_Concurrent(&Instance);
#endif
		}
	}
}

void SetFontParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UFont* FontValue, int32 FontPage)
{
	LLM_SCOPE(ELLMTag::MaterialInstance);

	if (FontValue)
	{
		FontValue->ConditionalPostLoad();
	}

	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	FFontParameterValue* ParameterValue = GameThread_FindParameterByName(EngineProps.FontParameterValues, ParameterInfo);

	bool bForceUpdate = false;
	if (!ParameterValue)
	{
		// If there's no element for the named parameter in array yet, add one.
		ParameterValue = new(EngineProps.FontParameterValues) FFontParameterValue;
		ParameterValue->ParameterInfo = ParameterInfo;
		ParameterValue->ExpressionGUID.Invalidate();
		bForceUpdate = true;
	}

	// Don't enqueue an update if it isn't needed
	if (bForceUpdate ||
		ParameterValue->FontValue != FontValue ||
		ParameterValue->FontPage != FontPage)
	{
		ParameterValue->FontValue = FontValue;
		ParameterValue->FontPage = FontPage;
		if (FontValue)
		{
			FontValue->AddToCluster(&Instance, true);
		}
		// Update the material instance data in the rendering thread.
		const bool bSingleRedundant = Instance.IsEligibleForRenderProxyElision() && IsSingleFontOverrideRedundant(Instance.Parent, *ParameterValue);
		GameThread_UpdateEngineMIParameter(Instance, *ParameterValue, bSingleRedundant);
	}
}

void SetToonProfileParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UToonProfile* Value)
{
	LLM_SCOPE(ELLMTag::MaterialInstance);

	if (Value)
	{
		Value->ConditionalPostLoad();
	}

	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	FToonProfileParameterValue* ParameterValue = GameThread_FindParameterByName(EngineProps.ToonProfileParameterValues, ParameterInfo);

	bool bForceUpdate = false;
	if (!ParameterValue)
	{
		ParameterValue = new(EngineProps.ToonProfileParameterValues) FToonProfileParameterValue;
		ParameterValue->ParameterInfo = ParameterInfo;
		ParameterValue->ExpressionGUID.Invalidate();
		bForceUpdate = true;
	}

	if (bForceUpdate || ParameterValue->ParameterValue != Value)
	{
		ParameterValue->ParameterValue = Value;
		if (Value)
		{
			Value->AddToCluster(&Instance, true);
		}
		if (FMaterialInstanceRenderProxy* RenderProxy = Instance.PrepareRenderProxyForParameterUpdate(false))
		{
			const UE::Materials::FMaterialProfileRef ProfileRef{ ToonProfile::GetMaterialProfileType(), Value };
			ENQUEUE_RENDER_COMMAND(SetMIToonProfileParameterValue)(
				[RenderProxy, ParameterInfo, ProfileRef](FRHICommandListImmediate& RHICmdList)
				{
					RenderProxy->RenderThread_UpdateParameter(ParameterInfo, ProfileRef);
					RenderProxy->CacheUniformExpressions(RHICmdList, false);
				});
		}

#if WITH_EDITOR
		FObjectCacheEventSink::NotifyMaterialChanged_Concurrent(&Instance);
#endif
	}
}

// ---------------------------------------------------------------------------
// IMaterialHost section 2a & editor layer-index implementations
// ---------------------------------------------------------------------------

void PopulateEngineParametersForProxyImpl(const UMaterialInstance& Instance, FMaterialInstanceParameterSet& OutParameterSet)
{
	const FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();

	// Font parameters go into TextureParameters
	if (!EngineProps.FontParameterValues.IsEmpty())
	{
		OutParameterSet.TextureParameters.Reserve(OutParameterSet.TextureParameters.Num() + EngineProps.FontParameterValues.Num());
		for (const FFontParameterValue& Parameter : EngineProps.FontParameterValues)
		{
			auto& ParamRef = OutParameterSet.TextureParameters.AddDefaulted_GetRef();
			ParamRef.Info = Parameter.ParameterInfo;
			ParamRef.Value = FFontParameterValue::GetValue(Parameter);
		}
	}

	OutParameterSet.TextureCollectionParameters.Reserve(EngineProps.TextureCollectionParameterValues.Num());
	for (const FTextureCollectionParameterValue& Parameter : EngineProps.TextureCollectionParameterValues)
	{
		auto& ParamRef = OutParameterSet.TextureCollectionParameters.AddDefaulted_GetRef();
		ParamRef.Info = Parameter.ParameterInfo;
		ParamRef.Value = FTextureCollectionParameterValue::GetValue(Parameter);
	}

	OutParameterSet.ParameterCollectionParameters.Reserve(EngineProps.ParameterCollectionParameterValues.Num());
	for (const FParameterCollectionParameterValue& Parameter : EngineProps.ParameterCollectionParameterValues)
	{
		auto& ParamRef = OutParameterSet.ParameterCollectionParameters.AddDefaulted_GetRef();
		ParamRef.Info = Parameter.ParameterInfo;
		ParamRef.Value = FParameterCollectionParameterValue::GetValue(Parameter);
	}

	// RuntimeVirtualTexture parameters
	OutParameterSet.RuntimeVirtualTextureParameters.Reserve(EngineProps.RuntimeVirtualTextureParameterValues.Num());
	for (const FRuntimeVirtualTextureParameterValue& Parameter : EngineProps.RuntimeVirtualTextureParameterValues)
	{
		auto& ParamRef = OutParameterSet.RuntimeVirtualTextureParameters.AddDefaulted_GetRef();
		ParamRef.Info = Parameter.ParameterInfo;
		ParamRef.Value = FRuntimeVirtualTextureParameterValue::GetValue(Parameter);
	}

	// SparseVolumeTexture parameters
	OutParameterSet.SparseVolumeTextureParameters.Reserve(EngineProps.SparseVolumeTextureParameterValues.Num());
	for (const FSparseVolumeTextureParameterValue& Parameter : EngineProps.SparseVolumeTextureParameterValues)
	{
		auto& ParamRef = OutParameterSet.SparseVolumeTextureParameters.AddDefaulted_GetRef();
		ParamRef.Info = Parameter.ParameterInfo;
		ParamRef.Value = FSparseVolumeTextureParameterValue::GetValue(Parameter);
	}

	// ToonProfile parameters
	const UE::Materials::FMaterialProfileType* ToonType = ToonProfile::GetMaterialProfileType();
	OutParameterSet.ToonProfileParameters.Reserve(EngineProps.ToonProfileParameterValues.Num());
	for (const FToonProfileParameterValue& Parameter : EngineProps.ToonProfileParameterValues)
	{
		auto& ParamRef = OutParameterSet.ToonProfileParameters.AddDefaulted_GetRef();
		ParamRef.Info = Parameter.ParameterInfo;
		ParamRef.Value = { ToonType, FToonProfileParameterValue::GetValue(Parameter) };
	}

	// Material cache field parameters
	OutParameterSet.MaterialCacheFieldParameters.Reserve(EngineProps.MaterialCacheFieldParameterValues.Num());
	for (const FMaterialCacheFieldParameterValue& Parameter : EngineProps.MaterialCacheFieldParameterValues)
	{
		auto& ParamRef = OutParameterSet.MaterialCacheFieldParameters.AddDefaulted_GetRef();
		ParamRef.Info = Parameter.ParameterInfo;
		ParamRef.Value = FMaterialCacheFieldParameterValue::GetValue(Parameter);
	}
}

bool HasAnyEngineParameterOverrideImpl(const UMaterialInstance& Instance)
{
	const FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	return
		!EngineProps.RuntimeVirtualTextureParameterValues.IsEmpty()
		|| !EngineProps.SparseVolumeTextureParameterValues.IsEmpty()
		|| !EngineProps.TextureCollectionParameterValues.IsEmpty()
		|| !EngineProps.FontParameterValues.IsEmpty()
		|| !EngineProps.ParameterCollectionParameterValues.IsEmpty()
		|| !EngineProps.ToonProfileParameterValues.IsEmpty()
		|| !EngineProps.MaterialCacheFieldParameterValues.IsEmpty();
}

bool AreEngineParameterOverridesValueRedundantImpl(const UMaterialInstance& Instance, bool& bInOutHasAnyOverride)
{
	const FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	if (EngineProps.TextureCollectionParameterValues.Num() > 0
		|| EngineProps.ParameterCollectionParameterValues.Num() > 0
		|| EngineProps.RuntimeVirtualTextureParameterValues.Num() > 0
		|| EngineProps.SparseVolumeTextureParameterValues.Num() > 0
		|| EngineProps.ToonProfileParameterValues.Num() > 0
		|| EngineProps.MaterialCacheFieldParameterValues.Num() > 0)
	{
		return false;
	}

	for (const FFontParameterValue& Param : EngineProps.FontParameterValues)
	{
		if (Param.ParameterInfo.Association != EMaterialParameterAssociation::GlobalParameter)
		{
			return false;
		}
		bInOutHasAnyOverride = true;
		UFont* ParentFont = nullptr;
		int32 ParentPage = 0;
		if (!Instance.Parent->GetPartial<FMaterialInterfaceEngineData>().GetFontParameterValue(Param.ParameterInfo, ParentFont, ParentPage)
			|| ParentFont != Param.FontValue
			|| ParentPage != Param.FontPage)
		{
			return false;
		}
	}

	return true;
}

void ClearEngineParameterValuesImpl(UMaterialInstance& Instance, EMaterialInstanceClearParameterFlag Flags)
{
	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	if (EnumHasAnyFlags(Flags, EMaterialInstanceClearParameterFlag::Numeric))
	{
		EngineProps.ParameterCollectionParameterValues.Empty();
		EngineProps.ToonProfileParameterValues.Empty();
		EngineProps.MaterialCacheFieldParameterValues.Empty();
	}

	if (EnumHasAnyFlags(Flags, EMaterialInstanceClearParameterFlag::Texture))
	{
		EngineProps.TextureCollectionParameterValues.Empty();
		EngineProps.RuntimeVirtualTextureParameterValues.Empty();
		EngineProps.SparseVolumeTextureParameterValues.Empty();
		EngineProps.FontParameterValues.Empty();
	}
}

bool AreEngineParameterOverridesEquivalentImpl(const UMaterialInstance& A, const UMaterialInstance& B)
{
	const FMaterialInstanceEngineProperties& PropsA = A.GetPartial<FMaterialInstanceEngineProperties>();
	const FMaterialInstanceEngineProperties& PropsB = B.GetPartial<FMaterialInstanceEngineProperties>();

	if (PropsA.PhysMaterial != PropsB.PhysMaterial)
	{
		return false;
	}
	if (!CompareValueArraysByExpressionGUID(PropsA.RuntimeVirtualTextureParameterValues, PropsB.RuntimeVirtualTextureParameterValues))
	{
		return false;
	}
	if (!CompareValueArraysByExpressionGUID(PropsA.SparseVolumeTextureParameterValues, PropsB.SparseVolumeTextureParameterValues))
	{
		return false;
	}
	if (!CompareValueArraysByExpressionGUID(PropsA.ToonProfileParameterValues, PropsB.ToonProfileParameterValues))
	{
		return false;
	}
	if (!CompareValueArraysByExpressionGUID(PropsA.MaterialCacheFieldParameterValues, PropsB.MaterialCacheFieldParameterValues))
	{
		return false;
	}
	if (!CompareValueArraysByExpressionGUID(PropsA.FontParameterValues, PropsB.FontParameterValues))
	{
		return false;
	}
	if (!CompareValueArraysByExpressionGUID(PropsA.ParameterCollectionParameterValues, PropsB.ParameterCollectionParameterValues))
	{
		return false;
	}
	return true;
}

bool GetEngineParameterOverrideValueImpl(const UMaterialInstance& Instance, EMaterialParameterType Type, const FMemoryImageMaterialParameterInfo& ParameterInfo, FMaterialParameterMetadata& OutResult)
{
	const FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	switch (Type)
	{
	case EMaterialParameterType::TextureCollection: return GameThread_GetParameterValue(EngineProps.TextureCollectionParameterValues, ParameterInfo, OutResult);
	case EMaterialParameterType::ParameterCollection: return GameThread_GetParameterValue(EngineProps.ParameterCollectionParameterValues, ParameterInfo, OutResult);
	case EMaterialParameterType::RuntimeVirtualTexture: return GameThread_GetParameterValue(EngineProps.RuntimeVirtualTextureParameterValues, ParameterInfo, OutResult);
	case EMaterialParameterType::SparseVolumeTexture: return GameThread_GetParameterValue(EngineProps.SparseVolumeTextureParameterValues, ParameterInfo, OutResult);
	case EMaterialParameterType::Font: return GameThread_GetParameterValue(EngineProps.FontParameterValues, ParameterInfo, OutResult);
	case EMaterialParameterType::ToonProfile: return GameThread_GetParameterValue(EngineProps.ToonProfileParameterValues, ParameterInfo, OutResult);
	case EMaterialParameterType::MaterialCacheField: return GameThread_GetParameterValue(EngineProps.MaterialCacheFieldParameterValues, ParameterInfo, OutResult);
	default: checkNoEntry(); return false;
	}
}

void ApplyEngineParameterOverridesImpl(
	const UMaterialInstance& Instance,
	EMaterialParameterType Type,
	TArrayView<const int32> LayerIndexRemap,
	bool bSetOverride,
	TSet<FMaterialParameterInfo, DefaultKeyFuncs<FMaterialParameterInfo>, TInlineSetAllocator<32>>& OverridenParameters,
	TMap<FMaterialParameterInfo, FMaterialParameterMetadata>& OutParameters)
{
	const FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	switch (Type)
	{
	case EMaterialParameterType::TextureCollection: GameThread_ApplyParameterOverrides(EngineProps.TextureCollectionParameterValues, LayerIndexRemap, bSetOverride, OverridenParameters, OutParameters); break;
	case EMaterialParameterType::RuntimeVirtualTexture: GameThread_ApplyParameterOverrides(EngineProps.RuntimeVirtualTextureParameterValues, LayerIndexRemap, bSetOverride, OverridenParameters, OutParameters); break;
	case EMaterialParameterType::SparseVolumeTexture: GameThread_ApplyParameterOverrides(EngineProps.SparseVolumeTextureParameterValues, LayerIndexRemap, bSetOverride, OverridenParameters, OutParameters); break;
	case EMaterialParameterType::Font: GameThread_ApplyParameterOverrides(EngineProps.FontParameterValues, LayerIndexRemap, bSetOverride, OverridenParameters, OutParameters); break;
	case EMaterialParameterType::ParameterCollection: GameThread_ApplyParameterOverrides(EngineProps.ParameterCollectionParameterValues, LayerIndexRemap, bSetOverride, OverridenParameters, OutParameters); break;
	case EMaterialParameterType::ToonProfile: GameThread_ApplyParameterOverrides(EngineProps.ToonProfileParameterValues, LayerIndexRemap, bSetOverride, OverridenParameters, OutParameters); break;
	case EMaterialParameterType::MaterialCacheField: GameThread_ApplyParameterOverrides(EngineProps.MaterialCacheFieldParameterValues, LayerIndexRemap, bSetOverride, OverridenParameters, OutParameters); break;
	default: checkNoEntry(); break;
	}
}

void ReserveEngineParameterValuesImpl(UMaterialInstance& Instance, EMaterialParameterType Type, int32 Capacity)
{
	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	switch (Type)
	{
	case EMaterialParameterType::TextureCollection: EngineProps.TextureCollectionParameterValues.Reserve(Capacity); break;
	case EMaterialParameterType::ParameterCollection: EngineProps.ParameterCollectionParameterValues.Reserve(Capacity); break;
	case EMaterialParameterType::Font: EngineProps.FontParameterValues.Reserve(Capacity); break;
	case EMaterialParameterType::RuntimeVirtualTexture: EngineProps.RuntimeVirtualTextureParameterValues.Reserve(Capacity); break;
	case EMaterialParameterType::SparseVolumeTexture: EngineProps.SparseVolumeTextureParameterValues.Reserve(Capacity); break;
	case EMaterialParameterType::ToonProfile: EngineProps.ToonProfileParameterValues.Reserve(Capacity); break;
	case EMaterialParameterType::MaterialCacheField: EngineProps.MaterialCacheFieldParameterValues.Reserve(Capacity); break;
	default: checkNoEntry(); break;
	}
}

void AddEngineParameterValueImpl(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, const FMaterialParameterMetadata& Meta, EMaterialSetParameterValueFlags /*Flags*/)
{
	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	const FMaterialParameterValue& Value = Meta.Value;
	switch (Value.Type)
	{
	case EMaterialParameterType::TextureCollection: EngineProps.TextureCollectionParameterValues.Emplace(ParameterInfo, Value.TextureCollection); break;
	case EMaterialParameterType::ParameterCollection: EngineProps.ParameterCollectionParameterValues.Emplace(ParameterInfo, Value.ParameterCollection); break;
	case EMaterialParameterType::Font: EngineProps.FontParameterValues.Emplace(ParameterInfo, Value.Font.Value, Value.Font.Page); break;
	case EMaterialParameterType::RuntimeVirtualTexture: EngineProps.RuntimeVirtualTextureParameterValues.Emplace(ParameterInfo, Value.RuntimeVirtualTexture); break;
	case EMaterialParameterType::SparseVolumeTexture: EngineProps.SparseVolumeTextureParameterValues.Emplace(ParameterInfo, Value.SparseVolumeTexture); break;
	case EMaterialParameterType::ToonProfile: EngineProps.ToonProfileParameterValues.Emplace(ParameterInfo, Value.ToonProfile); break;
	case EMaterialParameterType::MaterialCacheField: EngineProps.MaterialCacheFieldParameterValues.Emplace(ParameterInfo, Value.MaterialCacheField); break;
	default: checkNoEntry(); break;
	}
}

void SetEngineParameterValueImpl(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, const FMaterialParameterMetadata& Meta, EMaterialSetParameterValueFlags /*Flags*/)
{
	const FMaterialParameterValue& Value = Meta.Value;
	switch (Value.Type)
	{
	case EMaterialParameterType::TextureCollection: SetTextureCollectionParameterValueOnInstance(Instance, ParameterInfo, Value.TextureCollection); break;
	case EMaterialParameterType::Font: SetFontParameterValueOnInstance(Instance, ParameterInfo, Value.Font.Value, Value.Font.Page); break;
	case EMaterialParameterType::RuntimeVirtualTexture: SetRuntimeVirtualTextureParameterValueOnInstance(Instance, ParameterInfo, Value.RuntimeVirtualTexture); break;
	case EMaterialParameterType::SparseVolumeTexture: SetSparseVolumeTextureParameterValueOnInstance(Instance, ParameterInfo, Value.SparseVolumeTexture); break;
	case EMaterialParameterType::ToonProfile: SetToonProfileParameterValueOnInstance(Instance, ParameterInfo, Value.ToonProfile); break;
	case EMaterialParameterType::MaterialCacheField: SetMaterialCacheFieldParameterValueOnInstance(Instance, ParameterInfo, Value.MaterialCacheField); break;
	case EMaterialParameterType::ParameterCollection: SetParameterCollectionParameterValueOnInstance(Instance, ParameterInfo, Value.ParameterCollection); break;
	default: checkNoEntry(); break;
	}
}

void PostLoadEngineParameterValuesImpl(UMaterialInstance& Instance)
{
	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();

	// We have to make sure the resources are created for all used texture collections.
	for (int32 ValueIndex = 0; ValueIndex < EngineProps.TextureCollectionParameterValues.Num(); ValueIndex++)
	{
		UTextureCollection* TextureCollection = EngineProps.TextureCollectionParameterValues[ValueIndex].ParameterValue;
		if (TextureCollection)
		{
			TextureCollection->ConditionalPostLoad();
		}
	}

	// We have to make sure the resources are created for all used parameter collections.
	for (int32 ValueIndex = 0; ValueIndex < EngineProps.ParameterCollectionParameterValues.Num(); ValueIndex++)
	{
		UMaterialParameterCollection* Collection = EngineProps.ParameterCollectionParameterValues[ValueIndex].ParameterValue;
		if (Collection)
		{
			Collection->ConditionalPostLoad();
		}
	}

	// do the same for runtime virtual textures
	for (int32 ValueIndex = 0; ValueIndex < EngineProps.RuntimeVirtualTextureParameterValues.Num(); ValueIndex++)
	{
		URuntimeVirtualTexture* Value = EngineProps.RuntimeVirtualTextureParameterValues[ValueIndex].ParameterValue;
		if (Value)
		{
			Value->ConditionalPostLoad();
		}
	}

	// do the same for sparse volume textures
	for (int32 ValueIndex = 0; ValueIndex < EngineProps.SparseVolumeTextureParameterValues.Num(); ValueIndex++)
	{
		USparseVolumeTexture* Value = EngineProps.SparseVolumeTextureParameterValues[ValueIndex].ParameterValue;
		if (Value)
		{
			Value->ConditionalPostLoad();
		}
	}

	// Do the same for material cache fields
	for (int32 ValueIndex = 0; ValueIndex < EngineProps.MaterialCacheFieldParameterValues.Num(); ValueIndex++)
	{
		UMaterialCacheField* Value = EngineProps.MaterialCacheFieldParameterValues[ValueIndex].ParameterValue;
		if (Value)
		{
			Value->ConditionalPostLoad();
		}
	}

	// Do the same for toon profiles
	for (int32 ValueIndex = 0; ValueIndex < EngineProps.ToonProfileParameterValues.Num(); ValueIndex++)
	{
		UToonProfile* Value = EngineProps.ToonProfileParameterValues[ValueIndex].ParameterValue;
		if (Value)
		{
			Value->ConditionalPostLoad();
		}
	}

	// do the same for font textures
	for (int32 ValueIndex = 0; ValueIndex < EngineProps.FontParameterValues.Num(); ValueIndex++)
	{
		UFont* Font = EngineProps.FontParameterValues[ValueIndex].FontValue;
		if (Font)
		{
			Font->ConditionalPostLoad();
		}
	}
}

void PropagateInstanceToonProfilesImpl(UMaterialInstance& Instance)
{
	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	EngineProps.MaterialInstanceToonProfiles.Empty();
	if (Instance.Parent)
	{
		// For toon profiles, we need to cache the overridden profiles on the instance proxy, or the parent profiles if not overriden.
		const FMaterialInterfaceEngineData& ParentEngineData = Instance.Parent->GetPartial<FMaterialInterfaceEngineData>();
		const uint32 NumProfileParameters = ParentEngineData.NumToonProfile_Internal();
		EngineProps.MaterialInstanceToonProfiles.Reserve(NumProfileParameters);
		for (uint32 Index = 0; Index < NumProfileParameters; ++Index)
		{
			const FDefaultToonProfileEntry* ParentEntry = ParentEngineData.GetToonProfileEntry_Internal(Index);
			if (ParentEntry)
			{
				FDefaultToonProfileEntry& NewEntry = EngineProps.MaterialInstanceToonProfiles.AddDefaulted_GetRef();

				UToonProfile* OverrideProfile = nullptr;
				if (Instance.GetPartial<FMaterialInterfaceEngineData>().GetToonProfileParameterValue(FHashedMaterialParameterInfo(ParentEntry->ParameterName), OverrideProfile)
					&& OverrideProfile != nullptr)
				{
					NewEntry.ToonProfile = OverrideProfile;
					NewEntry.ParameterName = ParentEntry->ParameterName;
				}
				else
				{
					NewEntry = *ParentEntry;
				}
			}
		}
	}
}

void AddEngineParameterResourceSizeImpl(const UMaterialInstance& Instance, FResourceSizeEx& CumulativeResourceSize)
{
	const FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(EngineProps.RuntimeVirtualTextureParameterValues.Num() * sizeof(THashedMaterialParameterMap<const URuntimeVirtualTexture*>::TNamedParameter));
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(EngineProps.SparseVolumeTextureParameterValues.Num() * sizeof(THashedMaterialParameterMap<const USparseVolumeTexture*>::TNamedParameter));
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(EngineProps.ToonProfileParameterValues.Num() * sizeof(THashedMaterialParameterMap<const UToonProfile*>::TNamedParameter));
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(EngineProps.MaterialCacheFieldParameterValues.Num() * sizeof(THashedMaterialParameterMap<const UMaterialCacheField*>::TNamedParameter));
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(EngineProps.FontParameterValues.Num() * sizeof(THashedMaterialParameterMap<const UTexture*>::TNamedParameter));
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(EngineProps.ParameterCollectionParameterValues.Num() * sizeof(THashedMaterialParameterMap<const UMaterialParameterCollection*>::TNamedParameter));

	// Record space for hash tables as well..
	if (EngineProps.RuntimeVirtualTextureParameterValues.Num()) CumulativeResourceSize.AddDedicatedSystemMemoryBytes(FDefaultSparseSetAllocator::GetNumberOfHashBuckets(EngineProps.RuntimeVirtualTextureParameterValues.Num()) * sizeof(uint16));
	if (EngineProps.SparseVolumeTextureParameterValues.Num()) CumulativeResourceSize.AddDedicatedSystemMemoryBytes(FDefaultSparseSetAllocator::GetNumberOfHashBuckets(EngineProps.SparseVolumeTextureParameterValues.Num()) * sizeof(uint16));
	if (EngineProps.ToonProfileParameterValues.Num()) CumulativeResourceSize.AddDedicatedSystemMemoryBytes(FDefaultSparseSetAllocator::GetNumberOfHashBuckets(EngineProps.ToonProfileParameterValues.Num()) * sizeof(uint16));
	if (EngineProps.MaterialCacheFieldParameterValues.Num()) CumulativeResourceSize.AddDedicatedSystemMemoryBytes(FDefaultSparseSetAllocator::GetNumberOfHashBuckets(EngineProps.MaterialCacheFieldParameterValues.Num()) * sizeof(uint16));
	if (EngineProps.FontParameterValues.Num()) CumulativeResourceSize.AddDedicatedSystemMemoryBytes(FDefaultSparseSetAllocator::GetNumberOfHashBuckets(EngineProps.FontParameterValues.Num()) * sizeof(uint16));
	if (EngineProps.ParameterCollectionParameterValues.Num()) CumulativeResourceSize.AddDedicatedSystemMemoryBytes(FDefaultSparseSetAllocator::GetNumberOfHashBuckets(EngineProps.ParameterCollectionParameterValues.Num()) * sizeof(uint16));
}

template <typename ParameterType>
static void MergeEngineParameterOverrides(TArray<ParameterType>& ParameterValues, const TArray<ParameterType>& SourceParameterValues, TMap<FName, int32>& ExistingIndexByName)
{
	if (SourceParameterValues.IsEmpty())
	{
		return;
	}

	ExistingIndexByName.Reset();
	ExistingIndexByName.Reserve(ParameterValues.Num() + SourceParameterValues.Num());
	for (int32 Index = 0; Index < ParameterValues.Num(); ++Index)
	{
		const FName ExistingName = ParameterValues[Index].ParameterInfo.Name;
		if (!ExistingIndexByName.Contains(ExistingName))
		{
			ExistingIndexByName.Add(ExistingName, Index);
		}
	}

	for (const ParameterType& SourceParameter : SourceParameterValues)
	{
		const FName SourceName = SourceParameter.ParameterInfo.Name;

		if (const int32* ExistingIndex = ExistingIndexByName.Find(SourceName))
		{
			ParameterValues[*ExistingIndex].ParameterValue = SourceParameter.ParameterValue;
		}
		else
		{
			ExistingIndexByName.Add(SourceName, ParameterValues.Num());
			ParameterValues.Add(SourceParameter);
		}
	}
}

void CopyEngineUniformParametersImpl(UMaterialInstance& Dst, const UMaterialInstance& Source)
{
	FMaterialInstanceEngineProperties& DstProps = Dst.GetPartial<FMaterialInstanceEngineProperties>();
	const FMaterialInstanceEngineProperties& SrcProps = Source.GetPartial<FMaterialInstanceEngineProperties>();
	TMap<FName, int32> ExistingIndexByName;
	MergeEngineParameterOverrides(DstProps.RuntimeVirtualTextureParameterValues, SrcProps.RuntimeVirtualTextureParameterValues, ExistingIndexByName);
	MergeEngineParameterOverrides(DstProps.SparseVolumeTextureParameterValues, SrcProps.SparseVolumeTextureParameterValues, ExistingIndexByName);
	MergeEngineParameterOverrides(DstProps.ToonProfileParameterValues, SrcProps.ToonProfileParameterValues, ExistingIndexByName);
	MergeEngineParameterOverrides(DstProps.MaterialCacheFieldParameterValues, SrcProps.MaterialCacheFieldParameterValues, ExistingIndexByName);
	MergeEngineParameterOverrides(DstProps.ParameterCollectionParameterValues, SrcProps.ParameterCollectionParameterValues, ExistingIndexByName);
}

void CheckEngineUniformParametersEmptyImpl(const UMaterialInstance& Instance)
{
#if DO_GUARD_SLOW
	const FMaterialInstanceEngineProperties& Props = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	checkSlow(Props.RuntimeVirtualTextureParameterValues.Num() == 0);
	checkSlow(Props.SparseVolumeTextureParameterValues.Num() == 0);
	checkSlow(Props.ToonProfileParameterValues.Num() == 0);
	checkSlow(Props.MaterialCacheFieldParameterValues.Num() == 0);
	checkSlow(Props.ParameterCollectionParameterValues.Num() == 0);
#endif
}

#if WITH_EDITOR
template <typename ParameterType>
static void SwapEngineLayerParameterIndicesArray(TArray<ParameterType>& Parameters, int32 OriginalIndex, int32 NewIndex)
{
	check(OriginalIndex > 0);
	check(NewIndex > 0);

	for (ParameterType& Parameter : Parameters)
	{
		if (Parameter.ParameterInfo.Association == LayerParameter)
		{
			if (Parameter.ParameterInfo.Index == OriginalIndex) Parameter.ParameterInfo.Index = NewIndex;
			else if (Parameter.ParameterInfo.Index == NewIndex) Parameter.ParameterInfo.Index = OriginalIndex;
		}
		else if (Parameter.ParameterInfo.Association == BlendParameter)
		{
			if (Parameter.ParameterInfo.Index == OriginalIndex - 1) Parameter.ParameterInfo.Index = NewIndex - 1;
			else if (Parameter.ParameterInfo.Index == NewIndex - 1) Parameter.ParameterInfo.Index = OriginalIndex - 1;
		}
	}
}

template <typename ParameterType>
static void RemoveEngineLayerParameterIndicesArray(TArray<ParameterType>& Parameters, int32 RemoveIndex)
{
	int32 ParameterIndex = 0;
	while (ParameterIndex < Parameters.Num())
	{
		ParameterType& Parameter = Parameters[ParameterIndex];
		bool bRemovedParameter = false;
		if (Parameter.ParameterInfo.Association == LayerParameter)
		{
			const int32 Index = Parameter.ParameterInfo.Index;
			if (Index == RemoveIndex)
			{
				bRemovedParameter = true;
			}
			else if (Index > RemoveIndex)
			{
				Parameter.ParameterInfo.Index--;
			}
		}
		else if (Parameter.ParameterInfo.Association == BlendParameter)
		{
			const int32 Index = Parameter.ParameterInfo.Index + 1;
			if (Index == RemoveIndex)
			{
				bRemovedParameter = true;
			}
			else if (Index > RemoveIndex)
			{
				Parameter.ParameterInfo.Index--;
			}
		}
		if (bRemovedParameter)
		{
			Parameters.RemoveAt(ParameterIndex);
		}
		else
		{
			++ParameterIndex;
		}
	}
}

template <typename ParameterType>
static void RemapEngineLayerParameterIndicesArray(TArray<ParameterType>& Parameters, TArrayView<const int32> RemapLayerIndices)
{
	int32 ParameterIndex = 0;
	while (ParameterIndex < Parameters.Num())
	{
		ParameterType& Parameter = Parameters[ParameterIndex];
		bool bRemovedParameter = false;
		if (Parameter.ParameterInfo.Association == LayerParameter)
		{
			const int32 NewIndex = RemapLayerIndices.IsValidIndex(Parameter.ParameterInfo.Index) ? RemapLayerIndices[Parameter.ParameterInfo.Index] : INDEX_NONE;
			if (NewIndex != INDEX_NONE)
			{
				Parameter.ParameterInfo.Index = NewIndex;
			}
			else
			{
				bRemovedParameter = true;
			}
		}
		else if (Parameter.ParameterInfo.Association == BlendParameter)
		{
			const int32 NewIndex = RemapLayerIndices.IsValidIndex(Parameter.ParameterInfo.Index + 1) ? RemapLayerIndices[Parameter.ParameterInfo.Index + 1] : INDEX_NONE;
			if (NewIndex != INDEX_NONE)
			{
				Parameter.ParameterInfo.Index = NewIndex - 1;
			}
			else
			{
				bRemovedParameter = true;
			}
		}
		if (bRemovedParameter)
		{
			Parameters.RemoveAt(ParameterIndex);
		}
		else
		{
			++ParameterIndex;
		}
	}
}

void SwapEngineLayerParameterIndicesImpl(UMaterialInstance& Instance, int32 OriginalIndex, int32 NewIndex)
{
	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	SwapEngineLayerParameterIndicesArray(EngineProps.TextureCollectionParameterValues, OriginalIndex, NewIndex);
	SwapEngineLayerParameterIndicesArray(EngineProps.ParameterCollectionParameterValues, OriginalIndex, NewIndex);
	SwapEngineLayerParameterIndicesArray(EngineProps.RuntimeVirtualTextureParameterValues, OriginalIndex, NewIndex);
	SwapEngineLayerParameterIndicesArray(EngineProps.SparseVolumeTextureParameterValues, OriginalIndex, NewIndex);
	SwapEngineLayerParameterIndicesArray(EngineProps.ToonProfileParameterValues, OriginalIndex, NewIndex);
	SwapEngineLayerParameterIndicesArray(EngineProps.MaterialCacheFieldParameterValues, OriginalIndex, NewIndex);
	SwapEngineLayerParameterIndicesArray(EngineProps.FontParameterValues, OriginalIndex, NewIndex);
}

void RemoveEngineLayerParameterIndexImpl(UMaterialInstance& Instance, int32 Index)
{
	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	RemoveEngineLayerParameterIndicesArray(EngineProps.TextureCollectionParameterValues, Index);
	RemoveEngineLayerParameterIndicesArray(EngineProps.ParameterCollectionParameterValues, Index);
	RemoveEngineLayerParameterIndicesArray(EngineProps.RuntimeVirtualTextureParameterValues, Index);
	RemoveEngineLayerParameterIndicesArray(EngineProps.SparseVolumeTextureParameterValues, Index);
	RemoveEngineLayerParameterIndicesArray(EngineProps.ToonProfileParameterValues, Index);
	RemoveEngineLayerParameterIndicesArray(EngineProps.MaterialCacheFieldParameterValues, Index);
	RemoveEngineLayerParameterIndicesArray(EngineProps.FontParameterValues, Index);
}

void RemapEngineLayerParameterIndicesImpl(UMaterialInstance& Instance, TArrayView<const int32> InRemapLayerIndices)
{
	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	RemapEngineLayerParameterIndicesArray(EngineProps.TextureCollectionParameterValues, InRemapLayerIndices);
	RemapEngineLayerParameterIndicesArray(EngineProps.ParameterCollectionParameterValues, InRemapLayerIndices);
	RemapEngineLayerParameterIndicesArray(EngineProps.RuntimeVirtualTextureParameterValues, InRemapLayerIndices);
	RemapEngineLayerParameterIndicesArray(EngineProps.SparseVolumeTextureParameterValues, InRemapLayerIndices);
	RemapEngineLayerParameterIndicesArray(EngineProps.ToonProfileParameterValues, InRemapLayerIndices);
	RemapEngineLayerParameterIndicesArray(EngineProps.MaterialCacheFieldParameterValues, InRemapLayerIndices);
	RemapEngineLayerParameterIndicesArray(EngineProps.FontParameterValues, InRemapLayerIndices);
}

void FixupLegacyFontParameterNamesImpl(UMaterialInstance& Instance)
{
	FMaterialInstanceEngineProperties& EngineProps = Instance.GetPartial<FMaterialInstanceEngineProperties>();
	for (FFontParameterValue& Parameter : EngineProps.FontParameterValues)
	{
		Parameter.ParameterInfo.Name = Parameter.ParameterName_DEPRECATED;
	}
}
#endif // WITH_EDITOR

} // namespace UE::Materials::Private

void FMaterialInterfaceEngineData::BeginDestroy()
{
#if WITH_EDITOR
	FObjectCacheEventSink::NotifyMaterialDestroyed_Concurrent(&GetOwner());
#endif
}

bool FMaterialInstanceEngineExtension::AreRenderRelevantExtensionOverridesRedundant(const UMaterialInterface& Parent) const
{
	const FMaterialInterfaceEngineData& EngineData = GetOwner().GetPartial<FMaterialInterfaceEngineData>();
	const FMaterialInterfaceEngineData& ParentEngineData = Parent.GetPartial<FMaterialInterfaceEngineData>();

	if (EngineData.GetSubsurfaceProfile_Internal() != ParentEngineData.GetSubsurfaceProfile_Internal())
	{
		return false;
	}
	// GetSpecularProfile_Internal only reports the root material's profiles; the instance override lives in GetSpecularProfileOverride_Internal, which is what the proxy reads.
	if (Substrate::IsSubstrateEnabled() && EngineData.NumSpecularProfile_Internal() > 0 && EngineData.GetSpecularProfileOverride_Internal() != ParentEngineData.GetSpecularProfileOverride_Internal())
	{
		return false;
	}
	if (Substrate::IsSubstrateEnabled())
	{
		const uint32 NumToonProfiles = EngineData.NumToonProfile_Internal();
		if (NumToonProfiles > 0)
		{
			if (NumToonProfiles == ParentEngineData.NumToonProfile_Internal())
			{
				for (uint32 i = 0; i < NumToonProfiles; ++i)
				{
					if (EngineData.GetToonProfileEntry_Internal(i)->ToonProfile != ParentEngineData.GetToonProfileEntry_Internal(i)->ToonProfile)
					{
						return false;
					}
				}
			}
			else
			{
				return false;
			}
		}
	}

	return true;
}

bool FMaterialInstanceEngineExtension::AreNonRenderExtensionOverridesRedundant(const UMaterialInterface& Parent) const
{
	const FMaterialInterfaceEngineData& EngineData = GetOwner().GetPartial<FMaterialInterfaceEngineData>();
	const FMaterialInterfaceEngineData& ParentEngineData = Parent.GetPartial<FMaterialInterfaceEngineData>();

	// Physical materials never reach the renderer; they only matter to the descriptor and cook consumers of IsRedundant().
	if (EngineData.GetPhysicalMaterial() != ParentEngineData.GetPhysicalMaterial())
	{
		return false;
	}
	for (int32 i = 0; i < EPhysicalMaterialMaskColor::MAX; ++i)
	{
		if (EngineData.GetPhysicalMaterialFromMap(i) != ParentEngineData.GetPhysicalMaterialFromMap(i))
		{
			return false;
		}
	}

	return true;
}

namespace UE::Materials::Private
{
/** Sends the profiles of the Engine data of Material to Proxy on the render thread. */
static void SyncEngineRenderProxyProfiles(UMaterialInterface& Material, FMaterialRenderProxy& Proxy)
{
	const FMaterialShadingModelField MaterialShadingModels = Material.GetShadingModels();
	const FMaterialInterfaceEngineData& EngineData = Material.GetPartial<FMaterialInterfaceEngineData>();

	// For better performance we only update SubsurfaceProfileRT if the feature is used and substrate is not enabled
	// When Substrate is enabled, this is ONLY used as an override for Subsurface Profile on material instance (override all Subsurface Profiles at once for now)
	if (UseSubsurfaceProfile(MaterialShadingModels) && !Substrate::IsSubstrateEnabled())
	{
		USubsurfaceProfile* LocalSubsurfaceProfile = EngineData.GetSubsurfaceProfile_Internal();

		FSubsurfaceProfileStruct Settings;
		if (LocalSubsurfaceProfile)
		{
			Settings = LocalSubsurfaceProfile->Settings;
		}

		FMaterialRenderProxy* InProxy = &Proxy;
		const UE::Materials::FMaterialProfileType* SubsurfaceType = SubsurfaceProfile::GetMaterialProfileType();
		ENQUEUE_RENDER_COMMAND(UpdateMaterialRenderProxySubsurface)(
		[Settings, LocalSubsurfaceProfile, SubsurfaceType, InProxy](FRHICommandListImmediate& RHICmdList)
		{
			if (LocalSubsurfaceProfile)
			{
				const uint32 AllocationId = GSubsurfaceProfileTextureObject.AddOrUpdateProfile(Settings, LocalSubsurfaceProfile);
				check(AllocationId >= 0 && AllocationId < MAX_SUBSURFACE_PROFILE_COUNT);
			}
			InProxy->SetSubsurfaceProfileRT({ SubsurfaceType, LocalSubsurfaceProfile });
		});
	}

	UMaterial* BaseMaterial = Material.GetMaterial();
	if (BaseMaterial && BaseMaterial->IsPostProcessMaterial())
	{
		struct FEntry
		{
			UNeuralProfile* Profile = nullptr;
			FNeuralProfileStruct Setting;
			FGuid Guid;
		};

		UNeuralProfile* LocalNeuralProfile = EngineData.GetNeuralProfile_Internal();

		if (LocalNeuralProfile)
		{
			FEntry Entry;
			Entry.Profile = LocalNeuralProfile;
			Entry.Setting = LocalNeuralProfile->Settings;
			Entry.Guid = LocalNeuralProfile->Guid;

			FMaterialRenderProxy* InProxy = &Proxy;
			const UE::Materials::FMaterialProfileRef NeuralRef{ NeuralProfile::GetMaterialProfileType(), LocalNeuralProfile };
			ENQUEUE_RENDER_COMMAND(UpdateMaterialRenderProxyNNEModelData)(
				[NeuralRef, InProxy, Entry, BaseMaterial](FRHICommandListImmediate& RHICmdList)
				{
					const uint32 AllocationId = NeuralProfile::AddOrUpdateProfile(Entry.Profile, Entry.Guid, Entry.Setting);
					check(AllocationId >= 0 && AllocationId < MAX_NEURAL_PROFILE_COUNT);

					BaseMaterial->NeuralProfileId = AllocationId;
					InProxy->SetNeuralProfileRT(NeuralRef);
				});
		}
	}

	if (Substrate::IsSubstrateEnabled())
	{
		FMaterialRenderProxy* InProxy = &Proxy;

		// Specular profiles
		{
			struct FEntry
			{
				USpecularProfile* Profile = nullptr;
				FSpecularProfileStruct Settings;
				const FTextureReference* Texture = nullptr;
				FGuid Guid;
			};
			TArray<FEntry> Entries;
			for (int32 It = 0, Count = EngineData.NumSpecularProfile_Internal(); It < Count; ++It)
			{
				FEntry& Entry = Entries.AddDefaulted_GetRef();
				Entry.Profile = EngineData.GetSpecularProfile_Internal(It);
				if (Entry.Profile)
				{
					Entry.Settings = Entry.Profile->Settings;
					Entry.Guid = Entry.Profile->Guid;
					if (!Entry.Settings.IsProcedural())
					{
						Entry.Texture = &Entry.Profile->Settings.Texture->TextureReference;
					}
				}
			}

			USpecularProfile* SpecularProfileOverride = EngineData.GetSpecularProfileOverride_Internal();
			if (Entries.Num() > 0 || SpecularProfileOverride)
			{
				const UE::Materials::FMaterialProfileType* SpecularType = SpecularProfile::GetMaterialProfileType();
				ENQUEUE_RENDER_COMMAND(UpdateMaterialRenderProxySpecular)(
				[InProxy, Entries, SpecularProfileOverride, SpecularType](FRHICommandListImmediate& RHICmdList)
				{
					InProxy->ClearSpecularProfileRT();
					for (const FEntry& Entry : Entries)
					{
						// The parameter name exists only once the profile is registered, so resolve it here on the render thread.
						FName ParameterName;
						if (Entry.Profile)
						{
							const uint32 AllocationId = SpecularProfile::AddOrUpdateProfile(Entry.Profile, Entry.Guid, Entry.Settings, Entry.Texture);
							check(AllocationId >= 0 && AllocationId < MAX_SPECULAR_PROFILE_COUNT);
							ParameterName = SpecularProfile::GetSpecularProfileParameterName(Entry.Profile);
						}
						InProxy->AddSpecularProfileRT({ SpecularType, Entry.Profile }, ParameterName);
					}

					if (SpecularProfileOverride)
					{
						const FTextureReference* SPOverrideTexture = nullptr;
						if (!SpecularProfileOverride->Settings.IsProcedural() && SpecularProfileOverride->Settings.Texture)
						{
							SPOverrideTexture = &SpecularProfileOverride->Settings.Texture->TextureReference;
						}

						SpecularProfile::AddOrUpdateProfile(SpecularProfileOverride, SpecularProfileOverride->Guid, SpecularProfileOverride->Settings, SPOverrideTexture);
					}

					InProxy->SetSpecularProfileOverrideRT({ SpecularType, SpecularProfileOverride });
				});
			}
		}

		// Subsurface profiles
		{
			struct FEntry
			{
				USubsurfaceProfile* Profile = nullptr;
				FSubsurfaceProfileStruct Settings;
				FName ParameterName;
			};
			TArray<FEntry> Entries;
			for (int32 It = 0, Count = EngineData.NumSubsurfaceProfileRoot_Internal(); It < Count; ++It)
			{
				FEntry& Entry = Entries.AddDefaulted_GetRef();
				Entry.Profile = EngineData.GetSubsurfaceProfileRoot_Internal(It);
				if (Entry.Profile)
				{
					Entry.Settings = Entry.Profile->Settings;
					Entry.ParameterName = SubsurfaceProfile::CreateSubsurfaceProfileParameterName(Entry.Profile);
				}
			}
			if (Entries.IsEmpty() && EngineData.GetSubsurfaceProfile_Internal() != nullptr)
			{
				FEntry& Entry = Entries.AddDefaulted_GetRef();
				Entry.Profile = EngineData.GetSubsurfaceProfile_Internal();
				if (Entry.Profile)
				{
					Entry.Settings = Entry.Profile->Settings;
					Entry.ParameterName = SubsurfaceProfile::CreateSubsurfaceProfileParameterName(Entry.Profile);
				}
			}

			USubsurfaceProfile* SubsurfaceProfileOverride = EngineData.GetSubsurfaceProfileOverride_Internal();
			FSubsurfaceProfileStruct SubsurfaceProfileOverrideSettings;
			if (SubsurfaceProfileOverride)
			{
				SubsurfaceProfileOverrideSettings = SubsurfaceProfileOverride->Settings;
			}

			const UE::Materials::FMaterialProfileType* SubsurfaceType = SubsurfaceProfile::GetMaterialProfileType();
			ENQUEUE_RENDER_COMMAND(UpdateMaterialRenderProxySubsurfaceProfiles)(
			[InProxy, Entries, SubsurfaceProfileOverride, SubsurfaceProfileOverrideSettings, SubsurfaceType](FRHICommandListImmediate& RHICmdList)
			{
				InProxy->ClearSubsurfaceProfileRT();
				for (const FEntry& Entry : Entries)
				{
					if (Entry.Profile)
					{
						const uint32 AllocationId = GSubsurfaceProfileTextureObject.AddOrUpdateProfile(Entry.Settings, Entry.Profile);
						check(AllocationId >= 0 && AllocationId < MAX_SUBSURFACE_PROFILE_COUNT);
					}
					InProxy->AddSubsurfaceProfileRT({ SubsurfaceType, Entry.Profile }, Entry.ParameterName);
				}

				if (SubsurfaceProfileOverride)
				{
					GSubsurfaceProfileTextureObject.AddOrUpdateProfile(SubsurfaceProfileOverrideSettings, SubsurfaceProfileOverride);
				}

				InProxy->SetSubsurfaceProfileRT({ SubsurfaceType, SubsurfaceProfileOverride });
			});
		}

		// Toon profiles
		{
			struct FEntry
			{
				UToonProfile* Profile = nullptr;
				FToonProfileStruct Settings;
				FName ParameterName;
				FGuid Guid;
			};
			TArray<FEntry> Entries;
			for (int32 It = 0, Count = EngineData.NumToonProfile_Internal(); It < Count; ++It)
			{
				FEntry& Entry = Entries.AddDefaulted_GetRef();
				const FDefaultToonProfileEntry* ToonProfileEntry = EngineData.GetToonProfileEntry_Internal(It);
				if (ToonProfileEntry && ToonProfileEntry->ToonProfile)
				{
					Entry.Profile = ToonProfileEntry->ToonProfile;
					Entry.Settings = ToonProfileEntry->ToonProfile->Settings;
					Entry.Guid = ToonProfileEntry->ToonProfile->Guid;
					Entry.ParameterName = ToonProfileEntry->ParameterName;
				}
			}

			if (Entries.Num() > 0)
			{
				const UE::Materials::FMaterialProfileType* ToonType = ToonProfile::GetMaterialProfileType();
				ENQUEUE_RENDER_COMMAND(UpdateMaterialRenderProxyToon)(
					[InProxy, Entries, ToonType](FRHICommandListImmediate& RHICmdList)
					{
						InProxy->ClearToonProfileRT();
						for (const FEntry& Entry : Entries)
						{
							if (Entry.Profile)
							{
								const uint32 AllocationId = ToonProfile::AddOrUpdateProfile(Entry.Profile, Entry.Guid, Entry.Settings);
								check(AllocationId >= 0 && AllocationId < MAX_TOON_PROFILE_COUNT);
							}
							InProxy->AddToonProfileRT({ ToonType, Entry.Profile }, Entry.ParameterName);
						}
					});
			}
		}
	}
}

#if WITH_EDITOR
/** Recompiles Material for rendering, with everything that renders with it. */
static void RecompileWithDependents(UMaterialInterface& Material)
{
	FMaterialUpdateContext UpdateContext;
	UpdateContext.AddMaterialInterface(&Material);
	Material.ForceRecompileForRendering();
}
#endif
} // namespace UE::Materials::Private

bool FMaterialEngineExtension::HasRenderTraceOutputs() const
{
	return GetOwner().GetPartial<FMaterialEngineData>().GetRenderTracePhysicalMaterialOutputs().Num() > 0;
}

void FMaterialEngineExtension::SyncRenderProxyProfiles(FMaterialRenderProxy& Proxy)
{
	UE::Materials::Private::SyncEngineRenderProxyProfiles(GetOwner(), Proxy);
}

void FMaterialEngineExtension::SerializeLegacyExtensionData(FArchive& Ar)
{
	// Add the unique legacy profile to the Substrate profile list the first time we load an older asset.
	FMaterialInterfaceEngineData& EngineData = GetOwner().GetPartial<FMaterialInterfaceEngineData>();
	if (Ar.IsLoading() && Ar.CustomVer(FFortniteMainBranchObjectVersion::GUID) < FFortniteMainBranchObjectVersion::SubsurfaceProfileGuid
		&& EngineData.SubsurfaceProfiles.IsEmpty() && EngineData.SubsurfaceProfile)
	{
		EngineData.SubsurfaceProfiles.Add(EngineData.SubsurfaceProfile);
	}
}

#if WITH_EDITOR
void FMaterialEngineExtension::OnEditorMaterialChanged()
{
	FObjectCacheEventSink::NotifyMaterialChanged_Concurrent(&GetOwner());
}

void FMaterialEngineExtension::OnEditorReferencedTexturesChanged()
{
	FObjectCacheEventSink::NotifyReferencedTextureChanged_Concurrent(&GetOwner());
}

void FMaterialEngineExtension::RecompileWithDependents()
{
	UE::Materials::Private::RecompileWithDependents(GetOwner());
}
#endif

void FMaterialInstanceEngineExtension::SyncRenderProxyProfiles(FMaterialRenderProxy& Proxy)
{
	UE::Materials::Private::SyncEngineRenderProxyProfiles(GetOwner(), Proxy);
}

void FMaterialInstanceEngineExtension::SerializeLegacyExtensionData(FArchive& Ar)
{
#if WITH_EDITOR
	if (Ar.IsLoading() && Ar.CustomVer(FFortniteMainBranchObjectVersion::GUID) < FFortniteMainBranchObjectVersion::AddPhysMatOverrideFlag)
	{
		// Set flag on materials which had Phys Mat already overriden
		GetOwner().bOverridePhysMaterial = bool(GetOwner().GetPartial<FMaterialInstanceEngineProperties>().PhysMaterial);
	}
#endif
}

#if WITH_EDITOR
void FMaterialInstanceEngineExtension::OnEditorMaterialChanged()
{
	FObjectCacheEventSink::NotifyMaterialChanged_Concurrent(&GetOwner());
}

void FMaterialInstanceEngineExtension::OnEditorReferencedTexturesChanged()
{
	FObjectCacheEventSink::NotifyReferencedTextureChanged_Concurrent(&GetOwner());
}

void FMaterialInstanceEngineExtension::RecompileWithDependents()
{
	UE::Materials::Private::RecompileWithDependents(GetOwner());
}
#endif
