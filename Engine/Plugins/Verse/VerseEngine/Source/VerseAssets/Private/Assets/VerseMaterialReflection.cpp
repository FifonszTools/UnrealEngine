// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Assets/VerseMaterialReflection.h"

#include "AssetRegistry/AssetData.h"
#include "Assets/AssetTypes.h"
#include "Assets/VersePropertyReflectionCache.h"
#include "Colors/VerseColor.h"
#include "Engine/EngineTypes.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "HAL/IConsoleManager.h"
#include "MaterialCachedData.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialLayersFunctions.h"
#include "Materials/MaterialParameterCollection.h"
#include "Misc/AssetRegistryInterface.h"
#include "Misc/Crc.h"
#include "Misc/Paths.h"
#include "PropertyInterface/VerseReplicatedPropertyBundle.h"
#include "Templates/Function.h"
#include "Templates/TypeHash.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "uLang/SourceProject/UploadedAtFNVersion.h"
#include "ULangUEUtils.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "VerseAssetsConfig.h"
#include "VerseAssetReflection.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseInteropTypes.h"

#include "VerseAssetReflectionInteropData.h"

#if WITH_EDITOR
#include "Materials/MaterialEditorOnlyData.h"
#endif

namespace verse
{

namespace MaterialReflection
{
	int32 GEnableVerseClassEditorReflection = 1;
	FAutoConsoleVariableRef CVarEnableVerseClassEditorReflection(
		TEXT("Valkyrie.Materials.EnableVerseClassEditorReflection"),
		GEnableVerseClassEditorReflection,
		TEXT("When enabled we will use the VCE data for reflection rather than auto reflecting parameters\n")
		TEXT("0 - Disabled\n")
		TEXT("1 - Enabled (Must pass CanHackPublicAccess check)\n")
		TEXT("2 - Enabled Always")
	);

	bool bEnableVerseParameterizedMaterialsAssetReflection = true;
	FAutoConsoleVariableRef CVarEnableVerseParameterizedMaterialsAssetReflection(
		TEXT("Valkyrie.EnableVerseParameterizedMaterialsAssetReflection"),
		bEnableVerseParameterizedMaterialsAssetReflection,
		TEXT("Reflect parameterized materials in asset digest (true/false)")
	);

	bool bEnableVerseDecalMaterialAssetReflection = false;
	FAutoConsoleVariableRef CVarEnableVerseDecalMaterialAssetReflection(
		TEXT("Valkyrie.EnableVerseDecalMaterialAssetReflection"),
		bEnableVerseDecalMaterialAssetReflection,
		TEXT("Reflect parameterized decals from material assets in asset digest (true/false)")
	);

	/**
	* Material-only opt-ins for the two features that otherwise depend on shared, all-asset-type console
	* variables (Valkyrie.EnableParentChildAssetMapping and Valkyrie.EnableGetterSetterPropertyReflection).
	* Each is OR'd with its shared counterpart, turning on the relevant feature if either is set.
	*/
	bool bEnableMaterialParentChildAssetMapping = true;
	FAutoConsoleVariableRef CVarEnableMaterialParentChildAssetMapping(
		TEXT("Valkyrie.Materials.EnableParentChildAssetMapping"),
		bEnableMaterialParentChildAssetMapping,
		TEXT("Reflect a material instance as a child of its parent material's Verse class, for materials only.\n")
		TEXT("Still requires the parent to be resolvable: see Valkyrie.EnableVerseRelativeAssetRemapping.")
	);

	bool bEnableMaterialGetterSetterPropertyReflection = false;
	FAutoConsoleVariableRef CVarEnableMaterialGetterSetterPropertyReflection(
		TEXT("Valkyrie.Materials.EnableGetterSetterPropertyReflection"),
		bEnableMaterialGetterSetterPropertyReflection,
		TEXT("Reflect material parameters as getter/setter accessor pairs rather than plain replicated vars,\n")
		TEXT("for materials only.")
	);

	bool bEnablePropertyBundles = false;
	FAutoConsoleVariableRef CVarEnablePropertyBundles(
		TEXT("Valkyrie.Materials.EnablePropertyBundles"),
		bEnablePropertyBundles,
		TEXT("Enables property bundles for materials)")
	);

	bool bPreserveColorAlpha = true;
	FAutoConsoleVariableRef CVarPreserveColorAlpha(
		TEXT("Verse.Material.PreserveColorAlpha"),
		bPreserveColorAlpha,
		TEXT("When a Verse color, which has no alpha, is written to a material vector parameter, keep the parameter's current alpha instead of 1.\n")
		TEXT("Only applies to colors declared by content uploaded at 44.00 or later (materials, and decals reflected from them). 0 always writes alpha 1.\n")
		TEXT("Material instances whose colors equal their parent's then write no override and share the parent's render proxy.\n")
		TEXT("Set it before the materials are created: instances that already wrote their colors keep them.")
	);

	/**
	 * Marks a reflected color, declared by content uploaded at 44.00 or later, through its property's RepNotify function rather than
	 * through a member on verse::material, which would cost every instance.  Getter/setter storage vars and decal colors name a
	 * generated OnRep ending with this suffix; plain material vars name OnRep_GroupedVerseAssetPropertyPreserveColorAlpha.
	 */
	static const TCHAR* PreserveColorAlphaRepNotifySuffix = TEXT("__PreserveColorAlpha");

#if WITH_VERSE_COMPILER
	bool EnableVerseClassEditorReflection(const Verse::AssetReflection::FRootModule* RootModule)
	{
		return GEnableVerseClassEditorReflection == 2 || (GEnableVerseClassEditorReflection == 1 && RootModule && RootModule->CanHackPublicAccess());
	}

	bool bUseMaterialReflectionCache = true;
	FAutoConsoleVariableRef CVarUseMaterialReflectionCache(
		TEXT("Verse.MaterialReflection.UseReflectionCache"),
		bUseMaterialReflectionCache,
		TEXT("If true, what is reflected from materials is cached in the derived data cache, ")
		TEXT("and an asset with a valid entry is not loaded for asset reflection.")
	);

	static IPropertyReflection::OutputCache::FReflectionCacheController& GetMaterialReflectionCache()
	{
		// Change the GUID when an unchanged material would reflect different properties: which parameters are emitted, their
		// Verse names, types, defaults or getters and setters, the inherited parent type, or the dependencies they add.
		static IPropertyReflection::OutputCache::FReflectionCacheController Controller(
			FGuid(0x4B7D2E91, 0xA6C34F08, 0x93E15B7A, 0x0D2F86C4),
			UMaterialInterface::StaticClass()->GetClassPathName(),
			/*bRecursiveClasses*/ true,
			bUseMaterialReflectionCache,
			TEXT("Material"),
			TEXT("Material"));
		return Controller;
	}

	/**
	* Stand in for a base material parameter that fails to convert, typically due to being null.  When reflected, we want a valid
	* default value, and the engine's built in Black texture is chosen rather than DefaultTexture for size (3.7KB vs 34KB).  Note
	* that null parameter values are rare in practice (testing found 2 out of 400 projects affected), as null parameters fail
	* translation, so the issue can only occur for unreachable parameters (due to switch, or outright not connected to the graph),
	* which people don't tend to deliberately author.
	*/
	static UTexture2D* GetPlaceholderTexture()
	{
		return LoadObject<UTexture2D>(nullptr, TEXT("/Engine/EngineResources/Black.Black"));
	}

	/**
	 * For unsupported texture types (currently anything besides UTexture2D, for example UTexture2DArray), we want to omit the
	 * parameter from Verse entirely.  Declaring it causes SetMaterialParametersFromVerseMaterial to attempt to push the parameter
	 * to the MID, which ends up writing a placeholder black texture.  As support gets added, this function can be updated with
	 * newly supported types and kMaterialReflectionVersion bumped to take that into account.
	 */
	// Folded into the reflection config hash: bump when the generated classes change without a config change, so cached digests are regenerated.
	// 1: unsupported texture types omitted.
	// 2: colors of content uploaded at 44.00 or later keep the material's alpha.
	// 3: a child also omits unsupported texture parameters that the Verse base class at the top of its chain omits.
	// 4: VCE material instances now follow the same logic as auto-reflection, only emitting parameters marked override, and inheriting the rest.
	// 5: accessor-backed parameters emit @editable on their storage var.
	static uint32 kMaterialReflectionVersion = 5;
	 
	static UObject* GetTextureValueIfUnsupported(const FMaterialParameterValue& ParameterValue)
	{
		if (ParameterValue.Type != EMaterialParameterType::Texture)
		{
			return nullptr;
		}

		UObject* Value = ParameterValue.AsTextureObject();
		return (Value && !Value->IsA<UTexture2D>()) ? Value : nullptr;
	}

	/** Where an unsupported texture value was found: the value itself, and the material in the chain holding it. */
	struct FUnsupportedTextureUse
	{
		UObject* Texture = nullptr;
		const UMaterialInterface* Owner = nullptr;
	};

