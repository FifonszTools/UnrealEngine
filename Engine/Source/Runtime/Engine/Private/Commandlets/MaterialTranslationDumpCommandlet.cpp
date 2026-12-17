// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Commandlets/MaterialTranslationDumpCommandlet.h"

#if WITH_EDITOR

#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "Containers/StringConv.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "DynamicRHI.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformFile.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformTime.h"
#include "HAL/UnrealMemory.h"
#include "Interfaces/IPluginManager.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "IO/IoHash.h"
#include "Logging/LogMacros.h"
#include "MaterialCachedData.h"
#include "MaterialShared.h"
#include "Math/UnrealMathUtility.h"
#include "Materials/Material.h"
#include "Materials/MaterialEditorOnlyData.h"
#if WITH_EDITORONLY_DATA
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialInstanceConstantBuildData.h"
#endif
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInterface.h"
#include "Materials/Translation/MaterialTranslator.h"
#include "Memory/MemoryView.h"
#include "Misc/AssetRegistryInterface.h"
#include "Misc/CString.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "RHIShaderPlatform.h"
#include "RHIStrings.h"
#include "Serialization/Archive.h"
#include "Serialization/BufferArchive.h"
#include "Serialization/MemoryImage.h"
#include "Shader.h"
#include "ShaderCompiler.h"
#include "ShaderCore.h"
#include "StaticParameterSet.h"
#include "Templates/RefCounting.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/GarbageCollection.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"

#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialTranslationDumpCommandlet)

#if WITH_EDITOR

DEFINE_LOG_CATEGORY_STATIC(LogMaterialTranslationDump, Log, All);

namespace UE::MaterialTranslationDump::Private
{
	static const TCHAR* const GeneratedSourcePath = TEXT("/Engine/Generated/Material.ush");

	static FIoHash HashCompilationOutput(FMaterialCompilationOutput& CompilationOutput)
	{
		FBufferArchive Archive;
		FShaderMapPointerTable PointerTable;
		FMemoryImage MemoryImage;
		MemoryImage.PrevPointerTable = &PointerTable;
		MemoryImage.PointerTable = &PointerTable;
		MemoryImage.TargetLayoutParameters.InitializeForArchive(Archive);

		FMemoryImageWriter Writer(MemoryImage);
		Writer.WriteRootObject(&CompilationOutput, StaticGetTypeLayoutDesc<FMaterialCompilationOutput>());

		FMemoryImageResult MemoryImageResult;
		MemoryImage.Flatten(MemoryImageResult, /*bMergeDuplicateSections*/ true);
		MemoryImageResult.SaveToArchive(Archive);
		return FIoHash::HashBuffer(MakeMemoryView(Archive));
	}

	static FIoHash HashEnvironmentWithoutFiles(FShaderCompilerEnvironment& Environment)
	{
		FBufferArchive Archive;
		Environment.SerializeEverythingButFiles(Archive);
		return FIoHash::HashBuffer(MakeMemoryView(Archive));
	}

	static FIoHash HashString(const FString& String)
	{
		return FIoHash::HashBuffer(*String, String.Len() * sizeof(TCHAR));
	}

	/** One shader platform and quality level to translate every material for. */
	struct FDumpConfig
	{
		EShaderPlatform ShaderPlatform = SP_NumPlatforms;
		EMaterialQualityLevel::Type QualityLevel = EMaterialQualityLevel::High;
		FString Name;
	};

	/** The options of one run, in the order the usage text lists them. */
	struct FDumpOptions
	{
		/** Where the index and the text files are written. */
		FString OutputDirectory;

		/** The content paths to ask the asset registry for materials under; "All" for all content. Empty with ListPath. */
		TArray<FString> ContentPaths;

		/** The file with the object paths of the materials to process, instead of an asset registry search. */
		FString ListPath;

		/** What to translate each material for. */
		TArray<FDumpConfig> Configs;

		/** Also translates with the legacy translator the materials that use the new one. */
		bool bAlsoForceLegacy = false;

		/** Writes one text file per translation with the errors and the generated source, besides the index. */
		bool bFullText = false;

		/** With bFullText, also writes the expressions of the material and its functions. */
		bool bExpressionText = false;

		/**
		 * The directory that several processes working through one list take their batches from. It holds one file per
		 * batch, named by the batch's number, which records who took the batch and whether it is done. Empty for a
		 * process that translates every material itself.
		 */
		FString QueueDirectory;

		/**
		 * The number of consecutive materials in a batch. Small enough that the most expensive batch does not hold one
		 * process long after the others have run out of batches.
		 */
		int32 BatchSize = 5;

		/** Tells apart the indexes and the batches of the processes that share a queue. */
		int32 WorkerIndex = 0;

		/** Continues an index left by a run that did not finish, instead of starting it again. */
		bool bResume = false;

		/** The file to write the object paths of the materials found to, instead of translating them. */
		FString WriteListPath;

		/** The file to write the names of the mounted plugins to, for -fuel -MountedPluginList= to boot with the same ones. */
		FString WriteMountedPluginsPath;
	};

	/** What a run has done so far, for its closing log line. */
	struct FDumpCounts
	{
		int32 NumSucceeded = 0;
		int32 NumFailed = 0;
		int32 NumNotLoaded = 0;
		int32 NumMissingImport = 0;
	};

	/** What the translations of one run read and write. */
	struct FDumpContext
	{
		const FDumpOptions& Options;
		FArchive& IndexArchive;
		FDumpCounts Counts;

		/** The packages GatherPackageImports found to have every hard import, at any depth. */
		TSet<FName> CompletePackages;
	};

