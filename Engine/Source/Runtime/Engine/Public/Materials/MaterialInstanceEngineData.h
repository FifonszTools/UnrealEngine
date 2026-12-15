// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Engine/EngineTypes.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInterfaceEngineData.h"
#include "Materials/MaterialInterfaceExtension.h"
#include "Materials/MaterialParameters.h"
#include "Misc/Guid.h"

#include "MaterialInstanceEngineData.generated.h"

#define UE_API ENGINE_API

class UFont;
class UMaterialCacheField;
class UMaterialParameterCollection;
class UPhysicalMaterial;
class UPhysicalMaterialMask;
class URuntimeVirtualTexture;
class USparseVolumeTexture;
class USpecularProfile;
class USubsurfaceProfile;
class UTexture;
class UTextureCollection;
class UToonProfile;

/** Editable texture collection parameter. */
USTRUCT(BlueprintType)
struct FTextureCollectionParameterValue
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = TextureCollectionParameterValue)
	FMaterialParameterInfo ParameterInfo;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = TextureCollectionParameterValue)
	TObjectPtr<UTextureCollection> ParameterValue;

	UPROPERTY()
	FGuid ExpressionGUID;

	explicit FTextureCollectionParameterValue(const FMaterialParameterInfo& InParameterInfo = FMaterialParameterInfo(), UTextureCollection* InValue = nullptr)
		: ParameterInfo(InParameterInfo)
		, ParameterValue(InValue)
	{
	}

	bool IsOverride() const { return true; }

	bool IsValid() const { return GetValue(*this) != nullptr; }

	bool operator==(const FTextureCollectionParameterValue& Other) const
	{
		return
			ParameterInfo == Other.ParameterInfo &&
			ParameterValue == Other.ParameterValue &&
			ExpressionGUID == Other.ExpressionGUID;
	}

	bool operator!=(const FTextureCollectionParameterValue& Other) const
	{
		return !((*this) == Other);
	}

	typedef const UTextureCollection* ValueType;
	static ValueType GetValue(const FTextureCollectionParameterValue& Parameter) { return Parameter.ParameterValue; }

	void GetValue(FMaterialParameterMetadata& OutResult) const
	{
		OutResult.Value = ParameterValue;
#if WITH_EDITORONLY_DATA
		OutResult.ExpressionGuid = ExpressionGUID;
#endif
	}
};

/** Editable parameter collection parameter. */
USTRUCT(BlueprintType)
struct FParameterCollectionParameterValue
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = ParameterCollectionParameterValue)
	FMaterialParameterInfo ParameterInfo;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = ParameterCollectionParameterValue)
	TObjectPtr<UMaterialParameterCollection> ParameterValue;

	UPROPERTY()
	FGuid ExpressionGUID;

	explicit FParameterCollectionParameterValue(const FMaterialParameterInfo& InParameterInfo = FMaterialParameterInfo(), UMaterialParameterCollection* InValue = nullptr)
		: ParameterInfo(InParameterInfo)
		, ParameterValue(InValue)
	{
	}

	bool IsOverride() const { return true; }

	bool IsValid() const { return GetValue(*this) != nullptr; }

	bool operator==(const FParameterCollectionParameterValue& Other) const
	{
		return
			ParameterInfo == Other.ParameterInfo &&
			ParameterValue == Other.ParameterValue &&
			ExpressionGUID == Other.ExpressionGUID;
	}

	bool operator!=(const FParameterCollectionParameterValue& Other) const
	{
		return !((*this) == Other);
	}

	typedef const UMaterialParameterCollection* ValueType;
	static ValueType GetValue(const FParameterCollectionParameterValue& Parameter) { return Parameter.ParameterValue; }

	void GetValue(FMaterialParameterMetadata& OutResult) const
	{
		OutResult.Value = ParameterValue;
#if WITH_EDITORONLY_DATA
		OutResult.ExpressionGuid = ExpressionGUID;
#endif
	}
};