	/** One parameter that survived every cull, with its value already converted. */
	struct FEmittedParameter
	{
		FMaterialParameterInfo Info;
		FMaterialParameterMetadata Metadata;
		/** Type, Name and Value are filled in; the caller owns Category and the flags. */
		FVerseProperty Property;
	};

	struct FGatheredParameters
	{
		/** Survived the culls and will be declared. */
		TArray<FEmittedParameter> Emitted;
		/** Everything walked, before any cull.  Divergence is judged on this set, because the duplicate-name
			check discards all but the first association of a name and the discarded ones still count. */
		TArray<TPair<FMaterialParameterInfo, FMaterialParameterMetadata>> Considered;
		/** Shared property bundle members, keyed by "<field name>:<class path>" so one field collects every member. */
		TMap<FString, FVerseProperty> BundleFields;
		/** Some bundle member used a vector conversion, which the emitted entries can no longer report. */
		bool bBundleUsesColors = false;
	};

	FMaterialInstancedReflection::FMaterialInstancedReflection(const FString& AssetTypeName)
		: IPropertyReflection::InstancedReflection(AssetTypeName)
	{
		bCanReflectWithoutSceneGraph = true;
		bPreloadAsset = true;
	}

    bool FMaterialInstancedReflection::IsReflectionEnabledForAssetClass() const
	{
		return bEnableVerseParameterizedMaterialsAssetReflection || bEnableVerseDecalMaterialAssetReflection;
	}

	uint32 FMaterialInstancedReflection::GetReflectionConfigHash() const
	{
		// Values other than 1 and 2 behave like 0, so they share its entries.
		const uint32 ClassEditorReflection = GEnableVerseClassEditorReflection == 1 || GEnableVerseClassEditorReflection == 2 ? static_cast<uint32>(GEnableVerseClassEditorReflection) : 0u;
		const uint32 MaterialConfigBits =
			(bEnableVerseParameterizedMaterialsAssetReflection	? 1u << 0 : 0u) |
			(bEnableVerseDecalMaterialAssetReflection			? 1u << 1 : 0u) |
			(bEnableMaterialParentChildAssetMapping				? 1u << 2 : 0u) |
			(bEnableMaterialGetterSetterPropertyReflection		? 1u << 3 : 0u) |
			(ClassEditorReflection << 4) |													// tri state, uses two bits
			(bEnablePropertyBundles								? 1u << 6 : 0u);

		// An instance without a parent reflects the default surface material, which engine configuration selects and no package
		// in the cache key names: its path, as a string since an FName hash differs between processes, and its saved content.
		uint32 DefaultSurfaceMaterialHash = 0;
		if (const UMaterial* DefaultSurfaceMaterial = UMaterial::GetDefaultMaterial(MD_Surface))
		{
			DefaultSurfaceMaterialHash = FCrc::StrCrc32(*DefaultSurfaceMaterial->GetPathName());
#if WITH_EDITORONLY_DATA
			FAssetPackageData PackageData;
			const IAssetRegistryInterface* AssetRegistry = IAssetRegistryInterface::GetPtr();
			if (AssetRegistry && AssetRegistry->TryGetAssetPackageData(DefaultSurfaceMaterial->GetPackage()->GetFName(), PackageData) == UE::AssetRegistry::EExists::Exists)
			{
				DefaultSurfaceMaterialHash = HashCombine(DefaultSurfaceMaterialHash, GetTypeHash(PackageData.GetPackageSavedHash()));
			}
#endif
		}

		// Merge the base reflection class config with this one
		uint32 Hash = IPropertyReflection::InstancedReflection::GetReflectionConfigHash();
		Hash = HashCombine(Hash, MaterialConfigBits);
		Hash = HashCombine(Hash, kMaterialReflectionVersion);
		Hash = HashCombine(Hash, DefaultSurfaceMaterialHash);
		return Hash;
	}

	bool FMaterialInstancedReflection::UsesParentChildAssetMapping() const
	{
		return bEnableMaterialParentChildAssetMapping;
	}

	const FString& FMaterialInstancedReflection::GetPropertyAssetClass() const
	{
		static const FString MaterialClass = verse::material::StaticClass()->GetName();
		return MaterialClass;
	}

	void FMaterialInstancedReflection::GetAvailableConversions(TArray<FPropertyConversion>& AvailableConversions) const
	{
		static TArray<FPropertyConversion> Conversions;
		if(Conversions.IsEmpty())
		{
			Conversions.Add({ MaterialParameterTypeToString(EMaterialParameterType::Scalar), "float", "float", "SetFloatProperty"});
			Conversions.Add({ MaterialParameterTypeToString(EMaterialParameterType::Vector), "color", "(/Verse.org/Colors:)color", "SetColorProperty", {"R", "G", "B"}, "float", "0.0"});
			Conversions.Add({ MaterialParameterTypeToString(EMaterialParameterType::Texture), "texture", "(/Verse.org/Assets:)texture", "SetTextureProperty" });
		}
		AvailableConversions.Append(Conversions);
	}

	bool FMaterialInstancedReflection::IsVerseClassFinal() const
	{
		return false;
	}

	/** Loads the asset if it is exactly a MIC (not a subclass), the only kind OptionalParentRemapping gives a parent to. */
	static const UMaterialInstanceConstant* GetMaterialInstanceConstant(const FAssetData& AssetData)
	{
		if (AssetData.AssetClassPath != UMaterialInstanceConstant::StaticClass()->GetClassPathName())
		{
			return nullptr;
		}
		return Cast<UMaterialInstanceConstant>(AssetData.GetAsset());
	}

	/**
	* Whether the instance has a parent with the same layer stack, the precondition for generating it as a child of its parent.
	*
	* An instance whose layer stack differs from its parent's is deliberately reflected as parentless, so it declares its
	* whole parameter list rather than inheriting one.  Layer overrides can introduce new parameters, and the assumption is
	* made that the base material class declares a full parameter set, and child classes can subsequently assume all member
	* parameters should be marked <override>.
	*
	* Compares the resolved function lists rather than merely checking FStaticParameterSet::bHasMaterialLayers.  That flag is
	* set from FMaterialLayersFunctions::MatchesParent, whose final check reads:
	*
	*     if (LayerIndex > 0 && Runtime.Blends[LayerIndex - 1] == ParentRuntime.Blends[...])
	*         return false;
	*
	* Which seems like a bug -- the comparison appears inverted and that it should be "!=".  Even if that were fixed, this
	* comparison is narrower, only checking what specifically matters to reflection, so it's not unreasonable to separate
	* it out either way (although that bug should be independently investigated).
	*/
	static bool SharesParentLayerStack(const UMaterialInstanceConstant& Material)
	{
		const UMaterialInterface* MICParent = Material.Parent;
		if (!MICParent)
		{
			return false;
		}

		FMaterialLayersFunctions InstanceLayers;
		FMaterialLayersFunctions ParentLayers;
		const bool bInstanceHasLayers = Material.GetMaterialLayers(InstanceLayers);
		const bool bParentHasLayers = MICParent->GetMaterialLayers(ParentLayers);

		return bInstanceHasLayers == bParentHasLayers
			&& (!bInstanceHasLayers || (InstanceLayers.Layers == ParentLayers.Layers && InstanceLayers.Blends == ParentLayers.Blends));
	}

	/**
	* The parent an instance is generated as a child of, or null when it's generated without one.  A parent copied in from
	* another mount point is the base of its chain: it declares every parameter rather than inheriting from a copy of its own parent.
	*/
	static const UMaterialInterface* GetVerseParent(const Verse::AssetReflection::FRootModule& RootModule, const UMaterialInstanceConstant& Material)
	{
		const FName PackageName = Material.GetPackage()->GetFName();
		const bool bIsExternalParent = RootModule.IsExternalParentPackage(PackageName);
		IPropertyReflection::OutputCache::RecordExternalParentLookup(PackageName, bIsExternalParent);
		if (bIsExternalParent || !SharesParentLayerStack(Material))
		{
			return nullptr;
		}
		return Material.Parent;
	}

	/**
	* Resolves the Verse type that an instance's generated class inherits from, or returns empty if it's generated without a
	* parent.  AccessLevel and ReferencingFolderPath are the instance's own, as the asset doing the referencing.
	*/
	static uLang::CUTF8String FindVerseParentType(
		const Verse::AssetReflection::FRootModule& RootModule,
		const UMaterialInstanceConstant& Material,
		Verse::AssetReflection::EAccessLevel AccessLevel,
		const FString& ReferencingFolderPath)
	{
		const UMaterialInterface* Parent = GetVerseParent(RootModule, Material);
		if (!Parent)
		{
			return {};
		}

		// The result becomes the base class in "class<...>(<InheritedType>)", so only a Type declaration will work.
		// The referencing folder path lets the lookup distinguish an in-scope parent (same or enclosing module) from a
		// cross-branch one, which needs intermediate modules on the way to the target to be <public> to be accessible.
		const FString ParentPath = Parent->GetPathName();
		const uLang::CUTF8String ParentType = RootModule.FindVerseAssetDecl(
			AccessLevel,
			Verse::AssetReflection::EAssetDeclKind::Type,
			ParentPath,
			ReferencingFolderPath);
		IPropertyReflection::OutputCache::RecordDeclLookup(AccessLevel, Verse::AssetReflection::EAssetDeclKind::Type, ParentPath, ReferencingFolderPath, ParentType);
		return ParentType;
	}