	static bool ParseQualityLevel(const FString& Name, EMaterialQualityLevel::Type& OutQualityLevel)
	{
		for (int32 Index = 0; Index < EMaterialQualityLevel::Num; ++Index)
		{
			const EMaterialQualityLevel::Type QualityLevel = static_cast<EMaterialQualityLevel::Type>(Index);
			FString QualityName;
			GetMaterialQualityLevelName(QualityLevel, QualityName);
			if (QualityName.Equals(Name, ESearchCase::IgnoreCase))
			{
				OutQualityLevel = QualityLevel;
				return true;
			}
		}
		return false;
	}

	/** Parses "ShaderPlatform:Quality+ShaderPlatform:Quality". An empty string gives the running platform at high quality. */
	static bool ParseConfigs(const FString& ConfigsString, TArray<FDumpConfig>& OutConfigs)
	{
		TArray<FString> ConfigStrings;
		ConfigsString.ParseIntoArray(ConfigStrings, TEXT("+"));
		if (ConfigStrings.IsEmpty())
		{
			ConfigStrings.Add(FDataDrivenShaderPlatformInfo::GetName(GMaxRHIShaderPlatform).ToString() + TEXT(":High"));
		}

		for (const FString& ConfigString : ConfigStrings)
		{
			FString PlatformName;
			FString QualityName;
			if (!ConfigString.Split(TEXT(":"), &PlatformName, &QualityName))
			{
				PlatformName = ConfigString;
				QualityName = TEXT("High");
			}

			FDumpConfig Config;
			Config.ShaderPlatform = FDataDrivenShaderPlatformInfo::GetShaderPlatformFromName(FName(*PlatformName));
			if (Config.ShaderPlatform == SP_NumPlatforms || !FDataDrivenShaderPlatformInfo::IsValid(Config.ShaderPlatform))
			{
				UE_LOGF(LogMaterialTranslationDump, Error, "Unknown shader platform '%ls'.", *PlatformName);
				return false;
			}
			if (GetTargetPlatformManagerRef().FindShaderFormat(LegacyShaderPlatformToShaderFormat(Config.ShaderPlatform)) == nullptr)
			{
				UE_LOGF(LogMaterialTranslationDump, Error, "The shader format of '%ls' is not available in this build.", *PlatformName);
				return false;
			}
			if (!ParseQualityLevel(QualityName, Config.QualityLevel))
			{
				UE_LOGF(LogMaterialTranslationDump, Error, "Unknown quality level '%ls'.", *QualityName);
				return false;
			}
			Config.Name = PlatformName + TEXT(".") + QualityName;
			OutConfigs.Add(MoveTemp(Config));
		}
		return true;
	}

	static const TCHAR* const UsageText =
		TEXT("-Output=<Directory> (-Paths=<ContentPath|All>+... | -List=<File>) [-Configs=<ShaderPlatform>:<Quality>+...] [-AlsoForceLegacy] [-FullText] [-ExpressionText] [-Queue=<Directory>] [-BatchSize=<Count>] [-Worker=<Index>] [-Resume] [-WriteList=<File>] [-WriteMountedPlugins=<File>]\n")
		TEXT("-Output=<Directory>  Where the index and the text files are written.\n")
		TEXT("-Paths=<ContentPath|All>+...  Translates the materials and material instance constants the asset registry finds under the content paths, or in all content.\n")
		TEXT("-List=<File>  Translates the materials whose object paths are listed in the file, one per line and in that order, without an asset registry search.\n")
		TEXT("-Configs=<ShaderPlatform>:<Quality>+...  What to translate each material for. Default: the running shader platform at high quality.\n")
		TEXT("-AlsoForceLegacy  Also translates with the legacy translator the materials that use the new one.\n")
		TEXT("-FullText  Also writes one text file per translation with the errors and the generated source.\n")
		TEXT("-ExpressionText  With -FullText, also writes the expressions of the material and of the functions it uses, with the properties that differ from their class defaults.\n")
		TEXT("-Queue=<Directory>  Translates only the batches of materials this process takes from the directory, to split the work between several processes. The directory holds one empty file per batch, named 0, 1, 2 and so on.\n")
		TEXT("-BatchSize=<Count>  The number of consecutive materials in a batch. Default: 5.\n")
		TEXT("-Worker=<Index>  Tells this process's index file and batches apart from those of the others that share the queue. Default: 0.\n")
		TEXT("-Resume  Continues an index left by a run that did not finish. The material that run stopped on is recorded as HostCrash and skipped.\n")
		TEXT("-WriteList=<File>  Writes the object paths of the materials found to the file instead of translating them, the instances of a base material together.\n")
		TEXT("-WriteMountedPlugins=<File>  Also writes the names of the mounted plugins, for -fuel -MountedPluginList=<File> to boot with the same ones.\n")
		TEXT("A material with landscape layers is also translated with all of its layers present, with all present and a masked blend mode if it is opaque, and with each layer alone.\n")
		TEXT("A material that imports, at any depth, a package that is not found is not translated and is recorded as MissingImport.");