/** Editable runtime virtual texture parameter. */
USTRUCT(BlueprintType)
struct FRuntimeVirtualTextureParameterValue
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RuntimeVirtualTextureParameterValue)
	FMaterialParameterInfo ParameterInfo;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RuntimeVirtualTextureParameterValue)
	TObjectPtr<class URuntimeVirtualTexture> ParameterValue;

	UPROPERTY()
	FGuid ExpressionGUID;

	explicit FRuntimeVirtualTextureParameterValue(const FMaterialParameterInfo& InParameterInfo = FMaterialParameterInfo(), class URuntimeVirtualTexture* InValue = nullptr)
		: ParameterInfo(InParameterInfo)
		, ParameterValue(InValue)
	{
	}

	bool IsOverride() const { return true; }

	bool IsValid() const { return GetValue(*this) != nullptr; }

	bool operator==(const FRuntimeVirtualTextureParameterValue& Other) const
	{
		return
			ParameterInfo == Other.ParameterInfo &&
			ParameterValue == Other.ParameterValue &&
			ExpressionGUID == Other.ExpressionGUID;
	}

	bool operator!=(const FRuntimeVirtualTextureParameterValue& Other) const
	{
		return !((*this) == Other);
	}

	typedef const URuntimeVirtualTexture* ValueType;
	static ValueType GetValue(const FRuntimeVirtualTextureParameterValue& Parameter) { return Parameter.ParameterValue; }

	void GetValue(FMaterialParameterMetadata& OutResult) const
	{
		OutResult.Value = ParameterValue;
#if WITH_EDITORONLY_DATA
		OutResult.ExpressionGuid = ExpressionGUID;
#endif
	}
};

USTRUCT()
struct FMaterialCacheFieldParameterValue
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY()
	FMaterialParameterInfo ParameterInfo;

	UPROPERTY()
	TObjectPtr<class UMaterialCacheField> ParameterValue;

	UPROPERTY()
	FGuid ExpressionGUID;

	explicit FMaterialCacheFieldParameterValue(const FMaterialParameterInfo& InParameterInfo = FMaterialParameterInfo(), class UMaterialCacheField* InValue = nullptr)
		: ParameterInfo(InParameterInfo)
		, ParameterValue(InValue)
	{
	}

	bool IsOverride() const { return true; }

	bool IsValid() const { return GetValue(*this) != nullptr; }

	bool operator==(const FMaterialCacheFieldParameterValue& Other) const
	{
		return
			ParameterInfo == Other.ParameterInfo &&
			ParameterValue == Other.ParameterValue &&
			ExpressionGUID == Other.ExpressionGUID;
	}

	bool operator!=(const FMaterialCacheFieldParameterValue& Other) const
	{
		return !((*this) == Other);
	}

	typedef const UMaterialCacheField* ValueType;
	static ValueType GetValue(const FMaterialCacheFieldParameterValue& Parameter) { return Parameter.ParameterValue; }

	void GetValue(FMaterialParameterMetadata& OutResult) const
	{
		OutResult.Value = ParameterValue;
#if WITH_EDITORONLY_DATA
		OutResult.ExpressionGuid = ExpressionGUID;
#endif
	}
};

/** Editable sparse volume texture parameter. */
USTRUCT(BlueprintType)
struct FSparseVolumeTextureParameterValue
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RuntimeVirtualTextureParameterValue)
	FMaterialParameterInfo ParameterInfo;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RuntimeVirtualTextureParameterValue)
	TObjectPtr<class USparseVolumeTexture> ParameterValue;

	UPROPERTY()
	FGuid ExpressionGUID;

	explicit FSparseVolumeTextureParameterValue(const FMaterialParameterInfo& InParameterInfo = FMaterialParameterInfo(), class USparseVolumeTexture* InValue = nullptr)
		: ParameterInfo(InParameterInfo)
		, ParameterValue(InValue)
	{
	}

	bool IsOverride() const { return true; }

	bool IsValid() const { return GetValue(*this) != nullptr; }

	bool operator==(const FSparseVolumeTextureParameterValue& Other) const
	{
		return
			ParameterInfo == Other.ParameterInfo &&
			ParameterValue == Other.ParameterValue &&
			ExpressionGUID == Other.ExpressionGUID;
	}

	bool operator!=(const FSparseVolumeTextureParameterValue& Other) const
	{
		return !((*this) == Other);
	}

	typedef const USparseVolumeTexture* ValueType;
	static ValueType GetValue(const FSparseVolumeTextureParameterValue& Parameter) { return Parameter.ParameterValue; }

	void GetValue(FMaterialParameterMetadata& OutResult) const
	{
		OutResult.Value = ParameterValue;
#if WITH_EDITORONLY_DATA
		OutResult.ExpressionGuid = ExpressionGUID;
#endif
	}
};