	bool FMaterialInstancedReflection::BeginAssetQuery(const FInstancedAssetQueryInput& Input) const
	{
		// Copied parents from other mount points are cached too, so a hit doesn't load the parent. The prefetch only batches the
		// pass's own assets, so a parent's query doesn't fetch the rest of its mount point. A copy's output depends on the module
		// copying it, so each such module keeps its own entries.
		const uint32 ConfigHash = Input.ExternalParentContextHash
			? HashCombine(GetReflectionConfigHash(), *Input.ExternalParentContextHash)
			: GetReflectionConfigHash();
		return GetMaterialReflectionCache().BeginAssetQuery(Input, ConfigHash, bPreloadAsset);
	}

	IPropertyReflection::OutputCache::FReflectionCacheController* FMaterialInstancedReflection::GetReflectionCache() const
	{
		return &GetMaterialReflectionCache();
	}

	FSoftObjectPath FMaterialInstancedReflection::GetParentAsset(const FAssetData& AssetData, const Verse::AssetReflection::FRootModule& RootModule) const
	{
		return GetMaterialReflectionCache().GetParentAsset(AssetData, RootModule,
			[this, &AssetData, &RootModule]()
			{
				return GetParentAssetUncached(AssetData, RootModule);
			});
	}

	FSoftObjectPath FMaterialInstancedReflection::GetParentAssetUncached(const FAssetData& AssetData, const Verse::AssetReflection::FRootModule& RootModule) const
	{
		const UMaterialInstanceConstant* Material = IsParentChildAssetMappingEnabled(&RootModule) ? GetMaterialInstanceConstant(AssetData) : nullptr;
		const UMaterialInterface* Parent = Material ? GetVerseParent(RootModule, *Material) : nullptr;
		return Parent ? FSoftObjectPath(Parent) : FSoftObjectPath();
	}

	/**
	* Whether an ancestor of the asset being reflected is itself generated with a Verse parent, making the same decision that
	* OptionalParentRemapping makes when the ancestor is the one being reflected.  The ancestor is an instance of the same
	* asset type, so only its package's access specifier can make its access level differ.
	*/
	static bool AncestorHasVerseParent(const IPropertyReflection::FPropertyGeneratorInput& Input, const UMaterialInterface& Ancestor)
	{
		// OptionalParentRemapping only gives a parent to exactly a MIC.
		if (!Input.RootModule || Ancestor.GetClass() != UMaterialInstanceConstant::StaticClass())
		{
			return false;
		}

		const FAssetData AncestorData(&Ancestor, FAssetData::ECreationFlags::SkipAssetRegistryTagsGathering);
		const Verse::AssetReflection::FAsset AncestorAsset =
		{
			.Data = AncestorData,
			.Type = Input.AssetType,
			.RedirectorTarget = FAssetData(),
			.AssetTypeConfig = nullptr,
		};

		return FindVerseParentType(
			*Input.RootModule,
			*CastChecked<UMaterialInstanceConstant>(&Ancestor),
			AncestorAsset.GetAccessLevel(),
			FPaths::GetPath(AncestorData.PackageName.ToString())).IsFilled();
	}

	bool FMaterialInstancedReflection::OptionalParentRemapping(
		const FInstancedAssetReflectionInput& Input,
		const uLang::CUTF8String& DefaultQualifier,
		const uLang::CUTF8String& DefaultType,
		uLang::CUTF8String& OutInheritedType) const
	{
		if (Input.RootModule)
		{
			if (const UMaterialInstanceConstant* Material = GetMaterialInstanceConstant(Input.Asset.Data))
			{
				const uLang::CUTF8String MICParentVersePath = FindVerseParentType(
					*Input.RootModule,
					*Material,
					Input.Asset.GetAccessLevel(),
					FPaths::GetPath(Input.Asset.Data.PackageName.ToString()));
				if (MICParentVersePath.IsFilled())
				{
					OutInheritedType = MICParentVersePath;
					return true;
				}
			}
		}

		return IPropertyReflection::InstancedReflection::OptionalParentRemapping(Input, DefaultQualifier, DefaultType, OutInheritedType);
	}

	static void AddColorsDependencies(TSet<uLang::CUTF8String>& ParametersUsingPaths, TSet<uLang::CUTF8String>& ParametersDependencyPackages)
	{
		ParametersUsingPaths.Add("/Verse.org/Colors");
		ParametersDependencyPackages.Add("VerseColors/VerseColors");
	}

	bool FMaterialInstancedReflection::GetVersePropertiesFromObjectProperties(const FPropertyGeneratorInput& Input, FPropertyGeneratorOutput& Output) const
	{
		return GetMaterialReflectionCache().GetVersePropertiesFromObjectProperties(Input,
			[this, &Input, &Output]()
			{
				return GetVersePropertiesUncached(Input, Output);
			});
	}

	EReflectionResult FMaterialInstancedReflection::GetVersePropertiesUncached(const FPropertyGeneratorInput& Input, FPropertyGeneratorOutput& Output) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(verse::MaterialReflection::InstancedReflection::ReflectInstancedAsset);

		//First of all cast the input object as as the relevant UE type from which the property declarations can be extracted.
		const UMaterialInterface* Material = Cast<UMaterialInterface>(Input.AssetData->GetAsset());
		if (Material == nullptr)
		{
			ensureMsgf(false, TEXT("Material %s was not able to load for verse reflection."), *Input.AssetData->AssetName.ToString());
			return EReflectionResult::Failed;
		}

		// Material-only getter/setter opt-in.  Applies to both the VCE and auto-reflection branches below, so it is set before either runs.
		if (bEnableMaterialGetterSetterPropertyReflection)
		{
			Output.bUseGetterSetterReflection = true;
		}

		// Surface accessor-backed parameters as editable rows when their asset is expanded in the details panel.
		Output.bEmitEditableOnInternalStorage = true;

		/**
		* Content uploaded at 44.00 or later keeps the material's alpha when a Verse color is written, so identical instances write
		* no override and share the parent's render proxy.  Older content keeps alpha 1, which it may rely on.  The marker is on the
		* properties, so a class that inherits them follows the content that declared them.
		*/
		const bool bContentPreservesColorAlpha = VerseFN::UploadedAtFNVersion::PreserveMaterialColorAlpha(Input.VerseUploadedAtFNVersion);

		Output.GroupedRepNotifyMethod = bContentPreservesColorAlpha
			? FULangConversionUtils::FNameToULangStr(GET_FUNCTION_NAME_CHECKED(UVerseAssetPtr, OnRep_GroupedVerseAssetPropertyPreserveColorAlpha))
			: FULangConversionUtils::FNameToULangStr(GET_FUNCTION_NAME_CHECKED(UVerseAssetPtr, OnRep_GroupedVerseAssetProperty));

		/**
		* This bool diverges the code depending on whether the MIC has a parent in an accessible digest/module. 
		* If true, we only write out the overridden paramaters for that MIC, if false we reflect as normal.
		*/
		const bool bIsValidChild = Input.bHasParent && Material->IsA<UMaterialInstanceConstant>();

		// Entries in Output.ParametersFound (index and source parameter name) whose declaration would only
		// restate what the parent class already declares, plus every name that genuinely diverges from the
		// parent.  Resolved after the decal class below, which needs the unfiltered set.
		TArray<TPair<int32, FName>> InheritedParameterEntries;
		TSet<FName> DivergentParameterNames;

