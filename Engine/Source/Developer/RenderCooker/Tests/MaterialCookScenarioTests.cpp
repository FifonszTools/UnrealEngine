// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The material cook, in the cooker process without Engine. One scenario follows a material from its graph to a cooked
// package. Each section covers a part of the cook that runs without Engine; the expression graph, the cached expression
// data, translation, the material shader compile and the cooked package join it as they move below Engine.

#if WITH_LOW_LEVEL_TESTS && WITH_EDITOR

#include "Cooker/CookDependency.h"
#include "Cooker/CookEvents.h"
#include "HAL/IConsoleManager.h"
#include "Hash/Blake3.h"
#include "MaterialCachedData.h"
#include "MaterialCookFixture.h"
#include "MaterialExpressionCookTestTypes.h"
#include "Materials/IMaterialCookHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialCachedDataAnalysis.h"
#include "Materials/MaterialDefaultPaths.h"
#include "Materials/MaterialEditorBuildData.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionComment.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionEditorOnlyData.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterfaceEditorEvents.h"
#include "Materials/MaterialShaderMapBuild.h"
#include "Materials/MaterialStaticSwitchBranchOverrideRegistry.h"
#include "MaterialShared.h"
#include "Misc/OutputDevice.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "RenderCookerTestShaders.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "ShaderCompilerCore.h"
#include "TestHarness.h"
#include "UObject/CoreRedirects.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"

namespace UE::Cook::Tests
{
namespace
{

// Collects the warning and error lines logged while it lives.
class FLogLines final : public FOutputDevice
{
public:
	FLogLines()
	{
		// Lines queued before it lives belong to earlier work.
		GLog->FlushThreadedLogs();
		GLog->AddOutputDevice(this);
	}

	virtual ~FLogLines() override
	{
		GLog->RemoveOutputDevice(this);
	}

	virtual void Serialize(const TCHAR* Text, ELogVerbosity::Type Verbosity, const FName& Category) override
	{
		const ELogVerbosity::Type Level = ELogVerbosity::Type(Verbosity & ELogVerbosity::VerbosityMask);
		if (Level == ELogVerbosity::Error || Level == ELogVerbosity::Warning)
		{
			FScopeLock Lock(&Mutex);
			Lines.Emplace(Level, Text);
		}
	}

	virtual bool CanBeUsedOnAnyThread() const override
	{
		return true;
	}