/** Editable font parameter. */
USTRUCT(BlueprintType)
struct FFontParameterValue
{
	GENERATED_USTRUCT_BODY()

#if WITH_EDITORONLY_DATA
	UPROPERTY()
	FName ParameterName_DEPRECATED;
#endif

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = FontParameterValue)
	FMaterialParameterInfo ParameterInfo;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = FontParameterValue)
	TObjectPtr<class UFont> FontValue;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = FontParameterValue)
	int32 FontPage;

	UPROPERTY()
	FGuid ExpressionGUID;

	explicit FFontParameterValue(const FMaterialParameterInfo& InParameterInfo = FMaterialParameterInfo(), class UFont* InFont = nullptr, int32 InPage = 0)
		: ParameterInfo(InParameterInfo)
		, FontValue(InFont)
		, FontPage(InPage)
	{
	}

	bool IsOverride() const { return true; }

	bool IsValid() const { return GetValue(*this) != nullptr; }

	bool operator==(const FFontParameterValue& Other) const
	{
		return
			ParameterInfo == Other.ParameterInfo &&
			FontValue == Other.FontValue &&
			FontPage == Other.FontPage &&
			ExpressionGUID == Other.ExpressionGUID;
	}

	bool operator!=(const FFontParameterValue& Other) const
	{
		return !((*this) == Other);
	}

	typedef const UTexture* ValueType;
	static UE_API ValueType GetValue(const FFontParameterValue& Parameter);

	void GetValue(FMaterialParameterMetadata& OutResult) const
	{
		OutResult.Value = FMaterialParameterValue(FontValue, FontPage);
#if WITH_EDITORONLY_DATA
		OutResult.ExpressionGuid = ExpressionGUID;
#endif
	}
};

/** Editable Toon profile parameter. */
USTRUCT(BlueprintType)
struct FToonProfileParameterValue
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = ToonProfileParameterValue)
	FMaterialParameterInfo ParameterInfo;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = ToonProfileParameterValue)
	TObjectPtr<class UToonProfile> ParameterValue;

	UPROPERTY()
	FGuid ExpressionGUID;

	explicit FToonProfileParameterValue(const FMaterialParameterInfo& InParameterInfo = FMaterialParameterInfo(), class UToonProfile* InValue = nullptr)
		: ParameterInfo(InParameterInfo)
		, ParameterValue(InValue)
	{
	}

	bool IsOverride() const { return true; }

	bool IsValid() const { return GetValue(*this) != nullptr; }

	bool operator==(const FToonProfileParameterValue& Other) const
	{
		return
			ParameterInfo == Other.ParameterInfo &&
			ParameterValue == Other.ParameterValue &&
			ExpressionGUID == Other.ExpressionGUID;
	}

	bool operator!=(const FToonProfileParameterValue& Other) const
	{
		return !((*this) == Other);
	}

	typedef const UToonProfile* ValueType;
	static ValueType GetValue(const FToonProfileParameterValue& Parameter) { return Parameter.ParameterValue; }

	void GetValue(FMaterialParameterMetadata& OutResult) const
	{
		OutResult.Value = ParameterValue;
#if WITH_EDITORONLY_DATA
		OutResult.ExpressionGuid = ExpressionGUID;
#endif
	}
};

/**
 * Standalone Engine-layer property partial for UMaterialInstance (physical materials, profile overrides,
 * and Engine-typed parameter value arrays).
 * Separate from FMaterialInstanceEngineData because overriding partials cannot declare UPROPERTYs.
 */
UPARTIAL(UMaterialInstance)
struct FMaterialInstanceEngineProperties
{
	GENERATED_BODY()

	FMaterialInstanceEngineProperties()
		: PhysMaterial(nullptr)
	{
		for (TObjectPtr<UPhysicalMaterial>& PhysMat : PhysicalMaterialMap)
		{
			PhysMat = nullptr;
		}
	}

	/** Physical material to use for this graphics material. Used for sounds, effects etc. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = MaterialInstance)
	TObjectPtr<class UPhysicalMaterial> PhysMaterial;

	/** Physical material map used with physical material mask, when it exists. */
	UPROPERTY(EditAnywhere, Category = PhysicalMaterialMask)
	TObjectPtr<class UPhysicalMaterial> PhysicalMaterialMap[EPhysicalMaterialMaskColor::MAX];

	/** Defines SpecularProfile override used by this instance. If not set, it uses the parent ones. */
	UPROPERTY()
	TObjectPtr<class USpecularProfile> SpecularProfileOverride;

	/** Defines ToonProfile override used by this instance. If not set, it uses the parent ones. */
	UPROPERTY()
	TObjectPtr<class UToonProfile> ToonProfileOverride_DEPRECATED;