	static bool ParseOptions(const TCHAR* Params, FDumpOptions& OutOptions)
	{
		FString Value;
		if (!FParse::Value(Params, TEXT("-Output="), Value))
		{
			UE_LOGF(LogMaterialTranslationDump, Error, "-Output is required.");
			return false;
		}
		OutOptions.OutputDirectory = FPaths::ConvertRelativePathToFull(Value);

		if (FParse::Value(Params, TEXT("-Paths="), Value))
		{
			Value.ParseIntoArray(OutOptions.ContentPaths, TEXT("+"));
		}
		FParse::Value(Params, TEXT("-List="), OutOptions.ListPath);
		if (OutOptions.ContentPaths.IsEmpty() == OutOptions.ListPath.IsEmpty())
		{
			UE_LOGF(LogMaterialTranslationDump, Error, "Give either -Paths or -List.");
			return false;
		}

		FString ConfigsString;
		FParse::Value(Params, TEXT("-Configs="), ConfigsString);
		if (!ParseConfigs(ConfigsString, OutOptions.Configs))
		{
			return false;
		}

		OutOptions.bAlsoForceLegacy = FParse::Param(Params, TEXT("AlsoForceLegacy"));
		OutOptions.bFullText = FParse::Param(Params, TEXT("FullText"));
		OutOptions.bExpressionText = FParse::Param(Params, TEXT("ExpressionText"));

		if (FParse::Value(Params, TEXT("-Queue="), Value))
		{
			OutOptions.QueueDirectory = FPaths::ConvertRelativePathToFull(Value);
		}
		FParse::Value(Params, TEXT("-BatchSize="), OutOptions.BatchSize);
		FParse::Value(Params, TEXT("-Worker="), OutOptions.WorkerIndex);
		if (OutOptions.BatchSize < 1 || OutOptions.WorkerIndex < 0)
		{
			UE_LOGF(LogMaterialTranslationDump, Error, "-BatchSize %d or -Worker %d is out of range.", OutOptions.BatchSize, OutOptions.WorkerIndex);
			return false;
		}

		OutOptions.bResume = FParse::Param(Params, TEXT("Resume"));
		FParse::Value(Params, TEXT("-WriteList="), OutOptions.WriteListPath);
		FParse::Value(Params, TEXT("-WriteMountedPlugins="), OutOptions.WriteMountedPluginsPath);
		return true;
	}

	static void WriteIndexLine(FArchive& IndexArchive, const FString& Line)
	{
		const FTCHARToUTF8 Utf8(*Line);
		IndexArchive.Serialize(const_cast<ANSICHAR*>(Utf8.Get()), Utf8.Length());
	}

	/** Writes the row of a material that was not translated: only its path and the result. */
	static void WriteUntranslatedIndexRow(FArchive& IndexArchive, const FString& ObjectPath, const TCHAR* ResultName)
	{
		WriteIndexLine(IndexArchive, FString::Printf(TEXT("%s\t\t\t%s\t\t\t\t\t\n"), *ObjectPath, ResultName));
	}

	/** Appends the expressions of one material or function with the properties that differ from their class defaults. */
	static void AppendExpressionText(const UObject& Owner, TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions, FString& InOutText)
	{
		InOutText += FString::Printf(TEXT("Expressions of %s\n"), *Owner.GetPathName());
		for (const TObjectPtr<UMaterialExpression>& Expression : Expressions)
		{
			if (!Expression)
			{
				InOutText += TEXT("\tNone\n");
				continue;
			}
			InOutText += FString::Printf(TEXT("\t%s %s\n"), *Expression->GetClass()->GetName(), *Expression->GetName());
			const UObject* Defaults = Expression->GetClass()->GetDefaultObject();
			for (TFieldIterator<FProperty> PropertyIt(Expression->GetClass()); PropertyIt; ++PropertyIt)
			{
				FString Value;
				if (PropertyIt->ExportText_InContainer(0, Value, Expression.Get(), Defaults, Expression.Get(), PPF_None))
				{
					InOutText += FString::Printf(TEXT("\t\t%s=%s\n"), *PropertyIt->GetName(), *Value);
				}
			}
		}
	}

	/** Appends the expressions of a material and of the functions it uses: what a translation reads. */
	static void AppendExpressionText(const UMaterial& BaseMaterial, FString& InOutText)
	{
		AppendExpressionText(BaseMaterial, BaseMaterial.GetPartial<FMaterialBuildData>().GetExpressions(), InOutText);

		TArray<UMaterialFunctionInterface*> Functions;
		BaseMaterial.GetDependentFunctions(Functions);
		Functions.Sort([](const UMaterialFunctionInterface& A, const UMaterialFunctionInterface& B) { return A.GetPathName() < B.GetPathName(); });
		for (const UMaterialFunctionInterface* Function : Functions)
		{
			AppendExpressionText(*Function, Function->GetExpressions(), InOutText);
		}
	}

	/** What one translation gave, as its index row records it. */
	struct FTranslationResult
	{
		const TCHAR* TranslatorName = nullptr;
		bool bSuccess = false;
		FString ErrorText;
		FIoHash CompilationOutputHash;
		FIoHash EnvironmentHash;
		FIoHash SourceHash;

		/** The wall time of the translation alone: not loading the material, hashing the result or writing the row. */
		double TranslationSeconds = 0.0;

		/** The generated source of a translation that succeeded, owned by its environment. */
		const FString* Source = nullptr;
	};

	static const TCHAR* GetResultName(const FTranslationResult& Result)
	{
		return Result.bSuccess ? TEXT("Success") : TEXT("Failure");
	}