	// The lines logged at Level
	TArray<FString> Get(ELogVerbosity::Type Level) const
	{
		GLog->FlushThreadedLogs();
		FScopeLock Lock(&Mutex);
		TArray<FString> Result;
		for (const TPair<ELogVerbosity::Type, FString>& Line : Lines)
		{
			if (Line.Key == Level)
			{
				Result.Add(Line.Value);
			}
		}
		return Result;
	}

private:
	mutable FCriticalSection Mutex;
	TArray<TPair<ELogVerbosity::Type, FString>> Lines;
};

} // namespace

TEST_CASE("RenderCooker::MaterialCook::A material goes from graph to cooked package", "[RenderCooker][Materials]")
{
	FMaterialCookFixture Fixture;

	// The cooker of a layer 1 game names no default material, so a new material loads none: a default would need /Engine
	// content and Engine to load it.
	for (int32 Domain = 0; Domain < MD_MAX; ++Domain)
	{
		CHECK(UE::Materials::ResolveDefaultMaterialPath(EMaterialDomain(Domain)).IsEmpty());
	}

	UPackage* Package = Fixture.NewPackage(TEXT("M_Test"));
	UMaterial* Material = Fixture.NewAsset<UMaterial>(*Package, TEXT("M_Test"));
	REQUIRE(Material);

	SECTION("A runtime instance of the material overrides its parameters")
	{
		UMaterialInstanceDynamic* Instance = UMaterialInstanceDynamic::Create(Material, Package);
		REQUIRE(Instance);
		CHECK(Instance->Parent == Material);

		Instance->SetScalarParameterValue(TEXT("Brightness"), 2.0f);
		Instance->SetVectorParameterValue(TEXT("Tint"), FLinearColor::Red);
		REQUIRE(Instance->ScalarParameterValues.Num() == 1);
		CHECK(Instance->ScalarParameterValues[0].ParameterInfo.Name == TEXT("Brightness"));
		CHECK(Instance->ScalarParameterValues[0].ParameterValue == 2.0f);
		REQUIRE(Instance->VectorParameterValues.Num() == 1);
		CHECK(Instance->VectorParameterValues[0].ParameterInfo.Name == TEXT("Tint"));
		CHECK(Instance->VectorParameterValues[0].ParameterValue == FLinearColor::Red);
	}

	SECTION("The cook host serves a material that has no cooked resources")
	{
		UE::Materials::IMaterialCookHost& Host = UE::Materials::GetMaterialCookHost();

		TArray<const FMaterialResource*, TInlineAllocator<4>> Resources;
		Host.GetCookedCacheMaterialResources(*Material, Resources);
		CHECK(Resources.IsEmpty());
		CHECK_FALSE(Host.Material_IsCachedCookedPlatformDataLoaded(*Material, nullptr));

		// The inline shader maps of a cook: only their count, zero, is written, and reading it back loads none.
		TArray<uint8> Bytes;
		TArray<FMaterialResource> Loaded;
		FMemoryWriter Writer(Bytes);
		Host.SerializeInlineShaderMapsForCook(*Material, Writer, Loaded);
		CHECK(Bytes.Num() == sizeof(int32));

		FMemoryReader Reader(Bytes);
		Host.SerializeInlineShaderMapsForCook(*Material, Reader, Loaded);
		CHECK(Loaded.IsEmpty());
		CHECK(Reader.Tell() == Bytes.Num());

		Host.Material_ClearAllCachedCookedPlatformData(*Material);
	}

	SECTION("The editor-only data of materials and functions is MaterialBuild's, at its Engine paths")
	{
		UMaterialEditorOnlyData* EditorOnlyData = Material->GetEditorOnlyData();
		REQUIRE(EditorOnlyData);
		CHECK(EditorOnlyData->GetOuter() == Material);
		CHECK(EditorOnlyData->GetClass()->GetPathName() == TEXT("/Script/Engine.MaterialEditorOnlyData"));
		CHECK(EditorOnlyData->GetClass()->HasAnyClassFlags(CLASS_Optional));
		CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.ParameterGroupData")) == FParameterGroupData::StaticStruct());
		CHECK(UMaterialFunctionEditorOnlyData::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialFunctionEditorOnlyData"));
	}

	SECTION("The custom output base is MaterialBuild's, at its Engine path")
	{
		// The translation reads a material's custom outputs through this base; Engine's output expressions derive from it.
		UClass* CustomOutputClass = FindObject<UClass>(nullptr, TEXT("/Script/Engine.MaterialExpressionCustomOutput"));
		REQUIRE(CustomOutputClass == UMaterialExpressionCustomOutput::StaticClass());
		CHECK(CustomOutputClass->HasAllClassFlags(CLASS_Abstract | CLASS_Optional));
		UMaterialExpressionCustomOutput* Default = GetMutableDefault<UMaterialExpressionCustomOutput>();
		CHECK(Default->GetNumOutputs() == 1);
		CHECK(Default->GetShaderFrequency(0) == SF_Pixel);
	}

	SECTION("A material function saves and loads as an empty graph")
	{
		// A function without expressions: its own properties make the round trip.
		UPackage* FunctionPackage = Fixture.NewPackage(TEXT("MF_Test"));
		UMaterialFunction* Function = Fixture.NewAsset<UMaterialFunction>(*FunctionPackage, TEXT("MF_Test"));
		Function->UserExposedCaption = TEXT("Cube shade");
		Function->bExposeToLibrary = true;
		Function->LibraryCategoriesText = { FText::FromString(TEXT("Layer1")) };

		UMaterialFunction* Loaded = Fixture.SaveAndReload<UMaterialFunction>(*FunctionPackage, TEXT("MF_Test"));
		REQUIRE(Loaded);
		CHECK(Loaded->GetUserExposedCaption() == TEXT("Cube shade"));
		CHECK(Loaded->bExposeToLibrary);
		REQUIRE(Loaded->LibraryCategoriesText.Num() == 1);
		CHECK(Loaded->LibraryCategoriesText[0].ToString() == TEXT("Layer1"));
		CHECK(Loaded->GetExpressions().IsEmpty());
		CHECK(Loaded->GetBaseFunction() == Loaded);
	}

	SECTION("A material function's expressions save and load without Engine")
	{
		// MaterialBuild has the expression base and its IO structs at their /Script/Engine paths
		UClass* ExpressionClass = FindObject<UClass>(nullptr, TEXT("/Script/Engine.MaterialExpression"));
		REQUIRE(ExpressionClass == UMaterialExpression::StaticClass());
		CHECK(ExpressionClass->HasAnyClassFlags(CLASS_Optional));
		CHECK(FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.ExpressionInput")) != nullptr);
		CHECK(UMaterialExpressionCookTestExpression::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionCookTestExpression"));

		// The function's editor-only data lists the expressions; they are also found by name to check the list after the load.
		// Function is left unset: PostLoad sets it from the outer.
		UPackage* FunctionPackage = Fixture.NewPackage(TEXT("MF_Expressions"));
		UMaterialFunction* Function = Fixture.NewAsset<UMaterialFunction>(*FunctionPackage, TEXT("MF_Expressions"));
		UMaterialExpressionCookTestExpression* Source = NewObject<UMaterialExpressionCookTestExpression>(Function, TEXT("Source"));
		UMaterialExpressionCookTestExpression* Target = NewObject<UMaterialExpressionCookTestExpression>(Function, TEXT("Target"));
		UMaterialExpressionComment* Comment = NewObject<UMaterialExpressionComment>(Function, TEXT("Comment"));
		Target->A.Connect(0, Source);
		Target->A.SetMask(1, 1, 0, 1, 0);
		Target->Desc = TEXT("Shade");
		Target->Precision = EMaterialExpressionPrecision::Half;
		const FGuid TargetGuid = Target->MaterialExpressionGuid = FGuid::NewGuid();
		Comment->Text = TEXT("Cube faces");
		UMaterialFunctionEditorOnlyData* EditorOnlyData = Function->GetEditorOnlyData();
		REQUIRE(EditorOnlyData);
		EditorOnlyData->ExpressionCollection.Expressions = { Source, Target };
		EditorOnlyData->ExpressionCollection.EditorComments = { Comment };

		UMaterialFunction* Loaded = Fixture.SaveAndReload<UMaterialFunction>(*FunctionPackage, TEXT("MF_Expressions"));
		REQUIRE(Loaded);
		UMaterialExpressionCookTestExpression* LoadedSource = FindObject<UMaterialExpressionCookTestExpression>(Loaded, TEXT("Source"));
		UMaterialExpressionCookTestExpression* LoadedTarget = FindObject<UMaterialExpressionCookTestExpression>(Loaded, TEXT("Target"));
		UMaterialExpressionComment* LoadedComment = FindObject<UMaterialExpressionComment>(Loaded, TEXT("Comment"));
		REQUIRE(LoadedSource);
		REQUIRE(LoadedTarget);
		REQUIRE(LoadedComment);
		CHECK(LoadedTarget->A.Expression == LoadedSource);
		CHECK(LoadedTarget->A.OutputIndex == 0);
		CHECK(LoadedTarget->A.Mask == 1);
		CHECK(LoadedTarget->A.MaskR == 1);
		CHECK(LoadedTarget->A.MaskG == 0);
		CHECK(LoadedTarget->A.MaskB == 1);
		CHECK(LoadedTarget->A.MaskA == 0);
		CHECK(LoadedTarget->B.Expression == nullptr);
		CHECK(LoadedTarget->Desc == TEXT("Shade"));
		CHECK(LoadedTarget->Precision == EMaterialExpressionPrecision::Half);
		CHECK(LoadedTarget->MaterialExpressionGuid == TargetGuid);
		CHECK(LoadedTarget->Function == Loaded);
		CHECK(LoadedComment->Text == TEXT("Cube faces"));
		const UMaterialFunctionEditorOnlyData* LoadedEditorOnlyData = Loaded->GetEditorOnlyData();
		REQUIRE(LoadedEditorOnlyData);
		CHECK(LoadedEditorOnlyData->ExpressionCollection.Expressions == TArray<TObjectPtr<UMaterialExpression>>{ LoadedSource, LoadedTarget });
		CHECK(LoadedEditorOnlyData->ExpressionCollection.EditorComments == TArray<TObjectPtr<UMaterialExpressionComment>>{ LoadedComment });

		// The function lists the same expressions through the editor-only data host, which MaterialBuild installs without Engine.
		const TConstArrayView<TObjectPtr<UMaterialExpression>> LoadedExpressions = Loaded->GetExpressions();
		REQUIRE(LoadedExpressions.Num() == 2);
		CHECK(LoadedExpressions[0] == LoadedSource);
		CHECK(LoadedExpressions[1] == LoadedTarget);
	}

	SECTION("A material's graph analyzes into cached expression data without Engine")
	{
		UMaterialExpressionCookTestParameter* Brightness = NewObject<UMaterialExpressionCookTestParameter>(Material);
		Brightness->ParameterName = TEXT("Brightness");
		Brightness->DefaultValue = 2.0f;
		const FGuid BrightnessGuid = Brightness->MaterialExpressionGuid = FGuid::NewGuid();
		UMaterialExpressionCookTestExpression* Plain = NewObject<UMaterialExpressionCookTestExpression>(Material);
		UMaterialExpressionCookTestAnalyzedChild* Analyzed = NewObject<UMaterialExpressionCookTestAnalyzedChild>(Material);
		const TArray<TObjectPtr<UMaterialExpression>> Expressions = { Brightness, Plain, Analyzed };

		FMaterialCachedExpressionData CachedData;
		REQUIRE(CachedData.EditorOnlyData);
		UE::MaterialBuild::AnalyzeMaterialCachedExpressionData(CachedData, Expressions, nullptr);
		UE::MaterialBuild::ValidateMaterialCachedExpressionData(CachedData, *Material);

		// The parameter expression's value and id, and the parameter the analyzed class declares. The plain expression adds none.
		const FMaterialCachedParameterEntry& Scalars = CachedData.GetParameterTypeEntry(EMaterialParameterType::Scalar);
		REQUIRE(Scalars.ParameterInfoSet.Num() == 2);
		const int32 BrightnessIndex = Scalars.ParameterInfoSet.FindId(FMaterialParameterInfo(TEXT("Brightness"))).AsInteger();
		const int32 DeclaredIndex = Scalars.ParameterInfoSet.FindId(FMaterialParameterInfo(TEXT("Declared"))).AsInteger();
		REQUIRE(BrightnessIndex != INDEX_NONE);
		REQUIRE(DeclaredIndex != INDEX_NONE);
		CHECK(CachedData.ScalarValues[BrightnessIndex] == 2.0f);
		CHECK(CachedData.ScalarValues[DeclaredIndex] == 1.5f);
		CHECK(CachedData.EditorOnlyData->EditorEntries[(int32)EMaterialParameterType::Scalar].EditorInfo[BrightnessIndex].ExpressionGuid == BrightnessGuid);

		// The subclass's analysis runs after its base class's, once per expression.
		CHECK(CachedData.DynamicParameterNames == TArray<FName>{ TEXT("Analyzed"), TEXT("AnalyzedChild") });

		// No material cache output, and without Engine no host tells of vertex data reads.
		CHECK_FALSE(CachedData.bHasMaterialCacheOutput);
		CHECK_FALSE(CachedData.bMaterialCacheHasNonUVDerivedExpression);
	}

	SECTION("A material loads and builds its cached expression data without Engine")
	{
		// A parameter wired into base color. The load runs MaterialBuild's editor events, which rebuild the cached
		// expression data from the loaded graph.
		UMaterialExpressionCookTestParameter* Brightness = NewObject<UMaterialExpressionCookTestParameter>(Material, TEXT("Brightness"));
		Brightness->ParameterName = TEXT("Brightness");
		Brightness->DefaultValue = 3.0f;
		Brightness->Material = Material;
		UMaterialEditorOnlyData* EditorOnlyData = Material->GetEditorOnlyData();
		REQUIRE(EditorOnlyData);
		EditorOnlyData->ExpressionCollection.Expressions = { Brightness };
		EditorOnlyData->BaseColor.Connect(0, Brightness);

		UMaterial* Loaded = Fixture.SaveAndReload<UMaterial>(*Package, TEXT("M_Test"));
		REQUIRE(Loaded);
		UMaterialExpressionCookTestParameter* LoadedBrightness = FindObject<UMaterialExpressionCookTestParameter>(Loaded, TEXT("Brightness"));
		REQUIRE(LoadedBrightness);
		CHECK(LoadedBrightness->Material == Loaded);
		const UMaterialEditorOnlyData* LoadedEditorOnlyData = Loaded->GetEditorOnlyData();
		REQUIRE(LoadedEditorOnlyData);
		CHECK(LoadedEditorOnlyData->BaseColor.Expression == LoadedBrightness);

		const FMaterialCachedExpressionData& CachedData = Loaded->GetCachedExpressionData();
		REQUIRE(CachedData.EditorOnlyData);
		CHECK(LoadedEditorOnlyData->CachedExpressionData == CachedData.EditorOnlyData);
		CHECK(CachedData.IsPropertyConnected(MP_BaseColor));
		CHECK_FALSE(CachedData.IsPropertyConnected(MP_Normal));
		const FMaterialCachedParameterEntry& Scalars = CachedData.GetParameterTypeEntry(EMaterialParameterType::Scalar);
		REQUIRE(Scalars.ParameterInfoSet.Num() == 1);
		const int32 BrightnessIndex = Scalars.ParameterInfoSet.FindId(FMaterialParameterInfo(TEXT("Brightness"))).AsInteger();
		REQUIRE(BrightnessIndex != INDEX_NONE);
		CHECK(CachedData.ScalarValues[BrightnessIndex] == 3.0f);
		// The graph samples no texture.
		CHECK(CachedData.EditorOnlyData->EditorReferencedDefaultTextures.IsEmpty());
	}

	SECTION("A material and its instance build and check cached expression data without Engine")
	{
		// An instance that overrides the layers analyzes its base material's graph, here with no layers to override.
		UMaterialExpressionCookTestParameter* Brightness = NewObject<UMaterialExpressionCookTestParameter>(Material, TEXT("Brightness"));
		Brightness->ParameterName = TEXT("Brightness");
		Brightness->DefaultValue = 4.0f;
		UMaterialEditorOnlyData* EditorOnlyData = Material->GetEditorOnlyData();
		REQUIRE(EditorOnlyData);
		EditorOnlyData->ExpressionCollection.Expressions = { Brightness };
		EditorOnlyData->BaseColor.Connect(0, Brightness);

		FMaterialCachedExpressionData CachedData;
		REQUIRE(CachedData.EditorOnlyData);
		Material->GetPartial<FMaterialInterfaceEditorEvents>().AnalyzeCachedExpressionData(CachedData, nullptr);
		CHECK(CachedData.IsPropertyConnected(MP_BaseColor));
		const FMaterialCachedParameterEntry& Scalars = CachedData.GetParameterTypeEntry(EMaterialParameterType::Scalar);
		REQUIRE(Scalars.ParameterInfoSet.Num() == 1);
		const int32 BrightnessIndex = Scalars.ParameterInfoSet.FindId(FMaterialParameterInfo(TEXT("Brightness"))).AsInteger();
		REQUIRE(BrightnessIndex != INDEX_NONE);
		CHECK(CachedData.ScalarValues[BrightnessIndex] == 4.0f);

		// The cook checks the cached data of materials and instances before saving it. Where shaders can compile, the check
		// drops the include paths that name no shader source file; it sorts the rest. The defaults would leave them as added.
		UMaterialInstanceConstant* Instance = Fixture.NewAsset<UMaterialInstanceConstant>(*Fixture.NewPackage(TEXT("MI_Test")), TEXT("MI_Test"));
		REQUIRE(Instance);
		Instance->Parent = Material;
		const FString Existing = TEXT("/Engine/Public/Platform.ush");
		const FString Missing = TEXT("/Engine/Private/CookTestMissing.ush");
		const bool bDropsMissing = !FPlatformProperties::RequiresCookedData() && AllowShaderCompiling();
		const TArray<FString> Expected = bDropsMissing ? TArray<FString>{ Existing } : TArray<FString>{ Missing, Existing };
		for (UMaterialInterface* Owner : TArray<UMaterialInterface*>{ Material, Instance })
		{
			TSet<FString>& IncludePaths = CachedData.EditorOnlyData->ExpressionIncludeFilePaths;
			IncludePaths = { Existing, Missing };
			Owner->GetPartial<FMaterialInterfaceEditorEvents>().ValidateCachedExpressionData(CachedData);
			CHECK(IncludePaths.Array() == Expected);
		}
	}

	SECTION("A material's shader map id carries its build data without Engine")
	{
		// A texture stand-in and a static switch parameter. The load builds the cached expression data, which lists the
		// switch among the material's static parameters. Only the MIR translator lets an override make a switch dynamic.
		UMaterialExpressionCookTestTextureState* TextureState = NewObject<UMaterialExpressionCookTestTextureState>(Material, TEXT("TextureState"));
		TextureState->TextureStateHash = 0x1234;
		UMaterialExpressionCookTestStaticSwitch* Switch = NewObject<UMaterialExpressionCookTestStaticSwitch>(Material, TEXT("Switch"));
		Switch->ParameterName = TEXT("Switch");
		UMaterialEditorOnlyData* EditorOnlyData = Material->GetEditorOnlyData();
		REQUIRE(EditorOnlyData);
		EditorOnlyData->ExpressionCollection.Expressions = { TextureState, Switch };
		EditorOnlyData->BaseColor.Connect(0, TextureState);
		EditorOnlyData->EmissiveColor.Connect(0, Switch);
		Material->bMaterialTranslatorProfileOverridden = true;
		Material->MaterialTranslatorProfile = EMaterialTranslatorProfile::Standard;

		UMaterial* Loaded = Fixture.SaveAndReload<UMaterial>(*Package, TEXT("M_Test"));
		REQUIRE(Loaded);
		UMaterialExpressionCookTestTextureState* LoadedTextureState = FindObject<UMaterialExpressionCookTestTextureState>(Loaded, TEXT("TextureState"));
		REQUIRE(LoadedTextureState);
		CHECK(LoadedTextureState->TextureStateHash == 0x1234);

		// The id of the material's own resource, without the inputs every material shares.
		FMaterialResource Resource;
		Resource.SetMaterial(Loaded, nullptr, SP_PCD3D_SM6);
		auto BuildId = [&Resource]()
		{
			FMaterialShaderMapId Id;
			Resource.BuildShaderMapId(Id, nullptr, EMaterialKeyInclude((uint32)EMaterialKeyInclude::SourceAndMaterialState | (uint32)EMaterialKeyInclude::UObjectData));
			return Id;
		};
		auto HasSwitch = [](const FMaterialShaderMapId& Id)
		{
			return Id.GetStaticSwitchParameters().ContainsByPredicate([](const FStaticSwitchParameter& Parameter) { return Parameter.ParameterInfo.Name == TEXT("Switch"); });
		};

		// The texture state of the expressions goes into the id only while r.Material.TextureStateInShaderMapHash is on (its
		// default); the read-only setting comes from startup configuration.
		IConsoleVariable* TextureStateCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Material.TextureStateInShaderMapHash"));
		REQUIRE(TextureStateCVar);
		const uint64 ExpectedTextureStateHash = TextureStateCVar->GetBool() ? 0x1234 : 0;
		const FMaterialShaderMapId WithTextureState = BuildId();
		LoadedTextureState->TextureStateHash = 0;
		const FMaterialShaderMapId WithoutTextureState = BuildId();
		CHECK(WithTextureState.TextureReferencesHash - WithoutTextureState.TextureReferencesHash == ExpectedTextureStateHash);

		// The switch is a static parameter of the id until an override makes it dynamic on every platform.
		CHECK(WithTextureState.bUsingNewHLSLGenerator);
		CHECK(HasSwitch(WithTextureState));
		FMaterialStaticSwitchBranchOverride ForceDynamic;
		ForceDynamic.ParameterName = TEXT("Switch");
		ForceDynamic.Override = EMaterialStaticSwitchBranchOverride::ForceDynamic;
		UMaterialStaticSwitchBranchOverrideRegistry::SetTransientOverrides(*Loaded, { ForceDynamic });
		ON_SCOPE_EXIT { UMaterialStaticSwitchBranchOverrideRegistry::ClearTransientOverrides(*Loaded); };
		CHECK_FALSE(HasSwitch(BuildId()));
	}

	SECTION("The cook records a material's cook dependencies without Engine")
	{
		UE::Materials::IMaterialCookHost& Host = UE::Materials::GetMaterialCookHost();
		const ITargetPlatform* TargetPlatform = GetTestTargetPlatform();
		REQUIRE(TargetPlatform);

		// A material and its instance each depend on their shader map keys, through MaterialBuild's hash function, also
		// before they have cooked resources.
		auto HasShaderMapKeyDependency = [](const FObjectSaveContextData& SaveContext)
		{
			const TArray<FCookDependency>* LoadDependencies = SaveContext.BuildResultDependencies.Find(BuildResult::NAME_Load);
			return LoadDependencies && LoadDependencies->ContainsByPredicate([](const FCookDependency& Dependency)
			{
				return Dependency.GetFunctionName() == TEXT("HashMaterialDependenciesForCook");
			});
		};
		UMaterialInstanceConstant* Instance = Fixture.NewAsset<UMaterialInstanceConstant>(*Fixture.NewPackage(TEXT("MI_Dependencies")), TEXT("MI_Dependencies"));
		REQUIRE(Instance);
		Instance->Parent = Material;

		FObjectSaveContextData MaterialSaveContext(Package, TargetPlatform, TEXT(""), SAVE_None);
		FCookEventContext MaterialCookContext(MaterialSaveContext);
		Host.Material_OnCookEvent(*Material, ECookEvent::PlatformCookDependencies, MaterialCookContext);
		CHECK(HasShaderMapKeyDependency(MaterialSaveContext));

		FObjectSaveContextData InstanceSaveContext(Instance->GetPackage(), TargetPlatform, TEXT(""), SAVE_None);
		FCookEventContext InstanceCookContext(InstanceSaveContext);
		Host.MaterialInstance_OnCookEvent(*Instance, ECookEvent::PlatformCookDependencies, InstanceCookContext);
		CHECK(HasShaderMapKeyDependency(InstanceSaveContext));

		// The class schema of every material takes MaterialBuild's class-wide cook dependencies.
		auto HashClassSchema = [](TFunctionRef<void(FAppendToClassSchemaContext&)> Append)
		{
			FBlake3 Hasher;
			FAppendToClassSchemaContext Context(&Hasher);
			Append(Context);
			return Hasher.Finalize();
		};
		const FBlake3Hash HostHash = HashClassSchema([&Host](FAppendToClassSchemaContext& Context) { Host.HashMaterialStaticClassDependenciesForCook(Context); });
		CHECK(HostHash == HashClassSchema([](FAppendToClassSchemaContext& Context) { UE::MaterialInterface::Private::HashMaterialStaticClassDependenciesForCook(Context); }));
		CHECK(HostHash != HashClassSchema([](FAppendToClassSchemaContext&) {}));
	}

	SECTION("A material that dropped an expression on load warns and cooks without it")
	{
		UE::Materials::IMaterialCookHost& Host = UE::Materials::GetMaterialCookHost();
		const ITargetPlatform* TargetPlatform = GetTestTargetPlatform();
		REQUIRE(TargetPlatform);

		// While the redirect is in place, the test expression class names a class that doesn't exist, as an Engine expression
		// class does in a cooker without Engine: the load drops each expression of it.
		const FString RedirectSource = TEXT("MaterialCookScenarioTests");
		const TArray<FCoreRedirect> MissingClass = { FCoreRedirect(ECoreRedirectFlags::Type_Class,
			UMaterialExpressionCookTestExpression::StaticClass()->GetPathName(), TEXT("/Script/Engine.MaterialExpressionCookTestMissing")) };

		UMaterialExpressionCookTestParameter* Brightness = NewObject<UMaterialExpressionCookTestParameter>(Material, TEXT("Brightness"));
		Brightness->ParameterName = TEXT("Brightness");
		UMaterialExpressionCookTestExpression* Lost = NewObject<UMaterialExpressionCookTestExpression>(Material, TEXT("Lost"));
		UMaterialEditorOnlyData* EditorOnlyData = Material->GetEditorOnlyData();
		REQUIRE(EditorOnlyData);
		EditorOnlyData->ExpressionCollection.Expressions = { Brightness, Lost };
		EditorOnlyData->BaseColor.Connect(0, Lost);
		EditorOnlyData->Roughness.Connect(0, Brightness);

		UMaterial* Loaded = nullptr;
		{
			FLogLines Log;
			FCoreRedirects::AddRedirectList(MissingClass, RedirectSource);
			ON_SCOPE_EXIT { FCoreRedirects::RemoveRedirectList(MissingClass, RedirectSource); };
			Loaded = Fixture.SaveAndReload<UMaterial>(*Package, TEXT("M_Test"));
			REQUIRE(Loaded);

			// The load warns, naming the material, and logs no error.
			const FString MaterialName = Loaded->GetFullName();
			const bool bWarned = Log.Get(ELogVerbosity::Warning).ContainsByPredicate([&MaterialName](const FString& Line)
			{
				return Line.Contains(MaterialName) && Line.Contains(TEXT("dropped 1 expression(s) on load"));
			});
			INFO(TCHAR_TO_UTF8(*FString::Join(Log.Get(ELogVerbosity::Warning), TEXT("\n"))));
			CHECK(bWarned);
			INFO(TCHAR_TO_UTF8(*FString::Join(Log.Get(ELogVerbosity::Error), TEXT("\n"))));
			CHECK(Log.Get(ELogVerbosity::Error).IsEmpty());
		}

		// The dropped node leaves the graph, and the input it fed reads as unconnected in the cached data the cook compiles from.
		// The rest of the graph stays.
		CHECK(Loaded->GetPartial<FMaterialBuildData>().GetExpressions().Num() == 1);
		const UMaterialEditorOnlyData* LoadedEditorOnlyData = Loaded->GetEditorOnlyData();
		REQUIRE(LoadedEditorOnlyData);
		CHECK(LoadedEditorOnlyData->BaseColor.Expression == nullptr);
		CHECK(LoadedEditorOnlyData->Roughness.Expression == FindObject<UMaterialExpressionCookTestParameter>(Loaded, TEXT("Brightness")));
		const FMaterialCachedExpressionData& CachedData = Loaded->GetCachedExpressionData();
		CHECK_FALSE(CachedData.IsPropertyConnected(MP_BaseColor));
		CHECK(CachedData.IsPropertyConnected(MP_Roughness));

		// The cook starts compiling the material as it is, without an error.
		FLogLines CookLog;
		Host.Material_BeginCacheForCookedPlatformData(*Loaded, TargetPlatform);
		CHECK(CookLog.Get(ELogVerbosity::Error).IsEmpty());
		TArray<const FMaterialResource*, TInlineAllocator<4>> Resources;
		Host.GetCookedCacheMaterialResources(*Loaded, Resources);
		CHECK_FALSE(Resources.IsEmpty());
		Host.Material_ClearAllCachedCookedPlatformData(*Loaded);
	}
}

} // namespace UE::Cook::Tests

#endif // WITH_LOW_LEVEL_TESTS && WITH_EDITOR