		/**
		* bAllowInheritedValueFallback is set specifically for base classes that declare their own parameters.  For
		* these, values that fail conversion (in practice, a texture that is null or not a UTexture2D) are inherited
		* from the nearest valid ancestor value.  That matches the behavior of the renderer, which goes up the
		* inheritance chain when looking for parameter values.  When no ancestor converts either, the parameter is
		* emitted against a placeholder rather than dropped, so the shape stays independent of validity.  The root
		* parent class must always declare the full parameter set, so anything that's a child can implicitly assume
		* all parameters it declares are overrides.
		*/
		auto GatherEmittedParameters = [this, &Input](
			const UMaterialInterface* Asset,
			bool bAllowInheritedValueFallback,
			FPropertyGeneratorOutput* OptionalOutput) -> FGatheredParameters
		{
			FGatheredParameters Gathered;
			TSet<FName> DuplicateNames;
			TSet<FString> BundleMembers;

			for (const FPropertyConversion& Conversion : Input.PropertyConversions)
			{
				if (!Conversion.bIsAccessible)
				{
					continue;
				}

				const EMaterialParameterType ParameterType = GetMaterialParameterTypeFromString(Conversion.PropertyType);
				TMap<FMaterialParameterInfo, FMaterialParameterMetadata> ParamData;
				Asset->GetAllParametersOfType(ParameterType, ParamData);

				/** Built lazily, nearest ancestor first, when a value has to be looked up further up the chain. */
				TArray<TMap<FMaterialParameterInfo, FMaterialParameterMetadata>> AncestorParamData;
				TArray<const UMaterialInterface*> AncestorAssets;
				bool bAncestorParamDataBuilt = false;

				auto BuildAncestorParamData = [&AncestorParamData, &AncestorAssets, &bAncestorParamDataBuilt, Asset, ParameterType]()
				{
					if (bAncestorParamDataBuilt)
					{
						return;
					}
					bAncestorParamDataBuilt = true;

					const UMaterialInstance* Instance = Cast<UMaterialInstance>(Asset);
					const UMaterialInterface* Ancestor = Instance ? ToRawPtr(Instance->Parent) : nullptr;
					while (Ancestor)
					{
						Ancestor->GetAllParametersOfType(ParameterType, AncestorParamData.AddDefaulted_GetRef());
						AncestorAssets.Add(Ancestor);
						const UMaterialInstance* AncestorInstance = Cast<UMaterialInstance>(Ancestor);
						Ancestor = AncestorInstance ? ToRawPtr(AncestorInstance->Parent) : nullptr;
					}
				};

				/**
				* Verse base class handling.  The "base class" in this context is the ancestor in the material instance parent
				* chain that can't further inherit from another Verse class, because its parent is inaccessible, or we reached
				* the terminal UMaterial.  Values that fail to convert can either be null/missing, or valid references to
				* unsupported texture types.  Unsupported texture types fail immediately, while null references continue
				* searching the non-Verse parents for anything valid, matching the behavior of the renderer runtime.  Returns
				* whether a value converted, and sets OutUnsupported to what stopped it from converting, where applicable.
				*/
				auto ResolveBaseClassValue = [this, &Input, &Conversion, &AncestorParamData, &AncestorAssets, &BuildAncestorParamData](
					const FMaterialParameterInfo& Info,
					const FMaterialParameterValue& Value,
					const UMaterialInterface* Owner,
					int32 FirstAncestorIndex,			// First ancestor after the "base class"
					FVerseProperty& Property,
					FUnsupportedTextureUse& OutUnsupported) -> bool
				{
					if (TryConvertParameterValue(Input, Conversion, Property, Value))
					{
						return true;
					}
					if (UObject* Unsupported = GetTextureValueIfUnsupported(Value))
					{
						OutUnsupported = FUnsupportedTextureUse{ Unsupported, Owner };
						return false;
					}

					BuildAncestorParamData();

					// Nearest ancestor first, matching how the runtime lookup resolves.
					for (int32 AncestorIndex = FirstAncestorIndex; AncestorIndex < AncestorParamData.Num(); ++AncestorIndex)
					{
						if (const FMaterialParameterMetadata* Inherited = AncestorParamData[AncestorIndex].Find(Info))
						{
							if (TryConvertParameterValue(Input, Conversion, Property, Inherited->Value))
							{
								return true;
							}
							if (UObject* Unsupported = GetTextureValueIfUnsupported(Inherited->Value))
							{
								OutUnsupported = FUnsupportedTextureUse{ Unsupported, AncestorAssets[AncestorIndex] };
								return false;
							}
						}
					}
					return false;
				};

				/**
				* Verse child class handling.  A child declares only <override>s of parameters declared by the base class at the
				* top of its chain of Verse parents, so on top of its own unsupported values, it has to skip whatever that base
				* class skipped, to avoid script error 3523.  Children in between don't matter, since skipping their own value
				* removes nothing from the base class.  Keyed by name rather than by FMaterialParameterInfo because the
				* duplicate-name cull keeps only the first association of a name; deciding per association would make the
				* outcome depend on which one ParamData happened to yield first.
				*/
				TMap<FName, FUnsupportedTextureUse> UnsupportedTextureByName;
				if (ParameterType == EMaterialParameterType::Texture && !bAllowInheritedValueFallback)
				{
					for (const TPair<FMaterialParameterInfo, FMaterialParameterMetadata>& Param : ParamData)
					{
						if (UObject* Unsupported = GetTextureValueIfUnsupported(Param.Value.Value))
						{
							if (!UnsupportedTextureByName.Contains(Param.Key.Name))
							{
								UnsupportedTextureByName.Add(Param.Key.Name, FUnsupportedTextureUse{ Unsupported, Asset });
							}
						}
					}

					// Up through the ancestors that have a Verse parent of their own, to the first one that doesn't.
					BuildAncestorParamData();
					int32 BaseIndex = 0;
					while (BaseIndex < AncestorAssets.Num() && AncestorHasVerseParent(Input, *AncestorAssets[BaseIndex]))
					{
						++BaseIndex;
					}

					if (AncestorAssets.IsValidIndex(BaseIndex))
					{
						// Replays the decision the base class made for itself, which went by the first association of a name.
						TSet<FName> BaseNames;
						for (const TPair<FMaterialParameterInfo, FMaterialParameterMetadata>& BaseParam : AncestorParamData[BaseIndex])
						{
							bool bAlreadySeen = false;
							BaseNames.Add(BaseParam.Key.Name, &bAlreadySeen);
							if (bAlreadySeen || UnsupportedTextureByName.Contains(BaseParam.Key.Name))
							{
								continue;
							}

							FVerseProperty Unused;
							FUnsupportedTextureUse BaseUnsupported;
							if (!ResolveBaseClassValue(BaseParam.Key, BaseParam.Value.Value, AncestorAssets[BaseIndex], BaseIndex + 1, Unused, BaseUnsupported)
								&& BaseUnsupported.Texture)
							{
								UnsupportedTextureByName.Add(BaseParam.Key.Name, BaseUnsupported);
							}
						}
					}
				}

				for (const TPair<FMaterialParameterInfo, FMaterialParameterMetadata>& ParamInfo : ParamData)
				{
					Gathered.Considered.Emplace(ParamInfo);

					// Temporary code to support bundles (epic internal) until we can drive these from the VCE
					// Parameters are encoded as (Field:/Package/_Verse.Class).Member, i.e. (MyField:/MyPackage/_Verse.MyClass).MyMember
					if (bEnablePropertyBundles)
					{
						auto TryParseClassReference =
							[this, &Input, &Conversion, &ParamInfo, &Gathered, &DuplicateNames, &BundleMembers, OptionalOutput, ParameterType]()
							{
								FString ParameterName = ParamInfo.Key.Name.ToString();
								if (ParameterName.IsEmpty() || ParameterName[0] != '(')
								{
									return false;
								}

								const int32 EndBrace = ParameterName.Find(TEXT(")."));
								const int32 Colon = ParameterName.Find(TEXT(":"));
								if (EndBrace == INDEX_NONE || Colon == INDEX_NONE || Colon > EndBrace)
								{
									return false;
								}
								const FString Type = ParameterName.Mid(Colon + 1, EndBrace - Colon - 1);
								FVerseTypeReference VerseTypeReference{ FTopLevelAssetPath(Type) };
								if (!VerseTypeReference.IsValid())
								{
									return false;
								}

								const FString Name = ParameterName.Mid(1, Colon - 1);
								const FString Member = ParameterName.Mid(EndBrace + 2);

								if (!IsCompatibleNameIdentifier(Input.ReservedWords, Member))
								{
									if (OptionalOutput)
									{
										OptionalOutput->ParametersBadIdentifier.Add(FULangConversionUtils::FStringToULangStr(Member));
									}
									return true;
								}

								const FString NameType = Name + TEXT(":") + Type;

								// Layered materials repeat a name per association, but an archetype member is set once.
								bool bMemberAlreadyGathered = false;
								BundleMembers.Add(NameType + TEXT(".") + Member, &bMemberAlreadyGathered);
								if (bMemberAlreadyGathered)
								{
									if (OptionalOutput)
									{
										OptionalOutput->ParametersDuplicated.Add(FULangConversionUtils::FStringToULangStr(ParameterName));
									}
									return true;
								}

								FVerseProperty* VerseProperty = Gathered.BundleFields.Find(NameType);
								if (!VerseProperty)
								{
									const FName EmittedName(*Name);
									if (DuplicateNames.Contains(EmittedName))
									{
										if (OptionalOutput)
										{
											OptionalOutput->ParametersDuplicated.Add(FULangConversionUtils::FStringToULangStr(Name));
										}
										return true;
									}
									if (!IsCompatibleNameIdentifier(Input.ReservedWords, Name))
									{
										if (OptionalOutput)
										{
											OptionalOutput->ParametersBadIdentifier.Add(FULangConversionUtils::FStringToULangStr(Name));
										}
										return true;
									}
									DuplicateNames.Add(EmittedName);

									VerseProperty = &Gathered.BundleFields.Add(NameType);
									VerseProperty->Type = uLang::CUTF8String("(%s:)%s", *VerseTypeReference.TypePath, *VerseTypeReference.TypeName);
									VerseProperty->Name = FULangConversionUtils::FStringToULangStr(Name);
									VerseProperty->bIsOverride = false;
									VerseProperty->bIsEditable = true;
									VerseProperty->bIsReplicated = true;

									if (OptionalOutput)
									{
										OptionalOutput->ParametersUsingPaths.Add(VerseTypeReference.TypePath);
										OptionalOutput->ParametersDependencyPackages.Add(VerseTypeReference.TypePackage);
									}
								}

								FVerseProperty TempProperty;
								if (TryConvertParameterValue(Input, Conversion, TempProperty, ParamInfo.Value.Value))
								{
									if (VerseProperty->Value.IsFilled())
									{
										VerseProperty->Value = uLang::CUTF8String("%s, %s := %s", VerseProperty->Value.AsCString(), FULangConversionUtils::FStringToULangStr(Member).AsCString(), TempProperty.Value.AsCString());
									}
									else
									{
										VerseProperty->Value = uLang::CUTF8String("%s := %s", FULangConversionUtils::FStringToULangStr(Member).AsCString(), TempProperty.Value.AsCString());
									}
								}

								Gathered.bBundleUsesColors |= ParameterType == EMaterialParameterType::Vector;
								return true;
							};

						if (TryParseClassReference())
						{
							continue;
						}
					}

					if (!ValidateParameterName(Input, OptionalOutput, DuplicateNames, ParamInfo.Key.Name))
					{
						continue;
					}

					FEmittedParameter Entry;
					Entry.Info = ParamInfo.Key;
					Entry.Metadata = ParamInfo.Value;
					Entry.Property.Type = Conversion.FullPath;
					Entry.Property.Name = FULangConversionUtils::FNameToULangStr(ParamInfo.Key.Name);
					Entry.Property.bIsEditable = false;

					FUnsupportedTextureUse UnsupportedTexture;
					bool bConverted = false;
					if (bAllowInheritedValueFallback)
					{
						bConverted = ResolveBaseClassValue(ParamInfo.Key, ParamInfo.Value.Value, Asset, 0, Entry.Property, UnsupportedTexture);

						/** Nothing in the chain converts.  Declare the parameter as a placeholder. */
						if (!bConverted && !UnsupportedTexture.Texture && ParameterType == EMaterialParameterType::Texture)
						{
							if (UTexture2D* Placeholder = GetPlaceholderTexture())
							{
								bConverted = TryConvertParameterValue(
									Input, Conversion, Entry.Property, FMaterialParameterValue(Placeholder));
							}
						}
					}
					else
					{
						bConverted = TryConvertParameterValue(Input, Conversion, Entry.Property, ParamInfo.Value.Value);
						if (const FUnsupportedTextureUse* ChildUnsupported = UnsupportedTextureByName.Find(ParamInfo.Key.Name))
						{
							UnsupportedTexture = *ChildUnsupported;
						}
					}

					// If UnsupportedTexture is set, it means the base class skipped the parameter, and we need to skip it here,
					// even if the child class value for the parameter converted successfully.
					if (!bConverted || UnsupportedTexture.Texture)
					{
						// Report to the digest, since this is a known content limitation rather than an authoring error.
						if (UnsupportedTexture.Texture && OptionalOutput)
						{
							OptionalOutput->DigestNotes.AppendFormat(
								"\n%s<#> Parameter (%s) for (%s) resolves to a %s on (%s), which the Verse `texture` type doesn't support, and is therefore skipped\n",
								*Input.Indent,
								*FULangConversionUtils::FNameToULangStr(ParamInfo.Key.Name),
								*FULangConversionUtils::FStringToULangStr(Asset->GetName()),
								*FULangConversionUtils::FStringToULangStr(UnsupportedTexture.Texture->GetClass()->GetName()),
								*FULangConversionUtils::FStringToULangStr(GetNameSafe(UnsupportedTexture.Owner)));
						}
						continue;
					}

					Gathered.Emitted.Emplace(MoveTemp(Entry));
				}
			}

			return Gathered;
		};