	/** Writes the text file of one translation: the errors, the textures the source refers to and the source. */
	static void WriteTranslationText(
		const FDumpOptions& Options,
		const UMaterial& BaseMaterial,
		const FMaterialResource& Resource,
		const FString& ObjectPath,
		const FString& ConfigName,
		const FTranslationResult& Result)
	{
		FString Text;
		Text += FString::Printf(TEXT("Material: %s\n"), *ObjectPath);
		Text += FString::Printf(TEXT("Config: %s\n"), *ConfigName);
		Text += FString::Printf(TEXT("Translator: %s\n"), Result.TranslatorName);
		Text += FString::Printf(TEXT("Result: %s\n"), GetResultName(Result));
		Text += Result.ErrorText;

		// The generated source refers to textures by their index in this list.
		int32 TextureIndex = 0;
		for (const TObjectPtr<UObject>& Texture : Resource.GetMatDefaultTextures())
		{
			Text += FString::Printf(TEXT("ReferencedTexture %d: %s\n"), TextureIndex++, *GetPathNameSafe(Texture));
		}
		if (Options.bExpressionText)
		{
			AppendExpressionText(BaseMaterial, Text);
		}
		if (Result.bSuccess)
		{
			Text += FString::Printf(TEXT("CompilationOutputHash: %s\n"), *LexToString(Result.CompilationOutputHash));
			Text += FString::Printf(TEXT("EnvironmentHash: %s\n"), *LexToString(Result.EnvironmentHash));
		}
		if (Result.Source)
		{
			Text += FString::Printf(TEXT("--- %s ---\n"), GeneratedSourcePath);
			Text += *Result.Source;
		}

		FString FileName = ObjectPath;
		FileName.RemoveFromStart(TEXT("/"));
		FileName.ReplaceCharInline(TEXT('/'), TEXT('.'));
		FileName += FString::Printf(TEXT(".%s.%s.txt"), *ConfigName, Result.TranslatorName);
		const FString FilePath = Options.OutputDirectory / FPaths::MakeValidFileName(FileName, TEXT('_'));
		if (!FFileHelper::SaveStringToFile(Text, *FilePath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			UE_LOGF(LogMaterialTranslationDump, Warning, "Could not write '%ls'.", *FilePath);
		}
	}

	/**
	 * Translates one material for one config with the translation cache off and records the result in the index.
	 * bForceLegacy translates with the legacy translator a material that uses the new one, and does nothing for a
	 * material that uses the legacy translator already. A translation through a landscape variant's instance is
	 * recorded under the config name followed by the variant name.
	 */
	static void DumpTranslation(
		FDumpContext& Context,
		UMaterial& BaseMaterial,
		UMaterialInstance* Instance,
		const FString& ObjectPath,
		const FDumpConfig& Config,
		const FString& VariantName,
		bool bForceLegacy)
	{
		const FString ConfigName = VariantName.IsEmpty() ? Config.Name : Config.Name + TEXT(".") + VariantName;

		FMaterialResource Resource;
		Resource.SetMaterial(&BaseMaterial, Instance, Config.ShaderPlatform, Config.QualityLevel);

		FMaterialShaderMapId ShaderMapId;
		Resource.BuildShaderMapId(ShaderMapId, nullptr);

		FTranslationResult Result;
		Result.TranslatorName = ShaderMapId.bUsingNewHLSLGenerator ? TEXT("New") : TEXT("Legacy");
		if (bForceLegacy)
		{
			if (!ShaderMapId.bUsingNewHLSLGenerator)
			{
				return;
			}
			ShaderMapId.bUsingNewHLSLGenerator = false;
			Result.TranslatorName = TEXT("LegacyForced");
		}

		FStaticParameterSet StaticParameters;
		Resource.GetStaticParameterSet(StaticParameters);

		FTranslateMaterialParams Params;
		Params.Material = &Resource;
		Params.FeatureLevel = ShaderMapId.FeatureLevel;
		Params.QualityLevel = Resource.GetQualityLevel();
		Params.StaticParameters = &StaticParameters;
		Params.ShaderMapId = &ShaderMapId;
		// Where the legacy translator reports its errors too.
		Params.OutCompileErrors = &Resource.GetCompileErrorsMutable();
		Params.bForceDisableTranslationDDC = true;

		FMaterialCompilationOutput CompilationOutput;
		TRefCountPtr<FSharedShaderCompilerEnvironment> Environment;
		const double StartSeconds = FPlatformTime::Seconds();
		Result.bSuccess = MaterialTranslation::TranslateMaterialToHLSL(Params, CompilationOutput, Environment) == MaterialTranslation::EMaterialTranslationResult::Succeeded;
		Result.TranslationSeconds = FPlatformTime::Seconds() - StartSeconds;

		for (const FString& Error : Resource.GetCompileErrors())
		{
			Result.ErrorText += FString::Printf(TEXT("Error: %s\n"), *Error);
		}

		if (Result.bSuccess)
		{
			++Context.Counts.NumSucceeded;
			Result.CompilationOutputHash = HashCompilationOutput(CompilationOutput);
			Result.EnvironmentHash = HashEnvironmentWithoutFiles(*Environment);
			Result.Source = Environment->IncludeVirtualPathToContentsMap.Find(GeneratedSourcePath);
			if (Result.Source)
			{
				Result.SourceHash = HashString(*Result.Source);
			}
		}
		else
		{
			++Context.Counts.NumFailed;
		}

		WriteIndexLine(Context.IndexArchive, FString::Printf(TEXT("%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%.3f\n"),
			*ObjectPath, *ConfigName, Result.TranslatorName, GetResultName(Result),
			*LexToString(Result.CompilationOutputHash), *LexToString(Result.EnvironmentHash), *LexToString(Result.SourceHash), *LexToString(HashString(Result.ErrorText)),
			Result.TranslationSeconds * 1000.0));

		if (Context.Options.bFullText)
		{
			WriteTranslationText(Context.Options, BaseMaterial, Resource, ObjectPath, ConfigName, Result);
		}
	}

	/** Translates one material, or one landscape variant of it, for every config. */
	static void DumpMaterial(FDumpContext& Context, UMaterial& BaseMaterial, UMaterialInstance* Instance, const FString& ObjectPath, const FString& VariantName)
	{
		for (const FDumpConfig& Config : Context.Options.Configs)
		{
			DumpTranslation(Context, BaseMaterial, Instance, ObjectPath, Config, VariantName, /*bForceLegacy*/ false);
			if (Context.Options.bAlsoForceLegacy)
			{
				DumpTranslation(Context, BaseMaterial, Instance, ObjectPath, Config, VariantName, /*bForceLegacy*/ true);
			}
		}
	}

	/**
	 * The landscape layers one translation of a landscape material sees. A landscape component supplies them through
	 * an instance it generates, which is not an asset, so a material translated as an asset has every layer absent.
	 */
	struct FLandscapeVariant
	{
		FString Name;
		TArray<FStaticTerrainLayerWeightParameter> Layers;

		/** The blend mode override of a component with holes painted on an opaque material. */
		bool bMasked = false;
	};

	/** Lists the variants to translate a material with: none for a material without landscape layers. */
	static void GetLandscapeVariants(const UMaterialInterface& Material, TArray<FLandscapeVariant>& OutVariants)
	{
		const FMaterialCachedExpressionData& CachedData = Material.GetCachedExpressionData();
		if (!CachedData.EditorOnlyData)
		{
			return;
		}

		TArray<FName> LayerNames;
		for (const FName LayerName : CachedData.EditorOnlyData->LandscapeLayerNames)
		{
			if (!LayerName.IsNone())
			{
				LayerNames.AddUnique(LayerName);
			}
		}
		if (LayerNames.IsEmpty())
		{
			return;
		}
		LayerNames.Sort(FNameLexicalLess());

		// A weightmap texture holds four layers.
		FLandscapeVariant AllLayers;
		AllLayers.Name = TEXT("LandscapeAllLayers");
		for (int32 LayerIndex = 0; LayerIndex < LayerNames.Num(); ++LayerIndex)
		{
			AllLayers.Layers.Emplace(LayerNames[LayerIndex], LayerIndex / 4);
		}
		OutVariants.Add(AllLayers);

		if (IsOpaqueBlendMode(Material.GetBlendMode()))
		{
			FLandscapeVariant& Masked = OutVariants.Add_GetRef(AllLayers);
			Masked.Name = TEXT("LandscapeAllLayersMasked");
			Masked.bMasked = true;
		}

		for (const FName LayerName : LayerNames)
		{
			FLandscapeVariant& SingleLayer = OutVariants.AddDefaulted_GetRef();
			SingleLayer.Name = TEXT("LandscapeLayer.") + LayerName.ToString();
			SingleLayer.Layers.Emplace(LayerName, 0);
		}
	}

	/** Makes the instance a landscape component would generate for the variant, without compiling its shaders. */
	static UMaterialInstanceConstant* MakeLandscapeVariantInstance(UMaterialInterface& Parent, const FLandscapeVariant& Variant)
	{
		UMaterialInstanceConstant* Instance = NewObject<UMaterialInstanceConstant>(GetTransientPackage());
		Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(&Parent, /*RecacheShader*/ false);
		Instance->GetEditorOnlyData()->StaticParameters.TerrainLayerWeightParameters = Variant.Layers;
		if (Variant.bMasked)
		{
			Instance->BasePropertyOverrides.bOverride_BlendMode = true;
			Instance->BasePropertyOverrides.BlendMode = BLEND_Masked;
		}
		Instance->UpdateOverridableBaseProperties();
		return Instance;
	}

	/**
	 * Asks the asset registry for the materials and material instance constants under the content paths, or in all
	 * content. They are ordered by the base material their parents lead to and then by path, so that the ones a process
	 * translates one after another load the same base material and what it references.
	 */
	static void FindMaterials(const TArray<FString>& ContentPaths, TArray<FString>& OutObjectPaths)
	{
		const bool bAllContent = ContentPaths.Contains(TEXT("All"));

		IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
		if (bAllContent)
		{
			AssetRegistry.SearchAllAssets(/*bSynchronousSearch*/ true);
		}
		else
		{
			AssetRegistry.ScanPathsSynchronous(ContentPaths);
		}

		FARFilter Filter;
		Filter.bRecursivePaths = true;
		Filter.bRecursiveClasses = true;
		Filter.ClassPaths.Add(UMaterial::StaticClass()->GetClassPathName());
		Filter.ClassPaths.Add(UMaterialInstanceConstant::StaticClass()->GetClassPathName());
		if (!bAllContent)
		{
			for (const FString& ContentPath : ContentPaths)
			{
				Filter.PackagePaths.Add(FName(*ContentPath));
			}
		}

		TArray<FAssetData> Assets;
		AssetRegistry.GetAssets(Filter, Assets);

		TMap<FString, FString> ParentPaths;
		for (const FAssetData& AssetData : Assets)
		{
			FString ParentExportText;
			if (AssetData.GetTagValue(GET_MEMBER_NAME_CHECKED(UMaterialInstance, Parent), ParentExportText))
			{
				ParentPaths.Add(AssetData.GetObjectPathString(), FPackageName::ExportTextPathToObjectPath(ParentExportText));
			}
		}

		struct FOrderedPath
		{
			FString BasePath;
			FString ObjectPath;
		};
		TArray<FOrderedPath> OrderedPaths;
		OrderedPaths.Reserve(Assets.Num());
		for (const FAssetData& AssetData : Assets)
		{
			FOrderedPath& OrderedPath = OrderedPaths.AddDefaulted_GetRef();
			OrderedPath.ObjectPath = AssetData.GetObjectPathString();
			OrderedPath.BasePath = OrderedPath.ObjectPath;
			// Bounded because nothing stops saved parents from forming a cycle.
			const int32 MaxParents = 64;
			for (int32 NumParents = 0; NumParents < MaxParents; ++NumParents)
			{
				const FString* ParentPath = ParentPaths.Find(OrderedPath.BasePath);
				if (!ParentPath)
				{
					break;
				}
				OrderedPath.BasePath = *ParentPath;
			}
		}
		OrderedPaths.Sort([](const FOrderedPath& A, const FOrderedPath& B)
		{
			const int32 BaseOrder = A.BasePath.Compare(B.BasePath, ESearchCase::CaseSensitive);
			return BaseOrder != 0 ? BaseOrder < 0 : A.ObjectPath.Compare(B.ObjectPath, ESearchCase::CaseSensitive) < 0;
		});
		for (FOrderedPath& OrderedPath : OrderedPaths)
		{
			OutObjectPaths.Add(MoveTemp(OrderedPath.ObjectPath));
		}
	}

	/** Gives the object paths of the materials to process in the order to process them, from the list file or from the asset registry. */
	static bool GatherObjectPaths(const FDumpOptions& Options, TArray<FString>& OutObjectPaths)
	{
		if (Options.ListPath.IsEmpty())
		{
			FindMaterials(Options.ContentPaths, OutObjectPaths);
		}
		else
		{
			if (!FFileHelper::LoadFileToStringArray(OutObjectPaths, *Options.ListPath))
			{
				UE_LOGF(LogMaterialTranslationDump, Error, "Could not read the list file '%ls'.", *Options.ListPath);
				return false;
			}
			for (FString& ObjectPath : OutObjectPaths)
			{
				ObjectPath.TrimStartAndEndInline();
			}
			OutObjectPaths.RemoveAll([](const FString& ObjectPath) { return ObjectPath.IsEmpty(); });
		}
		return true;
	}

	/** Writes the sorted names of the mounted plugins, one per line. */
	static bool WriteMountedPlugins(const FString& Path)
	{
		TArray<FString> PluginNames;
		for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetDiscoveredPlugins())
		{
			// An enabled plugin that is loaded explicitly, as a game feature plugin is, may never be mounted.
			if (Plugin->IsMounted())
			{
				PluginNames.Add(Plugin->GetName());
			}
		}
		PluginNames.Sort();
		if (!FFileHelper::SaveStringArrayToFile(PluginNames, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			UE_LOGF(LogMaterialTranslationDump, Error, "Could not write '%ls'.", *Path);
			return false;
		}
		UE_LOGF(LogMaterialTranslationDump, Display, "Wrote the names of %d mounted plugins to '%ls'.", PluginNames.Num(), *Path);
		return true;
	}

	/**
	 * Scans into the asset registry a package and, recursively, its hard imports that the registry has no data for,
	 * and gives the imports that are not found, which includes the ones under a path that nothing is mounted at.
	 * A translation error lists a package's missing imports from the registry, which is empty in a commandlet that
	 * does not search assets at start.
	 *
	 * InOutCompletePackages is added to only when the root and all of its imports are found, so that a package that
	 * is not found is given again for every root that reaches it.
	 */
	static void GatherPackageImports(FName RootPackage, TSet<FName>& InOutCompletePackages, TArray<FName>& OutMissingPackages)
	{
		OutMissingPackages.Reset();

		IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
		TSet<FName> VisitedPackages;
		TArray<FName> Pending = { RootPackage };
		TArray<FName> Dependencies;
		while (!Pending.IsEmpty())
		{
			const FName Package = Pending.Pop(EAllowShrinking::No);
			if (InOutCompletePackages.Contains(Package))
			{
				continue;
			}
			bool bAlreadyVisited = false;
			VisitedPackages.Add(Package, &bAlreadyVisited);
			const FString PackageName = Package.ToString();
			if (bAlreadyVisited || FPackageName::IsScriptPackage(PackageName) || FPackageName::IsMemoryPackage(PackageName))
			{
				continue;
			}

			if (!AssetRegistry.GetAssetPackageDataCopy(Package).IsSet())
			{
				FString Filename;
				if (!FPackageName::DoesPackageExist(PackageName, &Filename))
				{
					if (Package == RootPackage)
					{
						// The material does not load, which its caller records. Its package is not complete either.
						return;
					}
					// Compiling Verse makes a Verse package, which has no file.
					if (!FPackageName::IsVersePackage(PackageName))
					{
						OutMissingPackages.Add(Package);
					}
					continue;
				}
				AssetRegistry.ScanFilesSynchronous({ Filename });
			}

			Dependencies.Reset();
			AssetRegistry.GetDependencies(Package, Dependencies, UE::AssetRegistry::EDependencyCategory::Package, UE::AssetRegistry::EDependencyQuery::Hard);
			Pending.Append(Dependencies);
		}

		if (OutMissingPackages.IsEmpty())
		{
			InOutCompletePackages.Append(VisitedPackages);
		}
	}

	/** Mounts the content of the plugin an object path is in, when nothing is mounted there yet. */
	static void MountPluginContentOf(const FString& ObjectPath)
	{
		int32 RootEnd = INDEX_NONE;
		if (!ObjectPath.StartsWith(TEXT("/")) || !FStringView(ObjectPath).RightChop(1).FindChar(TEXT('/'), RootEnd))
		{
			return;
		}
		const FString PluginName = ObjectPath.Mid(1, RootEnd);
		const FString MountRoot = TEXT("/") + PluginName + TEXT("/");
		if (FPackageName::MountPointExists(MountRoot))
		{
			return;
		}
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(PluginName);
		if (Plugin && Plugin->CanContainContent())
		{
			FPackageName::RegisterMountPoint(MountRoot, Plugin->GetContentDir());
		}
	}

	/**
	 * Loads one material and translates it and its landscape variants, or records that it did not load or that a
	 * package it imports is not found.
	 */
	static void DumpObjectPath(FDumpContext& Context, const FString& ObjectPath)
	{
		MountPluginContentOf(ObjectPath);

		TArray<FName> MissingPackages;
		GatherPackageImports(FName(*FPackageName::ObjectPathToPackageName(ObjectPath)), Context.CompletePackages, MissingPackages);
		if (!MissingPackages.IsEmpty())
		{
			// The material would load without the import and translate as something other than what was authored.
			++Context.Counts.NumMissingImport;
			WriteUntranslatedIndexRow(Context.IndexArchive, ObjectPath, TEXT("MissingImport"));
			UE_LOGF(LogMaterialTranslationDump, Warning, "'%ls' is not translated: %d of the packages it imports are not found, among them '%ls'.",
				*ObjectPath, MissingPackages.Num(), *MissingPackages[0].ToString());
			return;
		}

		UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, *ObjectPath);
		UMaterial* BaseMaterial = Material ? Material->GetMaterial() : nullptr;
		if (!BaseMaterial)
		{
			++Context.Counts.NumNotLoaded;
			WriteUntranslatedIndexRow(Context.IndexArchive, ObjectPath, TEXT("NotLoaded"));
			return;
		}

		DumpMaterial(Context, *BaseMaterial, Cast<UMaterialInstance>(Material), ObjectPath, FString());

		TArray<FLandscapeVariant> LandscapeVariants;
		GetLandscapeVariants(*Material, LandscapeVariants);
		for (const FLandscapeVariant& Variant : LandscapeVariants)
		{
			DumpMaterial(Context, *BaseMaterial, MakeLandscapeVariantInstance(*Material, Variant), ObjectPath, Variant.Name);
		}
	}