	/** Texture Collection parameters. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = MaterialInstance, meta = (EditFixedOrder, TitleProperty = "Name"))
	TArray<struct FTextureCollectionParameterValue> TextureCollectionParameterValues;

	/** Parameter Collection parameters. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = MaterialInstance, meta = (EditFixedOrder, TitleProperty = "Name"))
	TArray<struct FParameterCollectionParameterValue> ParameterCollectionParameterValues;

	/** RuntimeVirtualTexture parameters. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = MaterialInstance, meta = (EditFixedOrder, TitleProperty = "Name"))
	TArray<struct FRuntimeVirtualTextureParameterValue> RuntimeVirtualTextureParameterValues;

	/** Sparse Volume Texture parameters. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = MaterialInstance, meta = (EditFixedOrder, TitleProperty = "Name"))
	TArray<struct FSparseVolumeTextureParameterValue> SparseVolumeTextureParameterValues;

	/** Font parameters. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = MaterialInstance, meta = (EditFixedOrder, TitleProperty = "Name"))
	TArray<struct FFontParameterValue> FontParameterValues;

	/** Toon Profile parameters. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = MaterialInstance, meta = (EditFixedOrder, TitleProperty = "Name"))
	TArray<struct FToonProfileParameterValue> ToonProfileParameterValues;

	/** Material cache field parameters. Assigned by the system that owns the geometry, not authored. */
	UPROPERTY(meta = (EditFixedOrder))
	TArray<struct FMaterialCacheFieldParameterValue> MaterialCacheFieldParameterValues;

	/**
	 * Stores the toon profiles from the parents, with overrides applied from this material instance.
	 */
	TArray<FDefaultToonProfileEntry> MaterialInstanceToonProfiles;
};

/**
 * Engine-layer overriding partial for UMaterialInstance: physical material and profile accessors.
 */
UPARTIAL(UMaterialInstance)
struct FMaterialInstanceEngineData : public FMaterialInterfaceEngineData
{
	GENERATED_BODY()

	UE_API FMaterialInstanceEngineData();
	UE_API virtual ~FMaterialInstanceEngineData() override;

	UE_API virtual UPhysicalMaterial* GetPhysicalMaterial() const override;
	UE_API virtual UPhysicalMaterialMask* GetPhysicalMaterialMask() const override;
	UE_API virtual UPhysicalMaterial* GetPhysicalMaterialFromMap(int32 Index) const override;

	UE_API virtual USubsurfaceProfile* GetSubsurfaceProfile_Internal() const override;
	UE_API virtual USubsurfaceProfile* GetSubsurfaceProfileRoot_Internal() const override;
	UE_API virtual uint32 NumSubsurfaceProfileRoot_Internal() const override;
	UE_API virtual USubsurfaceProfile* GetSubsurfaceProfileRoot_Internal(uint32 Index) const override;
	UE_API virtual USubsurfaceProfile* GetSubsurfaceProfileOverride_Internal() const override;
	UE_API virtual uint32 NumSpecularProfile_Internal() const override;
	UE_API virtual USpecularProfile* GetSpecularProfile_Internal(uint32 Index) const override;
	UE_API virtual USpecularProfile* GetSpecularProfileOverride_Internal() const override;

	UE_API virtual uint32 NumToonProfile_Internal() const override;
	UE_API virtual UToonProfile* GetToonProfile_Internal(uint32 Index) const override;
	UE_API virtual const FDefaultToonProfileEntry* GetToonProfileEntry_Internal(uint32 Index) const override;
	UE_DEPRECATED_OVERRIDE(5.8, "Deprecated, using toon profile parameters instead of a single override on instance.")
	UE_API virtual UToonProfile* GetToonProfileOverride_Internal() const override;
};

/** The work RenderAssets asks of the Engine data of a material instance: override redundancy, render proxy profiles, legacy fixups and editor notifications. */
UPARTIAL(UMaterialInstance)
struct FMaterialInstanceEngineExtension : public FMaterialInterfaceExtension
{
	GENERATED_BODY()

	virtual bool AreRenderRelevantExtensionOverridesRedundant(const UMaterialInterface& Parent) const override;
	virtual bool AreNonRenderExtensionOverridesRedundant(const UMaterialInterface& Parent) const override;
	virtual void SyncRenderProxyProfiles(FMaterialRenderProxy& Proxy) override;
	virtual void SerializeLegacyExtensionData(FArchive& Ar) override;
#if WITH_EDITOR
	virtual void OnEditorMaterialChanged() override;
	virtual void OnEditorReferencedTexturesChanged() override;
	virtual void RecompileWithDependents() override;
#endif
};

#undef UE_API