		//Add a duplicate name checking system to the property iteration loop.
		TSet<FName> DuplicateNameCheck;

		static const uLang::CUTF8String MaterialParamCategory("Material Parameters");
		bool bAddColorsDependency = false;

		// Are we digesting Verse Class Editor Data or Material Parameterization
		UMaterial* BaseMaterial = const_cast<UMaterial*>(Material->GetMaterial());
		UVerseAssetReflectionInteropData* VerseReflectionData = nullptr;
#if WITH_EDITORONLY_DATA
		if (EnableVerseClassEditorReflection(Input.RootModule) && BaseMaterial)
		{
			if (const UMaterialEditorOnlyData* EOData = BaseMaterial->GetEditorOnlyData())
			{
				VerseReflectionData = Cast<UVerseAssetReflectionInteropData>(EOData->VerseTypeDataContainer);
			}
		}
#endif
		if (VerseReflectionData)
		{
			// For non child materials (i.e. UMaterial not UMaterialInstance, etc) we add all our interfaces, child materials will have these defined already
			if (!bIsValidChild)
			{
				VerseReflectionData->GetClassInterfaces(Output.InterfaceReferences);
			}

			// Asset reference resolver
			auto AssetResolver =
				[this, &Input](const FTopLevelAssetPath& AssetPath, const FString& VerseTypeFullPath) -> FString
				{
					const uLang::CUTF8String VerseRef = GetVerseAssetDeclaration(
						Input,
						AssetPath.ToString(),
						FULangConversionUtils::FStringToULangStr(VerseTypeFullPath));
					return FULangConversionUtils::ULangStrToFString(VerseRef);
				};

			// Get the reflection fields
			const int32 FirstFieldIndex = Output.ParametersFound.Num();
			VerseReflectionData->GetReflectionProperties(Output, AssetResolver);
			// The field type names come from Verse types that may not be loaded yet, so a cached class checks them again.
			TArray<FTopLevelAssetPath> VerseTypePaths;
			VerseReflectionData->GetReferencedVerseTypes(VerseTypePaths);
			IPropertyReflection::OutputCache::RecordVerseTypeLookups(VerseTypePaths);

#if WITH_EDITORONLY_DATA
			/**
			* Mirroring the auto-reflection branch, a child declares the fields whose material parameter it overrides,
			* with the overridden value, and inherits the rest.
			*/
			if (bIsValidChild)
			{
				const FGatheredParameters Gathered = GatherEmittedParameters(Material, /*bAllowInheritedValueFallback*/ false, nullptr);

				// The first overridden association of each name, matching which one ParametersFound would hold for layered materials.
				TMap<FName, const FMaterialParameterMetadata*> OverriddenParameters;
				for (const TPair<FMaterialParameterInfo, FMaterialParameterMetadata>& ParamInfo : Gathered.Considered)
				{
					if (ParamInfo.Value.bOverride)
					{
						OverriddenParameters.FindOrAdd(ParamInfo.Key.Name, &ParamInfo.Value);
					}
				}

				TMap<FName, const FEmittedParameter*> EmittedByName;
				for (const FEmittedParameter& Entry : Gathered.Emitted)
				{
					EmittedByName.Add(Entry.Info.Name, &Entry);
				}

				for (int32 FieldIndex = FirstFieldIndex; FieldIndex < Output.ParametersFound.Num(); ++FieldIndex)
				{
					FVerseProperty& Property = Output.ParametersFound[FieldIndex];
					Property.bIsOverride = true;

					// The generated setter pushes to the parameter named after the field, see SourcePropertyName in VersePropertyReflection.
					const FName ParameterName(FULangConversionUtils::ULangStrToFString(Property.SourcePropertyName.Get(Property.Name)));
					const FMaterialParameterMetadata* const* Overridden = OverriddenParameters.Find(ParameterName);
					if (Overridden == nullptr)
					{
						InheritedParameterEntries.Emplace(FieldIndex, ParameterName);
						continue;
					}

					const FEmittedParameter* const* Emitted = EmittedByName.Find(ParameterName);
					if (Emitted && (*Emitted)->Property.Type == Property.Type)
					{
						Property.Value = (*Emitted)->Property.Value;
						continue;
					}

					// Auto-reflection only emits vector parameters as color, but the Verse class editor can also declare one as
					// color_alpha, which keeps the alpha, so the value is built from the parameter itself.
					static const uLang::CUTF8String ColorAlphaType("(/Verse.org/Colors:)color_alpha");
					const FMaterialParameterValue& OverriddenValue = (*Overridden)->Value;
					if (Property.Type == ColorAlphaType && OverriddenValue.Type == EMaterialParameterType::Vector)
					{
						const verse::color_alpha VerseColorAlpha = verse::Colors::ToColorAlpha(OverriddenValue.AsLinearColor());
						Property.Value = uLang::CUTF8String("%s{Color:=(/Verse.org/Colors:)color{R:=%f, G:=%f, B:=%f}, A:=%f}",
							*ColorAlphaType, VerseColorAlpha.Color.R, VerseColorAlpha.Color.G, VerseColorAlpha.Color.B, VerseColorAlpha.A);
						continue;
					}

					// Overridden, but the value doesn't convert to the field's type (a type mismatch, or a null texture), so
					// the parent's value is inherited.
					Output.DigestNotes.AppendFormat(
						"\n%s<#> Field (%s) for (%s) is overridden by the material instance, but the parameter value doesn't convert to the field's type (%s), so the parent's value is used\n",
						*Input.Indent,
						*Property.Name,
						*FULangConversionUtils::FStringToULangStr(Material->GetName()),
						*Property.Type);
					InheritedParameterEntries.Emplace(FieldIndex, ParameterName);
				}
			}
#else
			// Set as override if we are a child
			if (bIsValidChild)
			{
				for (FVerseProperty& Property : Output.ParametersFound)
				{
					Property.bIsOverride = true;
				}
			}
#endif
		}
		else
		{
			//This is material specific, it gets the CachedData which contains the properties that need to be reflected.
			const FMaterialCachedExpressionData& CachedData = Material->GetCachedExpressionData();

			// Same gatherer the ancestor replay above uses, so what this declares and what a descendant believes
			// it declares can never disagree.  A class that re-declares its full list also gets the inherited
			// value fallback; an inheriting one deliberately does not.
			const FGatheredParameters Gathered = GatherEmittedParameters(Material, !bIsValidChild, &Output);

#if WITH_EDITORONLY_DATA
			/**
			* Judged on the pre-cull set: the duplicate-name check discards all but the first association of a
			* name, and whether the discarded ones diverge still counts.  Keyed by parameter info rather than by
			* name so that the emitted entry gets its own verdict when associations disagree.
			*/
			TMap<FMaterialParameterInfo, bool> MatchesParentByInfo;
			if (bIsValidChild)
			{
				for (const TPair<FMaterialParameterInfo, FMaterialParameterMetadata>& ParamInfo : Gathered.Considered)
				{
					// An instance declares what it overrides and inherits the rest.
					const bool bMatchesParent = !ParamInfo.Value.bOverride;

					MatchesParentByInfo.Add(ParamInfo.Key, bMatchesParent);
					if (!bMatchesParent)
				{
						DivergentParameterNames.Add(ParamInfo.Key.Name);
					}
				}
					}
#endif

			for (const FEmittedParameter& Entry : Gathered.Emitted)
			{
				FVerseProperty VerseProperty = Entry.Property;
					VerseProperty.Category		= MaterialParamCategory;
				// The root parent class always declares the full parameter set, so anything that's a child can assume all
				// parameters it declares are overrides.
					VerseProperty.bIsOverride	= bIsValidChild;

					// Ideally we would skip CPD values, but some islands appear to be using them, so to avoid breaking we need to deprecate vs remove which is not ideal
					// Next step might be to have an asset creation cut off where we can remove rather than deprecated
				VerseProperty.bIsDeprecated	= Entry.Metadata.PrimitiveDataIndex != INDEX_NONE;

#if WITH_EDITORONLY_DATA
				if (const bool* bMatchesParent = MatchesParentByInfo.Find(Entry.Info); bMatchesParent && *bMatchesParent)
					{
					InheritedParameterEntries.Emplace(Output.ParametersFound.Num(), Entry.Info.Name);
					}
#endif

					// Add the property
					Output.ParametersFound.Emplace(MoveTemp(VerseProperty));
				bAddColorsDependency |= Entry.Metadata.Value.Type == EMaterialParameterType::Vector;
			}

			bAddColorsDependency |= Gathered.bBundleUsesColors;

			// Finalize our class fields
			for (const TPair<FString, FVerseProperty>& BundleField : Gathered.BundleFields)
			{
				FVerseProperty ClassField = BundleField.Value;

				if (!ClassField.Value.IsFilled())
				{
					continue;
				}

				ClassField.Category = MaterialParamCategory;
				ClassField.bIsOverride = bIsValidChild;
				ClassField.Value = uLang::CUTF8String("%s{ %s }", *ClassField.Type, ClassField.Value.AsCString());
				Output.ParametersFound.Emplace(MoveTemp(ClassField));
			}

			// Holds a shared bundle: reparent the class and force the construction-time link.  A child inherits both.
			if (!Gathered.BundleFields.IsEmpty() && !bIsValidChild)
			{
				Output.BaseClassOverride = uLang::CUTF8String("material_with_property_bundle");

				uLang::CUTF8StringBuilder BlockBuilder;
				BlockBuilder.AppendFormat("%sblock:\n", *Input.Indent[1]);
				BlockBuilder.AppendFormat("%sLinkSharedPropertyBundles()\n", *Input.Indent[2]);
				Output.ClassBodyBlocks.Add(BlockBuilder.MoveToString());
			}
		}