	/**
	 * Gets the index of a run that did not finish ready to continue: removes the last row if the run left it half
	 * written, and gives the materials the index has rows for and the material the run stopped on, if any.
	 */
	static bool PrepareResume(const FString& IndexPath, const FString& CurrentMaterialPath, TSet<FString>& OutDoneObjectPaths, FString& OutStoppedObjectPath)
	{
		TArray<uint8> IndexBytes;
		FFileHelper::LoadFileToArray(IndexBytes, *IndexPath);
		const int32 CompleteLength = IndexBytes.FindLast(static_cast<uint8>('\n')) + 1;
		if (CompleteLength != IndexBytes.Num())
		{
			IndexBytes.SetNum(CompleteLength);
			if (!FFileHelper::SaveArrayToFile(IndexBytes, *IndexPath))
			{
				UE_LOGF(LogMaterialTranslationDump, Error, "Could not write '%ls'.", *IndexPath);
				return false;
			}
		}

		TArray<FString> IndexLines;
		FFileHelper::LoadFileToStringArray(IndexLines, *IndexPath);
		for (const FString& Line : IndexLines)
		{
			FString ObjectPath;
			if (Line.Split(TEXT("\t"), &ObjectPath, nullptr))
			{
				OutDoneObjectPaths.Add(ObjectPath);
			}
		}

		if (FFileHelper::LoadFileToString(OutStoppedObjectPath, *CurrentMaterialPath))
		{
			OutStoppedObjectPath.TrimStartAndEndInline();
		}
		return true;
	}

	static const ANSICHAR* const BatchDoneMarker = "done\n";

	/**
	 * Takes a batch from the queue for this process. Gives the batch's file, to pass to FinishBatch, or nothing when
	 * the batch is done or belongs to another process.
	 *
	 * A batch's file is empty until a process takes the batch by writing its worker index to it, and the process
	 * keeps the file open until the batch is done. Only one process at a time can have a file open for writing, which
	 * is what keeps two from taking the same batch. A process that stops leaves its index in the file, so the batch
	 * stays its own for when it is started again and no other process repeats the material it stopped on.
	 */
	static TUniquePtr<IFileHandle> TakeBatch(const FDumpOptions& Options, int32 BatchIndex)
	{
		IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
		const FString BatchPath = Options.QueueDirectory / FString::FromInt(BatchIndex);
		TUniquePtr<IFileHandle> BatchFile(PlatformFile.OpenWrite(*BatchPath, /*bAppend*/ true, /*bAllowRead*/ true));
		if (!BatchFile)
		{
			return nullptr;
		}

		const FTCHARToUTF8 Owner(*FString::Printf(TEXT("%d\n"), Options.WorkerIndex));
		const int64 Size = BatchFile->Size();
		if (Size == 0)
		{
			BatchFile->Write(reinterpret_cast<const uint8*>(Owner.Get()), Owner.Length());
			BatchFile->Flush();
			return BatchFile;
		}

		// A file that holds exactly this process's index is a batch it took in a run that stopped.
		TArray<uint8> Contents;
		Contents.SetNumUninitialized(IntCastChecked<int32>(Size));
		const bool bOwnUnfinishedBatch = BatchFile->Seek(0) && BatchFile->Read(Contents.GetData(), Size)
			&& Size == Owner.Length() && FMemory::Memcmp(Contents.GetData(), Owner.Get(), Size) == 0;
		if (!bOwnUnfinishedBatch)
		{
			return nullptr;
		}
		BatchFile->SeekFromEnd(0);
		return BatchFile;
	}