		static const uLang::CUTF8String ColorType("(/Verse.org/Colors:)color");
		const uLang::CUTF8String PreserveColorAlphaSuffix = FULangConversionUtils::FStringToULangStr(PreserveColorAlphaRepNotifySuffix);

		// Plain vars are marked by GroupedRepNotifyMethod.  Getter/setter colors also need the setter and the storage var's OnRep.
		// Set unconditionally: the generator reads these only when it emits accessors, which it alone decides (it also forces them
		// for interface properties), so plain vars are unaffected.  A color that already names its own setter keeps it, unmarked.
		const FPropertyConversion* ColorConversion = Input.PropertyConversions.FindByPredicate(
			[](const FPropertyConversion& Conversion) { return Conversion.FullPath == ColorType; });
		if (bContentPreservesColorAlpha && ColorConversion)
		{
			for (FVerseProperty& Property : Output.ParametersFound)
			{
				if (Property.Type == ColorType && Property.SetterCall.IsEmpty())
				{
					Property.SetterCall = "SetColorPropertyPreservingAlpha";
					Property.FieldInfo = ColorConversion->OptionalSubstrings;
					Property.AccessorRepNotifySuffix = PreserveColorAlphaSuffix;
				}
			}
		}

		//Add any custom dependencies to the appropriate output string arrays.
		if(bAddColorsDependency)
		{
			AddColorsDependencies(Output.ParametersUsingPaths, Output.ParametersDependencyPackages);
		}

		if (Material->IsDeferredDecal() && bEnableVerseDecalMaterialAssetReflection)
		{
			// If Decal material domain generate a separate decal component in addition to the material.
			uLang::CUTF8StringBuilder DecalStringBuilder;

			// AssetName_decal<epic_internal>: = class<final>(decal_component) :
			// 	Material<override> : material = MakeAsset(material, "/MyProject/Assets/Materials/AssetName.AssetName")
			// 	@editable
			// 	@category("Material Parameters")
			// 	@replicated("RepNotify=___PropertyInterface_On_MyScalar_Changed")
			// 	var MyScalar<public> : float = 2.000000
			// 	@editable
			// 	@category("Material Parameters")
			// 	@replicated("RepNotify=___PropertyInterface_On_MyColor_Changed")
			// 	var MyColor<public> : (/ Verse.org / Colors:)color = (/ Verse.org / Colors:)color{ R: = 1.000000, G : = 0.000000, B : = 0.797482 }
			const uLang::CUTF8String AssetName = FULangConversionUtils::FNameToULangStr(Input.AssetData->AssetName);
			DecalStringBuilder.AppendFormat(
				"%s%s_decal<epic_internal> := class<final>(decal_component):\n",
				*Input.Indent,
				*AssetName
			);

			uLang::CUTF8String ObjectPathString = FULangConversionUtils::FStringToULangStr(Material->GetPathName());
			DecalStringBuilder.AppendFormat(
				"%sMaterial<override>:material = MakeAsset(material, \"%s\")\n",
				*Input.Indent[1],
				*ObjectPathString
			);

			for (const FVerseProperty& Property : Output.ParametersFound)
			{
				DecalStringBuilder.AppendFormat("%s@editable\n", *Input.Indent[1]);
				DecalStringBuilder.AppendFormat("%s@category(\"%s\")\n", *Input.Indent[1], *MaterialParamCategory);

				// The marked OnRep does what the compiler's ___PropertyInterface hook would, which it replaces.  A decal class declares
				// every parameter itself, so unlike an inheriting material class its colors follow this content's version.
				if (bContentPreservesColorAlpha && Property.Type == ColorType)
				{
					DecalStringBuilder.AppendFormat("%s@replicated(\"RepNotify=OnRep_%s%s\")\n", *Input.Indent[1], *Property.Name, *PreserveColorAlphaSuffix);
					DecalStringBuilder.AppendFormat("%svar %s<public>:%s = %s\n", *Input.Indent[1], *Property.Name, *Property.Type, *Property.Value);
					DecalStringBuilder.AppendFormat("%sOnRep_%s%s<epic_internal>()<transacts>:void = OnPropertyChangedFromVerse(\"%s\")\n", *Input.Indent[1], *Property.Name, *PreserveColorAlphaSuffix, *Property.Name);
				}
				else
				{
					DecalStringBuilder.AppendFormat("%s@replicated(\"RepNotify=___PropertyInterface_On_%s_Changed\")\n", *Input.Indent[1], *Property.Name);
					DecalStringBuilder.AppendFormat("%svar %s<public>:%s = %s\n", *Input.Indent[1], *Property.Name, *Property.Type, *Property.Value);
				}
			}

			Output.Manifest.Append(DecalStringBuilder);
			Output.bRequiresSceneGraphDependencies = true;
		}

		/**
		* Resolve inherited parameters last, so the decal class above is built from the full set.  That class derives
		* decal_component rather than the parent material's class, so it has nothing to inherit and must declare every
		* parameter.
		*/
		if (!InheritedParameterEntries.IsEmpty())
		{
			// Keep a parameter if any association of that name diverges from the parent.  Layered materials expose
			// the same name once per layer while ParametersFound holds only the first, so without this the result
			// would depend on which association ParamData happened to yield first.
			InheritedParameterEntries.RemoveAll(
				[&DivergentParameterNames](const TPair<int32, FName>& Entry)
				{
					return DivergentParameterNames.Contains(Entry.Value);
				});

			// Indices are ascending, so removing back to front keeps the remaining ones valid.
			for (int32 It = InheritedParameterEntries.Num() - 1; It >= 0; --It)
			{
				Output.ParametersFound.RemoveAt(InheritedParameterEntries[It].Key);
			}
		}

		return Output.ParametersFound.IsEmpty() ? EReflectionResult::NoProperties : EReflectionResult::Properties;
	}

	uLang::CUTF8String FMaterialInstancedReflection::GetAssetDependencyString(const uLang::CUTF8String& ObjectPathString) const
	{
		return uLang::CUTF8String("MaterialPath<override>:string = \"%s\"", *ObjectPathString);
	}

	Verse::AssetReflection::EMakeAssetType FMaterialInstancedReflection::GetDefaultMakeAssetType(bool bIsSceneGraphEnabled) const
	{
		return bIsSceneGraphEnabled ? IPropertyReflection::InstancedReflection::GetDefaultMakeAssetType(bIsSceneGraphEnabled) : EMakeAssetType::OriginalName;
	}

	void FMaterialInstancedReflection::AddRedirectorFragments(FInstancedAssetQueryOutput& Output, const FInstancedAssetQueryInput& Input) const
	{
		// Material redirector aliases are new in 43.00, so projects uploaded before that must not see them.
		// The alias also needs the target class, which is only generated when material reflection is enabled.
		if (IsReflectionEnabledForAssetClass()
			&& VerseFN::UploadedAtFNVersion::EnableMaterialRedirectorAliases(Input.VerseUploadedAtFNVersion))
		{
			IPropertyReflection::InstancedReflection::AddRedirectorFragments(Output, Input);
		}
	}

	bool FMaterialInstancedReflection::ValidateParameterName(const FPropertyGeneratorInput& Input, FPropertyGeneratorOutput* Output, TSet<FName>& DuplicateNameCheck, FName ParameterName) const
	{
		// Duplicate name check
		if (DuplicateNameCheck.Contains(ParameterName))
		{
			//If this is a duplicate, add it to the parameters duplcated list.
			if (Output)
			{
				Output->ParametersDuplicated.Add(FULangConversionUtils::FNameToULangStr(ParameterName));
			}
			return false;
		}
		else
		{
			DuplicateNameCheck.Add(ParameterName);
		}

		/**
		* If the name isn't a duplicate, double check it also is a compatible property name.  Names starting with "_L_2f" are valid
		* identifiers, but are indistinguishable from mangled qualified names (see GetAccessorStorageVerseName), so reject those too.
		* TODO:  Fields hand-written in VCE aren't validated here, so could still collide, need validation elsewhere...
		*/
		const FString ParameterNameString = ParameterName.ToString();
		if (!IsCompatibleNameIdentifier(Input.ReservedWords, ParameterNameString)
			|| ParameterNameString.StartsWith(TEXT("_L_2f"), ESearchCase::CaseSensitive))
		{
			if (Output)
			{
				Output->ParametersBadIdentifier.Add(FULangConversionUtils::FNameToULangStr(ParameterName));
			}
			return false;
		}
		return true;
	}


	bool FMaterialInstancedReflection::TryConvertParameterValue(const FPropertyGeneratorInput& Input, const FPropertyConversion& Conversion, FVerseProperty& VerseProperty, const FMaterialParameterValue& ParameterValue) const
	{
                // Scalar and vector params are @editable regardless of Verse.UI.ShowVerseAssetParamsInline:  that cvar only decides whether the details panel offers them.
		switch (ParameterValue.Type)
		{
			case EMaterialParameterType::Scalar:
			{
				VerseProperty.Value = uLang::CUTF8String("%f", ParameterValue.AsScalar());
				VerseProperty.bIsEditable = true;
				break;
			}

			case EMaterialParameterType::Vector:
			{
				const FLinearColor Value = ParameterValue.AsLinearColor();
				const verse::color VerseColor = verse::Colors::ToColor(Value);

				VerseProperty.Value = uLang::CUTF8String("%s{R:=%f, G:=%f, B:=%f}", *Conversion.FullPath, VerseColor.R, VerseColor.G, VerseColor.B);
				VerseProperty.bIsEditable = true;
				break;
			}

			case EMaterialParameterType::Texture:
			{
				UObject* Value = ParameterValue.AsTextureObject();
				Value = Cast<UTexture2D>(Value); // We only support 2D textures for now
				if (Value == nullptr)
				{
					return false;
				}

				// Textures are non_concrete types and don't support @editable at this time
				// TODO: Potentially could use @editable_non_concrete for epic_internal types
				VerseProperty.bIsEditable = false;

				/**
				* Texture objects should be instantiated in place using MakeAsset as a base texture that can be referenced.
				* The usage of this object should be validated at runtime. Currently we cannot risk blocking properties from reflection if an object is innaccessible to the user's project
				* In future this will be revised, but currently this is the healthiest way to ensure Object properties are reflected correctly.
				*/
				VerseProperty.Value = GetVerseAssetDeclaration(Input, Value->GetPathName(), Conversion.FullPath);		// TODO: Support non instanced asset refs SOL-6382
				break;
			}

			default:
			{
				ensureMsgf(false, TEXT("Unable to convert parameter value (%d)."), static_cast<std::underlying_type<EMaterialParameterType>::type>(ParameterValue.Type));
				return false;
			}
		}
		return true;
	}

#endif //WITH_VERSE_COMPILER
	/**
	* The Verse name of a getter/setter backing store, with any interface qualifier intact, or empty if Property isn't one.
	* Generated storage vars are "<mangled public name>__Internal", and UEPropToVerseName only strips the "__verse_0x<CRC>_"
	* adornment.  For a field that implements an interface member, what remains is the encoded interface-qualified name, e.g.
	*
	*   _L_2fsome_2ecom_2fModule_2fmy__interface_N_RMyField
	*
	* which decodes to "(/some.com/Module/my_interface:)MyField".  An encoded full qualified path thus always begins with
	* "_L_2f", the encoding of "(/".  Any other name must not be decoded:  
	*/
	static FString GetAccessorStorageVerseName(const FProperty* Property)
	{
		FString InternalName = Property->GetName();
		if (InternalName.RemoveFromEnd(TEXT("__Internal"), ESearchCase::CaseSensitive))
		{
			bool bWasMangled = false;
			FString PublicName = Verse::Names::UEPropToVerseName(InternalName, &bWasMangled);
			if (bWasMangled)
			{
				return PublicName.StartsWith(TEXT("_L_2f"), ESearchCase::CaseSensitive) ? Verse::Names::Private::DecodeName(PublicName) : MoveTemp(PublicName);
			}
		}

		return FString();
	}

	FName GetAccessorStoragePublicName(const FProperty* Property)
	{
		/**
		* Dropping the qualifier produces the member name as authored.  Note that if multiple interfaces declare the same
		* parameter name, the short name returned here is ambiguous, and GetAccessorStorageQualifiedName can be used to
		* display the qualified name instead.
		*/
		const FString VerseName = GetAccessorStorageVerseName(Property);
		return VerseName.IsEmpty() ? NAME_None : FName(Verse::Names::RemoveQualifier(VerseName));
	}