	/** Marks a batch from the queue as done and lets go of its file. */
	static void FinishBatch(TUniquePtr<IFileHandle> BatchFile)
	{
		BatchFile->Write(reinterpret_cast<const uint8*>(BatchDoneMarker), FCStringAnsi::Strlen(BatchDoneMarker));
	}

	/** Returns the process exit code: 0 when the dump ran to the end. */
	static int32 DumpTranslations(const TCHAR* Params)
	{
		FDumpOptions Options;
		if (!ParseOptions(Params, Options))
		{
			UE_LOGF(LogMaterialTranslationDump, Error, "Usage: %ls", UsageText);
			return 1;
		}

		if (!GDynamicRHI)
		{
			UE_LOGF(LogMaterialTranslationDump, Error, "The process has no RHI, which building shader map ids needs. Under -fuel, add -ShaderEnvironment.");
			return 1;
		}

		if (!Options.WriteMountedPluginsPath.IsEmpty() && !WriteMountedPlugins(Options.WriteMountedPluginsPath))
		{
			return 1;
		}

		TArray<FString> ObjectPaths;
		if (!GatherObjectPaths(Options, ObjectPaths))
		{
			return 1;
		}

		if (!Options.WriteListPath.IsEmpty())
		{
			if (!FFileHelper::SaveStringArrayToFile(ObjectPaths, *Options.WriteListPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				UE_LOGF(LogMaterialTranslationDump, Error, "Could not write '%ls'.", *Options.WriteListPath);
				return 1;
			}
			UE_LOGF(LogMaterialTranslationDump, Display, "Complete. Wrote the object paths of %d materials to '%ls'.", ObjectPaths.Num(), *Options.WriteListPath);
			return 0;
		}

		const FString IndexPath = Options.OutputDirectory / FString::Printf(TEXT("index_%d.tsv"), Options.WorkerIndex);

		// The material being processed, so that a later run with -Resume knows which one this run stopped on.
		const FString CurrentMaterialPath = IndexPath + TEXT(".current");

		TSet<FString> DoneObjectPaths;
		FString StoppedObjectPath;
		const bool bContinueIndex = Options.bResume && IFileManager::Get().FileExists(*IndexPath);
		if (bContinueIndex && !PrepareResume(IndexPath, CurrentMaterialPath, DoneObjectPaths, StoppedObjectPath))
		{
			return 1;
		}

		const TUniquePtr<FArchive> IndexArchive(IFileManager::Get().CreateFileWriter(*IndexPath, bContinueIndex ? FILEWRITE_Append : 0));
		if (!IndexArchive)
		{
			UE_LOGF(LogMaterialTranslationDump, Error, "Could not write '%ls'.", *IndexPath);
			return 1;
		}
		if (!bContinueIndex)
		{
			WriteIndexLine(*IndexArchive, TEXT("Material\tConfig\tTranslator\tResult\tCompilationOutputHash\tEnvironmentHash\tSourceHash\tErrorsHash\tTranslationMilliseconds\n"));
		}
		if (!StoppedObjectPath.IsEmpty())
		{
			// Rows the stopped run wrote for this material stay; the row below marks the material as incomplete.
			WriteUntranslatedIndexRow(*IndexArchive, StoppedObjectPath, TEXT("HostCrash"));
			DoneObjectPaths.Add(StoppedObjectPath);
			UE_LOGF(LogMaterialTranslationDump, Warning, "The previous run stopped on '%ls', which is skipped.", *StoppedObjectPath);
		}
		// On disk before the first material starts, so that a run that stops there does not lose the header or the row.
		IndexArchive->Flush();

		FDumpContext Context{ Options, *IndexArchive };
		int32 NumProcessed = 0;
		int32 NumProcessedAtCollection = 0;
		const int32 NumBatches = FMath::DivideAndRoundUp(ObjectPaths.Num(), Options.BatchSize);
		const bool bTakeFromQueue = !Options.QueueDirectory.IsEmpty();
		for (int32 BatchIndex = 0; BatchIndex < NumBatches; ++BatchIndex)
		{
			TUniquePtr<IFileHandle> BatchFile;
			if (bTakeFromQueue)
			{
				BatchFile = TakeBatch(Options, BatchIndex);
				if (!BatchFile)
				{
					continue;
				}
			}

			const int32 BatchEnd = FMath::Min((BatchIndex + 1) * Options.BatchSize, ObjectPaths.Num());
			for (int32 PathIndex = BatchIndex * Options.BatchSize; PathIndex < BatchEnd; ++PathIndex)
			{
				const FString& ObjectPath = ObjectPaths[PathIndex];
				if (DoneObjectPaths.Contains(ObjectPath))
				{
					continue;
				}
				FFileHelper::SaveStringToFile(ObjectPath, *CurrentMaterialPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);

				DumpObjectPath(Context, ObjectPath);

				++NumProcessed;
				IndexArchive->Flush();
			}

			if (BatchFile)
			{
				FinishBatch(MoveTemp(BatchFile));
			}

			const int32 NumMaterialsPerCollection = 100;
			if (NumProcessed - NumProcessedAtCollection >= NumMaterialsPerCollection)
			{
				NumProcessedAtCollection = NumProcessed;
				UE_LOGF(LogMaterialTranslationDump, Display, "%d materials processed, at batch %d of %d.", NumProcessed, BatchIndex + 1, NumBatches);

				// The loaded materials and what they reference are not needed again. Assets are standalone objects,
				// which the editor's usual keep flags would hold on to.
				CollectGarbage(RF_NoFlags);
			}
		}

		IndexArchive->Close();
		IFileManager::Get().Delete(*CurrentMaterialPath);
		UE_LOGF(LogMaterialTranslationDump, Display, "Complete. %d materials, %d translations succeeded, %d failed, %d materials not loaded, %d materials with missing imports. Output in '%ls'.",
			NumProcessed, Context.Counts.NumSucceeded, Context.Counts.NumFailed, Context.Counts.NumNotLoaded, Context.Counts.NumMissingImport, *Options.OutputDirectory);

		// The material statistics hold the number of translations and the time they took, which nothing else writes to
		// the log of a commandlet. The dump script sums them over its workers.
		if (GShaderCompilerStats)
		{
			GShaderCompilerStats->WriteStatSummary();
		}
		return 0;
	}

	static FAutoConsoleCommand CmdDumpTranslations(
		TEXT("r.Material.Translator.DumpTranslations"),
		TEXT("Translates materials with the translation cache off and writes an index with one line per translation (result and hashes of the ")
		TEXT("compilation output, environment, generated source and errors) for comparing between builds. Also available as the MaterialTranslationDump commandlet.\n")
		TEXT("Usage: r.Material.Translator.DumpTranslations <options>; run it without options to list them."),
		FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
		{
			DumpTranslations(*FString::Join(Args, TEXT(" ")));
		}));
}

#endif // WITH_EDITOR

UMaterialTranslationDumpCommandlet::UMaterialTranslationDumpCommandlet(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
}

int32 UMaterialTranslationDumpCommandlet::Main(const FString& Params)
{
#if WITH_EDITOR
	return UE::MaterialTranslationDump::Private::DumpTranslations(*Params);
#else
	return 1;
#endif
}