	FName GetAccessorStorageQualifiedName(const FProperty* Property)
	{
		const FString VerseName = GetAccessorStorageVerseName(Property);
		return VerseName.IsEmpty() ? NAME_None : FName(VerseName);
	}

	FName GetMaterialParamPublicName(const FProperty* Property)
	{
		// Texture parameters are object properties, which have no inline row.
		if (Property == nullptr || Property->IsA<FObjectPropertyBase>())
		{
			return NAME_None;
		}

		// Only fields declared on a reflected material class are parameters.  Properties declared further up (verse::material
		// and its bases, e.g. AssetForEditor) aren't, and neither are fields of any other Verse asset class.
		const UClass* OwnerClass = Property->GetOwnerUObject() ? Property->GetOwnerClass() : nullptr;
		if (OwnerClass == nullptr || OwnerClass == verse::material::StaticClass() || !OwnerClass->IsChildOf<verse::material>())
		{
			return NAME_None;
		}

		// Getter/setter reflection:  the accessor's backing store, editable or not.
		const FName AccessorName = GetAccessorStoragePublicName(Property);
		if (!AccessorName.IsNone())
		{
			return AccessorName;
		}

		// Plain var reflection:  an @editable var.
		if (Property->HasAnyPropertyFlags(CPF_Edit))
		{
			return Verse::Names::UEPropToVerseFName(Property->GetFName());
		}

		return NAME_None;
	}

	FName GetMaterialParamQualifiedName(const FProperty* Property)
	{
		const FName PublicName = GetMaterialParamPublicName(Property);
		if (PublicName.IsNone())
		{
			return NAME_None;
		}

		// Only interface parameters carry a qualifier, and those always use accessors.
		const FName QualifiedName = GetAccessorStorageQualifiedName(Property);
		return QualifiedName.IsNone() ? PublicName : QualifiedName;
	}

	bool VerseAssetClassHasEditableParams(const UClass* VerseAssetClass)
	{
		if (VerseAssetClass == nullptr)
		{
			return false;
		}

		for (TFieldIterator<FProperty> It(VerseAssetClass); It; ++It)
		{
			if (!GetMaterialParamPublicName(*It).IsNone())
			{
				return true;
			}
		}

		return false;
	}

	// Getter/setter reflected classes store the value in the backing property; the material parameter is named after the public var
	static FName GetMaterialParameterNameForProperty(const FProperty* Property)
	{
		const FName PublicName = GetAccessorStoragePublicName(Property);
		return PublicName.IsNone() ? Verse::Names::UEPropToVerseFName(Property->GetFName()) : PublicName;
	}

	void SetMaterialParametersFromProperty(UMaterialInstanceDynamic* Material, const FProperty* Property, const UObject* Container, FName PropertyName)
	{
		if (!Material || !Container)
		{
			return;
		}

		if (const FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(Property))
		{
			double Value = DoubleProperty->GetPropertyValue_InContainer(Container);
			if (!FMath::IsNearlyEqual(Value, Material->K2_GetScalarParameterValue(PropertyName), KINDA_SMALL_NUMBER))
			{
				Material->SetScalarParameterValue(PropertyName, Value);
			}
		}
		else if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
		{
			TOptional<FLinearColor> LinearColor;

			if (StructProperty->Struct->GetFName() == StaticStruct<verse::color>()->GetFName())
			{
				if (const verse::color* Value = Property->ContainerPtrToValuePtr<verse::color>(Container))
				{
					LinearColor = verse::Colors::ToFLinearColor(*Value);
					ConditionallySetColorAlphaFromMaterial(Material, ShouldPreserveColorAlpha(Property), PropertyName, *LinearColor);
				}
			
			}
			else if (StructProperty->Struct->GetFName() == StaticStruct<verse::color_alpha>()->GetFName())
			{
				if (const verse::color_alpha* Value = Property->ContainerPtrToValuePtr<verse::color_alpha>(Container))
				{
					LinearColor = verse::Colors::ToFLinearColor(*Value);
				}
			}

			if (LinearColor.IsSet())
			{
				if (!LinearColor.GetValue().Equals(Material->K2_GetVectorParameterValue(PropertyName)))
				{
					Material->SetVectorParameterValue(PropertyName, LinearColor.GetValue());
				}
			}
			
		}
		else if (const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property))
		{
			if (ObjectProperty->PropertyClass == verse::texture::StaticClass())
			{
				if(verse::texture* Value = Cast<verse::texture>(ObjectProperty->GetObjectPropertyValue_InContainer(Container)))
				{
					UTexture* Texture = Value ? Value->Get<UTexture>() : nullptr;
					if (!Texture)
					{
						return;
					}

					if (Texture != Material->K2_GetTextureParameterValue(PropertyName))
					{
						Material->SetTextureParameterValue(PropertyName, Texture);
					}
				}
			}
			// Bundle members reach the MID through their owner's observer, which can only write once the MID exists.
			else if (ObjectProperty->PropertyClass && ObjectProperty->PropertyClass->IsChildOf(verse::replicated_property_bundle::StaticClass()))
			{
				const verse::replicated_property_bundle* Bundle = Cast<verse::replicated_property_bundle>(ObjectProperty->GetObjectPropertyValue_InContainer(Container));
				if (!Bundle)
				{
					return;
				}

				const FString Prefix = verse::GetBundleFieldPrefix(*ObjectProperty);
				for (TFieldIterator<FProperty> MemberIt(Bundle->GetClass()); MemberIt; ++MemberIt)
				{
					if (MemberIt->GetPropertyFlags() & CPF_Net)
					{
						const FString MemberName = Verse::Names::UEPropToVerseFName(MemberIt->GetFName()).ToString();
						SetMaterialParametersFromProperty(Material, *MemberIt, Bundle, FName(Prefix + TEXT(".") + MemberName));
					}
				}
			}
		}
	}

	void SetMaterialParametersFromVerseMaterial(UMaterialInstanceDynamic* Material, const verse::material* VerseMaterial)
	{
		UClass* VerseClass = VerseMaterial->GetClass();

		for (TFieldIterator<FProperty> PropIt(VerseClass); PropIt; ++PropIt)
		{
			SetMaterialParametersFromProperty(Material, *PropIt, VerseMaterial, GetMaterialParameterNameForProperty(*PropIt));
		}
	}

	void SetMaterialParameterFromProperty(UMaterialInstanceDynamic* Material, const verse::material* VerseMaterial, const FProperty* Property)
	{
		SetMaterialParametersFromProperty(Material, Property, VerseMaterial, GetMaterialParameterNameForProperty(Property));
	}

	bool ShouldPreserveColorAlpha(const FProperty* Property)
	{
		static const FName PreserveColorAlphaGroupedRepNotify = GET_FUNCTION_NAME_CHECKED(UVerseAssetPtr, OnRep_GroupedVerseAssetPropertyPreserveColorAlpha);
		static const FName GroupedRepNotify = GET_FUNCTION_NAME_CHECKED(UVerseAssetPtr, OnRep_GroupedVerseAssetProperty);

		const FName RepNotifyFunc = Property->GetRepNotifyFunc();
		if (RepNotifyFunc == PreserveColorAlphaGroupedRepNotify)
		{
			return true;
		}

		if (RepNotifyFunc.IsNone() || RepNotifyFunc == GroupedRepNotify)
		{
			return false;
		}

		// Generated OnReps are Verse functions, named by their encoded path.  Encoding doubles every '_' and identifiers have no other
		// character whose escape could end in one, so the encoded suffix matches without decoding (and allocating) the name.
		static const FString EncodedSuffix = Verse::Names::VerseFuncToUEName(PreserveColorAlphaRepNotifySuffix);
		const FNameBuilder RepNotifyName(RepNotifyFunc);
		return RepNotifyName.ToView().EndsWith(EncodedSuffix, ESearchCase::CaseSensitive);
	}

	void ConditionallySetColorAlphaFromMaterial(UMaterialInstanceDynamic* Material, bool bMaterialPreservesColorAlpha, FName ParameterName, FLinearColor& InOutColor)
	{
		if (bPreserveColorAlpha && bMaterialPreservesColorAlpha)
		{
			InOutColor.A = Material->K2_GetVectorParameterValue(ParameterName).A;
		}
	}

	void ConditionallySetColorAlphaFromMaterial(const IMaterial* Material, bool bMaterialPreservesColorAlpha, FName ParameterName, FLinearColor& InOutColor)
	{
		if (bPreserveColorAlpha && bMaterialPreservesColorAlpha)
		{
			FLinearColor CurrentValue;
			if (Material && Material->GetVectorParameterValue(ParameterName, CurrentValue))
			{
				InOutColor.A = CurrentValue.A;
			}
		}
	}

}

}
