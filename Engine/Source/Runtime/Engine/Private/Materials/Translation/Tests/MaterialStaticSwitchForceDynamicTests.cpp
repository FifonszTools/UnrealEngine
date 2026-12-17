// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "AssetRegistry/AssetRegistryModule.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceConstantBuildData.h"
#include "MaterialShared.h"
#include "Materials/Translation/MaterialModuleData.h"
#include "Materials/Translation/MaterialTranslator.h"
#include "Materials/Translation/MaterialUniforms.h"
#include "MIR/MIRModule.h"
#include "MIR/MIRValues.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionStaticSwitchParameter.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInsights.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInstanceBuildData.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialShaderMapKey.h"
#include "Materials/MaterialStaticSwitchBranchOverrideRegistry.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "RHIShaderPlatform.h"
#include "StaticParameterSet.h"
#include "UObject/CoreRedirects.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"

namespace MaterialStaticSwitchForceDynamicTests
{
	static const FName TestSwitchName("TestSwitch");

	struct FTestMaterial
	{
		TStrongObjectPtr<UMaterial> Material;
		UMaterialExpressionStaticSwitchParameter* Switch = nullptr;
	};

	template<typename ExpressionType>
	static ExpressionType* AddExpression(UMaterial& Material)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&Material);
		Material.GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Expression);
		Expression->Material = &Material;
		return Expression;
	}

	/** Builds BaseColor = TestSwitch ? VertexColor * Constant : Constant on a transient material. */
	static FTestMaterial CreateTestMaterial(bool bUseNewTranslator)
	{
		FTestMaterial Result;
		Result.Material.Reset(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		UMaterial& Material = *Result.Material;
		Material.bMaterialTranslatorProfileOverridden = true;
		Material.MaterialTranslatorProfile = bUseNewTranslator ? EMaterialTranslatorProfile::Compatibility : EMaterialTranslatorProfile::Legacy;

		UMaterialExpressionVertexColor* VertexColor = AddExpression<UMaterialExpressionVertexColor>(Material);
		UMaterialExpressionConstant3Vector* Constant = AddExpression<UMaterialExpressionConstant3Vector>(Material);
		Constant->Constant = FLinearColor(1.0f, 0.0f, 0.0f);

		// The multiply is work only the true arm uses, so a dynamic switch becomes a real branch with the multiply in its true block.
		UMaterialExpressionMultiply* Multiply = AddExpression<UMaterialExpressionMultiply>(Material);
		Multiply->A.Connect(0, VertexColor);
		Multiply->B.Connect(0, Constant);

		UMaterialExpressionStaticSwitchParameter* Switch = AddExpression<UMaterialExpressionStaticSwitchParameter>(Material);
		Switch->ParameterName = TestSwitchName;
		Switch->UpdateParameterGuid(true, false);
		Switch->A.Connect(0, Multiply);
		Switch->B.Connect(0, Constant);

		Material.GetEditorOnlyData()->BaseColor.Connect(0, Switch);
		Material.UpdateCachedExpressionData();

		Result.Switch = Switch;
		return Result;
	}

	static FMaterialStaticSwitchBranchOverride MakeForceDynamicEntry(FName ParameterName, FName ShaderPlatform)
	{
		FMaterialStaticSwitchBranchOverride Entry;
		Entry.ShaderPlatform = ShaderPlatform;
		Entry.ParameterName = ParameterName;
		Entry.Override = EMaterialStaticSwitchBranchOverride::ForceDynamic;
		return Entry;
	}

	/**
	 * Adds a Force Dynamic entry to the material's transient overrides, starting from the overrides in effect, so on a
	 * material with stored entries the transient overrides include a copy of them. Callers clear the overrides before the
	 * material is destroyed.
	 */
	static void AddForceDynamicEntry(UMaterial& Material, FName ParameterName, FName ShaderPlatform)
	{
		TArray<FMaterialStaticSwitchBranchOverride> Overrides;
		UMaterialStaticSwitchBranchOverrideRegistry::ReadOverrides(Material,
			[&Overrides](TConstArrayView<FMaterialStaticSwitchBranchOverride> Existing)
			{
				Overrides = Existing;
			});

		Overrides.Add(MakeForceDynamicEntry(ParameterName, ShaderPlatform));
		UMaterialStaticSwitchBranchOverrideRegistry::SetTransientOverrides(Material, MoveTemp(Overrides));
	}

	static bool ContainsTestSwitch(TConstArrayView<FStaticSwitchParameter> Parameters)
	{
		return Parameters.ContainsByPredicate(
			[](const FStaticSwitchParameter& Parameter)
			{
				return Parameter.ParameterInfo.Name == TestSwitchName;
			});
	}

	static FName GetTestShaderPlatformName()
	{
		return FDataDrivenShaderPlatformInfo::GetName(GMaxRHIShaderPlatform);
	}

	static void SetResourceMaterial(FMaterialResource& Resource, UMaterial& Material, UMaterialInstance* Instance)
	{
		Resource.SetMaterial(&Material, Instance, GMaxRHIShaderPlatform, EMaterialQualityLevel::High);
	}

	static FMaterialShaderMapId BuildShaderMapId(UMaterial& Material, UMaterialInstance* Instance = nullptr)
	{
		FMaterialResource Resource;
		SetResourceMaterial(Resource, Material, Instance);
		FMaterialShaderMapId ShaderMapId;
		Resource.BuildShaderMapId(ShaderMapId, nullptr);
		return ShaderMapId;
	}

	static FStaticParameterSet GetResourceStaticParameterSet(UMaterial& Material, UMaterialInstance* Instance = nullptr)
	{
		FMaterialResource Resource;
		SetResourceMaterial(Resource, Material, Instance);
		FStaticParameterSet StaticParameters;
		Resource.GetStaticParameterSet(StaticParameters);
		return StaticParameters;
	}

	static void InitTranslateParams(FTranslateMaterialParams& Params, FMaterialResource& Resource, const FStaticParameterSet& StaticParameters, const FMaterialShaderMapId* ShaderMapId, TArray<FString>& CompileErrors)
	{
		Params.Material = &Resource;
		Params.FeatureLevel = GetMaxSupportedFeatureLevel(Resource.GetShaderPlatform());
		Params.QualityLevel = Resource.GetQualityLevel();
		Params.StaticParameters = &StaticParameters;
		Params.ShaderMapId = ShaderMapId;
		Params.OutCompileErrors = &CompileErrors;
		Params.bForceDisableTranslationDDC = true;
	}

	static void ReportTranslationFailure(FAutomationTestBase& Test, TConstArrayView<FString> CompileErrors, const TCHAR* Translation)
	{
		for (const FString& Error : CompileErrors)
		{
			Test.AddError(Error);
		}
		Test.AddError(FString::Printf(TEXT("%s translation of the test material failed."), Translation));
	}

	/** Returns the branch on the TestSwitch uniform in Block or the blocks nested in it, or null when there is none. */
	static const MIR::FBranch* FindTestSwitchBranch(const FMaterialUniformSources& UniformSources, const MIR::FBlock& Block, int32 EntryPointIndex)
	{
		for (const MIR::FInstruction* Instruction = Block.Instructions; Instruction; Instruction = Instruction->GetNext(EntryPointIndex))
		{
			const MIR::FBranch* Branch = Instruction->As<MIR::FBranch>();
			if (!Branch)
			{
				continue;
			}

			const MIR::FPrimitiveUniformRef* Condition = Branch->ConditionArg->As<MIR::FPrimitiveUniformRef>();
			if (Condition && UniformSources.GetSource(Condition).ParameterInfo.Name == TestSwitchName)
			{
				return Branch;
			}
			if (const MIR::FBranch* Nested = FindTestSwitchBranch(UniformSources, Branch->TrueBlock[EntryPointIndex], EntryPointIndex))
			{
				return Nested;
			}
			if (const MIR::FBranch* Nested = FindTestSwitchBranch(UniformSources, Branch->FalseBlock[EntryPointIndex], EntryPointIndex))
			{
				return Nested;
			}
		}
		return nullptr;
	}

	/** Returns true if some entry point of the module branches on the TestSwitch uniform with instructions inside an arm. */
	static bool HasTestSwitchBranchWithArmWork(const MIR::FModule& Module)
	{
		const FMaterialUniformSources& UniformSources = FMaterialModuleData::Get(Module).GetRootUniformTableData().Sources;
		for (int32 EntryPointIndex = 0; EntryPointIndex < Module.GetNumEntryPoints(); ++EntryPointIndex)
		{
			const MIR::FBranch* Branch = FindTestSwitchBranch(UniformSources, Module.GetEntryPoint(EntryPointIndex).RootBlock, EntryPointIndex);
			if (Branch && (Branch->TrueBlock[EntryPointIndex].Instructions || Branch->FalseBlock[EntryPointIndex].Instructions))
			{
				return true;
			}
		}
		return false;
	}

	/**
	 * Translates the material to MIR with the given static parameters, for the given shader map id when one is passed,
	 * and returns true if TestSwitch became both a bool uniform and a branch on it with work inside an arm. A uniform
	 * without such a branch, or the reverse, is reported as an error.
	 */
	static bool TranslateEmitsDynamicTestSwitch(FAutomationTestBase& Test, UMaterial& Material, const FStaticParameterSet& StaticParameters, const FMaterialShaderMapId* ShaderMapId)
	{
		FMaterialResource Resource;
		SetResourceMaterial(Resource, Material, nullptr);

		FMaterialInsights Insights;
		TArray<FString> CompileErrors;
		FTranslateMaterialParams Params;
		InitTranslateParams(Params, Resource, StaticParameters, ShaderMapId, CompileErrors);
		Params.TargetInsights = &Insights;

		MIR::FModule Module;
		FMaterialCompilationOutput CompilationOutput;
		if (MaterialTranslation::TranslateMaterialToMIR(Params, Module, CompilationOutput) != MaterialTranslation::EMaterialTranslationResult::Succeeded)
		{
			ReportTranslationFailure(Test, CompileErrors, TEXT("MIR"));
			return false;
		}

		const bool bBoolUniform = Insights.UniformParameterAllocationInsights.ContainsByPredicate(
			[](const FMaterialInsights::FUniformParameterAllocationInsight& Insight)
			{
				return Insight.ComponentType == FMaterialInsights::FUniformBufferSlotComponentType::CT_Bool
					&& Insight.ParameterName == TestSwitchName;
			});
		const bool bBranch = HasTestSwitchBranchWithArmWork(Module);
		if (bBoolUniform != bBranch)
		{
			Test.AddError(bBoolUniform
				? TEXT("TestSwitch became a bool uniform, but the module has no branch on it with work inside an arm.")
				: TEXT("The module branches on TestSwitch, but no bool uniform was allocated for it."));
		}
		return bBoolUniform && bBranch;
	}

	/** Translates the material to HLSL for the given shader map id and returns the generated Material.ush, or an empty string on failure. */
	static FString TranslateMaterialSource(FAutomationTestBase& Test, UMaterial& Material, const FStaticParameterSet& StaticParameters, const FMaterialShaderMapId& ShaderMapId)
	{
		FMaterialResource Resource;
		SetResourceMaterial(Resource, Material, nullptr);

		TArray<FString> CompileErrors;
		FTranslateMaterialParams Params;
		InitTranslateParams(Params, Resource, StaticParameters, &ShaderMapId, CompileErrors);

		FMaterialCompilationOutput CompilationOutput;
		TRefCountPtr<FSharedShaderCompilerEnvironment> MaterialEnvironment;
		if (MaterialTranslation::TranslateMaterialToHLSL(Params, CompilationOutput, MaterialEnvironment) != MaterialTranslation::EMaterialTranslationResult::Succeeded)
		{
			ReportTranslationFailure(Test, CompileErrors, TEXT("HLSL"));
			return FString();
		}

		const FString* Source = MaterialEnvironment->IncludeVirtualPathToContentsMap.Find(TEXT("/Engine/Generated/Material.ush"));
		return Source ? *Source : FString();
	}

	/** Counts the if statements in generated HLSL, which MIR prints as "if (" for every branch. */
	static int32 CountIfStatements(const FString& Source)
	{
		int32 Count = 0;
		for (int32 Index = Source.Find(TEXT("if ("), ESearchCase::CaseSensitive); Index != INDEX_NONE; Index = Source.Find(TEXT("if ("), ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + 1))
		{
			++Count;
		}
		return Count;
	}

	static FMaterialParameterMetadata MakeSwitchValue(const UMaterialExpressionStaticSwitchParameter& Switch, bool bValue)
	{
		FMaterialParameterMetadata Meta;
		Meta.Value = bValue;
		Meta.ExpressionGuid = Switch.ExpressionGUID;
		return Meta;
	}

	struct FFunctionSwitch
	{
		TStrongObjectPtr<UMaterialFunction> Function;
		TStrongObjectPtr<UMaterialExpressionStaticSwitchParameter> Switch;
	};

	/** Creates a switch named TestSwitch with its own GUID, owned by a transient material function. */
	static FFunctionSwitch CreateFunctionSwitch()
	{
		FFunctionSwitch Result;
		Result.Function.Reset(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
		Result.Switch.Reset(NewObject<UMaterialExpressionStaticSwitchParameter>(Result.Function.Get()));
		Result.Switch->Function = Result.Function.Get();
		Result.Switch->ParameterName = TestSwitchName;
		Result.Switch->UpdateParameterGuid(true, false);
		return Result;
	}

	static TStrongObjectPtr<UMaterialInstanceConstant> CreateInstanceWithTestSwitch(const FTestMaterial& TestMaterial, bool bValue)
	{
		TStrongObjectPtr<UMaterialInstanceConstant> Instance(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
		Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(TestMaterial.Material.Get(), false);

		FMaterialInstanceParameterUpdateContext UpdateContext(Instance.Get());
		UpdateContext.SetParameterValueEditorOnly(FMaterialParameterInfo(TestSwitchName), MakeSwitchValue(*TestMaterial.Switch, bValue));
		return Instance;
	}

	// The config key documented on UMaterialStaticSwitchBranchOverrideRegistry.
	static const TCHAR* RegistryConfigSection = TEXT("MaterialStaticSwitchBranchOverrides");
	static const TCHAR* RegistryConfigKey = TEXT("RegistryPath");

	static void SetConfiguredRegistryPath(const FString& Path)
	{
		GConfig->SetString(RegistryConfigSection, RegistryConfigKey, *Path, GEngineIni);
		UMaterialStaticSwitchBranchOverrideRegistry::RefreshFromConfig();
	}

	/** Destroys a package that is no longer configured as the registry, so it either reloads from disk or is gone for good. */
	static void UnloadPackage(const FString& PackageName, bool bAssetDeleted)
	{
		if (UPackage* Package = FindPackage(nullptr, *PackageName))
		{
			ForEachObjectWithPackage(Package,
				[bAssetDeleted](UObject* Object)
				{
					if (bAssetDeleted && Object->IsAsset())
					{
						FAssetRegistryModule::AssetDeleted(Object);
					}
					Object->ClearFlags(RF_Public | RF_Standalone);
					Object->MarkAsGarbage();
					return true;
				});
			ResetLoaders(Package);
			Package->ClearFlags(RF_Standalone);
			Package->MarkAsGarbage();
		}
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialStaticSwitchForceDynamicShaderMapIdTest,
	"System.Engine.Materials.StaticSwitchForceDynamic.ShaderMapId",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialStaticSwitchForceDynamicShaderMapIdTest::RunTest(const FString& Parameters)
{
	using namespace MaterialStaticSwitchForceDynamicTests;

	const FTestMaterial TestMaterial = CreateTestMaterial(true);
	UMaterial& Material = *TestMaterial.Material;
	ON_SCOPE_EXIT
	{
		UMaterialStaticSwitchBranchOverrideRegistry::ClearTransientOverrides(Material);
	};
	UTEST_TRUE(TEXT("Test material uses the new translator"), Material.IsUsingNewHLSLGenerator());

	const FMaterialShaderMapId BaselineId = BuildShaderMapId(Material);
	UTEST_TRUE(TEXT("Without an override the shader map id contains the switch"), ContainsTestSwitch(BaselineId.GetStaticSwitchParameters()));

	AddForceDynamicEntry(Material, TestSwitchName, GetTestShaderPlatformName());
	const FMaterialShaderMapId ForcedId = BuildShaderMapId(Material);
	UTEST_FALSE(TEXT("Force Dynamic removes the switch from the shader map id"), ContainsTestSwitch(ForcedId.GetStaticSwitchParameters()));
	UTEST_FALSE(TEXT("Force Dynamic changes the shader map id"), ForcedId == BaselineId);
	UTEST_TRUE(TEXT("Force Dynamic keeps the switch in the static parameter set"), ContainsTestSwitch(GetResourceStaticParameterSet(Material).StaticSwitchParameters));
	UTEST_TRUE(TEXT("The override is reported for the expression and shader platform"),
		Material.GetPartial<FMaterialBuildEngineData>().GetStaticSwitchBranchOverride(TestMaterial.Switch, GetTestShaderPlatformName()) == EMaterialStaticSwitchBranchOverride::ForceDynamic);
	UTEST_TRUE(TEXT("No override is reported for another shader platform"),
		Material.GetPartial<FMaterialBuildEngineData>().GetStaticSwitchBranchOverride(TestMaterial.Switch, FName("NotTheTestShaderPlatform")) == EMaterialStaticSwitchBranchOverride::Inherit);
	UTEST_TRUE(TEXT("A platform's override is not reported for every platform"),
		Material.GetPartial<FMaterialBuildEngineData>().GetStaticSwitchBranchOverride(TestMaterial.Switch, NAME_None) == EMaterialStaticSwitchBranchOverride::Inherit);

	const FFunctionSwitch FunctionSwitch = CreateFunctionSwitch();
	UTEST_TRUE(TEXT("The override is reported for a function's switch with the same name"),
		Material.GetPartial<FMaterialBuildEngineData>().GetStaticSwitchBranchOverride(FunctionSwitch.Switch.Get(), GetTestShaderPlatformName()) == EMaterialStaticSwitchBranchOverride::ForceDynamic);

	// Legacy translations of a MIR resource copy its id, so restoring has to give back the id legacy would build.
	FMaterialShaderMapId LegacyId = ForcedId;
	LegacyId.bUsingNewHLSLGenerator = false;
	UE::MaterialBuild::RestoreForcedDynamicStaticSwitches(LegacyId, GetResourceStaticParameterSet(Material));
	UTEST_TRUE(TEXT("Restoring puts the forced switch back into a copied id"), LegacyId.GetStaticSwitchParameters() == BaselineId.GetStaticSwitchParameters());

	UMaterialStaticSwitchBranchOverrideRegistry::ClearTransientOverrides(Material);
	UTEST_TRUE(TEXT("Clearing the override restores the baseline shader map id"), BuildShaderMapId(Material) == BaselineId);

	AddForceDynamicEntry(Material, FName("NotTheTestSwitch"), GetTestShaderPlatformName());
	UTEST_TRUE(TEXT("An override for another parameter name keeps the switch"), ContainsTestSwitch(BuildShaderMapId(Material).GetStaticSwitchParameters()));

	AddForceDynamicEntry(Material, TestSwitchName, FName("NotTheTestShaderPlatform"));
	UTEST_TRUE(TEXT("An override for another shader platform keeps the switch"), ContainsTestSwitch(BuildShaderMapId(Material).GetStaticSwitchParameters()));

	AddForceDynamicEntry(Material, TestSwitchName, NAME_None);
	UTEST_FALSE(TEXT("An override without a shader platform applies to every platform"), ContainsTestSwitch(BuildShaderMapId(Material).GetStaticSwitchParameters()));
	UTEST_TRUE(TEXT("An override without a shader platform is reported for the test shader platform"),
		Material.GetPartial<FMaterialBuildEngineData>().GetStaticSwitchBranchOverride(TestMaterial.Switch, GetTestShaderPlatformName()) == EMaterialStaticSwitchBranchOverride::ForceDynamic);
	UTEST_TRUE(TEXT("An override without a shader platform is reported for every platform"),
		Material.GetPartial<FMaterialBuildEngineData>().GetStaticSwitchBranchOverride(TestMaterial.Switch, NAME_None) == EMaterialStaticSwitchBranchOverride::ForceDynamic);

	const FTestMaterial LegacyMaterial = CreateTestMaterial(false);
	ON_SCOPE_EXIT
	{
		UMaterialStaticSwitchBranchOverrideRegistry::ClearTransientOverrides(*LegacyMaterial.Material);
	};
	AddForceDynamicEntry(*LegacyMaterial.Material, TestSwitchName, GetTestShaderPlatformName());
	UTEST_TRUE(TEXT("The legacy translator ignores Force Dynamic"), ContainsTestSwitch(BuildShaderMapId(*LegacyMaterial.Material).GetStaticSwitchParameters()));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialStaticSwitchForceDynamicTranslationTest,
	"System.Engine.Materials.StaticSwitchForceDynamic.Translation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialStaticSwitchForceDynamicTranslationTest::RunTest(const FString& Parameters)
{
	using namespace MaterialStaticSwitchForceDynamicTests;

	const FTestMaterial TestMaterial = CreateTestMaterial(true);
	UMaterial& Material = *TestMaterial.Material;
	ON_SCOPE_EXIT
	{
		UMaterialStaticSwitchBranchOverrideRegistry::ClearTransientOverrides(Material);
	};
	const FStaticParameterSet StaticParameters = GetResourceStaticParameterSet(Material);
	const FMaterialShaderMapId BaselineId = BuildShaderMapId(Material);

	UTEST_FALSE(TEXT("Without an override the switch is static"), TranslateEmitsDynamicTestSwitch(*this, Material, StaticParameters, &BaselineId));

	AddForceDynamicEntry(Material, TestSwitchName, FName("NotTheTestShaderPlatform"));
	UTEST_FALSE(TEXT("An override for another shader platform keeps the switch static"), TranslateEmitsDynamicTestSwitch(*this, Material, StaticParameters, nullptr));

	AddForceDynamicEntry(Material, TestSwitchName, GetTestShaderPlatformName());
	const FMaterialShaderMapId ForcedId = BuildShaderMapId(Material);
	UTEST_TRUE(TEXT("Force Dynamic emits the switch as a dynamic branch for the forced id"), TranslateEmitsDynamicTestSwitch(*this, Material, StaticParameters, &ForcedId));
	UTEST_TRUE(TEXT("Without an id the override registry decides"), TranslateEmitsDynamicTestSwitch(*this, Material, StaticParameters, nullptr));

	// The id holds the overrides in effect when it was built, so an override added after that leaves its translation static.
	UTEST_FALSE(TEXT("An id built before the override translates the switch as static"), TranslateEmitsDynamicTestSwitch(*this, Material, StaticParameters, &BaselineId));

	// Node previews translate with an empty set, which has no switch to make dynamic.
	UTEST_FALSE(TEXT("A set without the switch translates it as static"), TranslateEmitsDynamicTestSwitch(*this, Material, FStaticParameterSet(), nullptr));

	// Both translations share the material template, so the extra ifs in the forced source are the branch on the switch,
	// printed once per entry point that evaluates it.
	const FString StaticSource = TranslateMaterialSource(*this, Material, StaticParameters, BaselineId);
	const FString ForcedSource = TranslateMaterialSource(*this, Material, StaticParameters, ForcedId);
	UTEST_FALSE(TEXT("The static translation generates HLSL"), StaticSource.IsEmpty());
	UTEST_FALSE(TEXT("The forced translation generates HLSL"), ForcedSource.IsEmpty());
	UTEST_TRUE(TEXT("The forced HLSL has more if statements than the static HLSL"), CountIfStatements(ForcedSource) > CountIfStatements(StaticSource));

	// A legacy material goes through the same dispatcher, which hands it to Engine's legacy translator through the
	// MaterialBuild engine host.
	const FTestMaterial LegacyMaterial = CreateTestMaterial(false);
	const FMaterialShaderMapId LegacyId = BuildShaderMapId(*LegacyMaterial.Material);
	UTEST_FALSE(TEXT("The legacy material's id selects the legacy translator"), LegacyId.bUsingNewHLSLGenerator);
	const FString LegacySource = TranslateMaterialSource(*this, *LegacyMaterial.Material, GetResourceStaticParameterSet(*LegacyMaterial.Material), LegacyId);
	UTEST_FALSE(TEXT("The legacy translation generates HLSL"), LegacySource.IsEmpty());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialStaticSwitchForceDynamicInstanceRoundTripTest,
	"System.Engine.Materials.StaticSwitchForceDynamic.InstanceRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialStaticSwitchForceDynamicInstanceRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace MaterialStaticSwitchForceDynamicTests;

	const FTestMaterial TestMaterial = CreateTestMaterial(true);
	UMaterial& Material = *TestMaterial.Material;
	ON_SCOPE_EXIT
	{
		UMaterialStaticSwitchBranchOverrideRegistry::ClearTransientOverrides(Material);
	};

	const TStrongObjectPtr<UMaterialInstanceConstant> TrueInstance = CreateInstanceWithTestSwitch(TestMaterial, true);
	const TStrongObjectPtr<UMaterialInstanceConstant> FalseInstance = CreateInstanceWithTestSwitch(TestMaterial, false);
	UTEST_FALSE(TEXT("Without an override instances with different switch values have different shader map ids"),
		BuildShaderMapId(Material, TrueInstance.Get()) == BuildShaderMapId(Material, FalseInstance.Get()));

	AddForceDynamicEntry(Material, TestSwitchName, GetTestShaderPlatformName());

	// The instance value is the runtime value of the dynamic branch, so editing the instance must not drop it.
	{
		FMaterialInstanceParameterUpdateContext UpdateContext(TrueInstance.Get());
	}
	const FStaticParameterSet StoredParameters = TrueInstance->GetStaticParameters();
	const FStaticSwitchParameter* StoredSwitch = StoredParameters.StaticSwitchParameters.FindByPredicate(
		[](const FStaticSwitchParameter& Parameter)
		{
			return Parameter.ParameterInfo.Name == TestSwitchName;
		});
	UTEST_NOT_NULL(TEXT("The instance keeps its switch value through an edit"), StoredSwitch);
	UTEST_TRUE(TEXT("The kept switch value is the instance override"), StoredSwitch->bOverride && StoredSwitch->Value);

	UTEST_FALSE(TEXT("The instance shader map id omits the forced-dynamic switch"), ContainsTestSwitch(BuildShaderMapId(Material, TrueInstance.Get()).GetStaticSwitchParameters()));
	UTEST_TRUE(TEXT("The instance static parameter set keeps the forced-dynamic switch"), ContainsTestSwitch(GetResourceStaticParameterSet(Material, TrueInstance.Get()).StaticSwitchParameters));
	UTEST_TRUE(TEXT("Under Force Dynamic instances differing only in the switch share a shader map id"),
		BuildShaderMapId(Material, TrueInstance.Get()) == BuildShaderMapId(Material, FalseInstance.Get()));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialStaticSwitchForceDynamicRegistryTest,
	"System.Engine.Materials.StaticSwitchForceDynamic.Registry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialStaticSwitchForceDynamicRegistryTest::RunTest(const FString& Parameters)
{
	using namespace MaterialStaticSwitchForceDynamicTests;

	// BaseCoreRedirects.ini maps the /Script/Engine paths that older saved registries name to these types.
	const auto Redirected = [](ECoreRedirectFlags Type, const TCHAR* OldPath)
	{
		return FCoreRedirects::GetRedirectedName(Type, FCoreRedirectObjectName(OldPath)).ToString();
	};
	UTEST_EQUAL(TEXT("The old registry class path redirects"), Redirected(ECoreRedirectFlags::Type_Class, TEXT("/Script/Engine.MaterialStaticSwitchBranchOverrideRegistry")),
		UMaterialStaticSwitchBranchOverrideRegistry::StaticClass()->GetPathName());
	UTEST_EQUAL(TEXT("The old override struct path redirects"), Redirected(ECoreRedirectFlags::Type_Struct, TEXT("/Script/Engine.MaterialStaticSwitchBranchOverride")),
		FMaterialStaticSwitchBranchOverride::StaticStruct()->GetPathName());
	UTEST_EQUAL(TEXT("The old override set struct path redirects"), Redirected(ECoreRedirectFlags::Type_Struct, TEXT("/Script/Engine.MaterialStaticSwitchBranchOverrideSet")),
		FMaterialStaticSwitchBranchOverrideSet::StaticStruct()->GetPathName());
	UTEST_EQUAL(TEXT("The old override enum path redirects"), Redirected(ECoreRedirectFlags::Type_Enum, TEXT("/Script/Engine.EMaterialStaticSwitchBranchOverride")),
		StaticEnum<EMaterialStaticSwitchBranchOverride>()->GetPathName());

	const FTestMaterial TestMaterial = CreateTestMaterial(true);
	UMaterial& Material = *TestMaterial.Material;
	UMaterialExpressionStaticSwitchParameter* Switch = TestMaterial.Switch;
	const FName ShaderPlatform = GetTestShaderPlatformName();
	const FMaterialShaderMapId BaselineId = BuildShaderMapId(Material);

	const FString PackageName = FString::Printf(TEXT("/Temp/MaterialStaticSwitchForceDynamicTests/Registry_%s"), *FGuid::NewGuid().ToString());
	const FString RegistryPath = FString::Printf(TEXT("%s.%s"), *PackageName, *FPackageName::GetShortName(PackageName));
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	const FString MovedFilename = Filename + TEXT(".moved");

	FString PreviousRegistryPath;
	const bool bHadRegistryPath = GConfig->GetString(RegistryConfigSection, RegistryConfigKey, PreviousRegistryPath, GEngineIni);
	ON_SCOPE_EXIT
	{
		UMaterialStaticSwitchBranchOverrideRegistry::ClearTransientOverrides(Material);
		if (bHadRegistryPath)
		{
			GConfig->SetString(RegistryConfigSection, RegistryConfigKey, *PreviousRegistryPath, GEngineIni);
		}
		else
		{
			GConfig->RemoveKey(RegistryConfigSection, RegistryConfigKey, GEngineIni);
		}
		UMaterialStaticSwitchBranchOverrideRegistry::RefreshFromConfig();
		UnloadPackage(PackageName, true);
		IFileManager::Get().Delete(*Filename, false, true, true);
		IFileManager::Get().Delete(*MovedFilename, false, true, true);
	};

	SetConfiguredRegistryPath(RegistryPath);
	UTEST_NULL(TEXT("No registry exists at a new path"), UMaterialStaticSwitchBranchOverrideRegistry::Get());

	UMaterialStaticSwitchBranchOverrideRegistry* Registry = UMaterialStaticSwitchBranchOverrideRegistry::GetOrCreate();
	UTEST_NOT_NULL(TEXT("GetOrCreate creates the registry at the configured path"), Registry);
	UTEST_TRUE(TEXT("The created registry is the configured registry"), UMaterialStaticSwitchBranchOverrideRegistry::Get() == Registry);

	UTEST_TRUE(TEXT("Storing Force Dynamic changes the registry"), Registry->SetOverride(Material, Switch->GetParameterName(), ShaderPlatform, EMaterialStaticSwitchBranchOverride::ForceDynamic));
	UTEST_FALSE(TEXT("Storing the same override again changes nothing"), Registry->SetOverride(Material, Switch->GetParameterName(), ShaderPlatform, EMaterialStaticSwitchBranchOverride::ForceDynamic));
	UTEST_FALSE(TEXT("A stored Force Dynamic removes the switch from the shader map id"), ContainsTestSwitch(BuildShaderMapId(Material).GetStaticSwitchParameters()));

	// Transient overrides replace the stored entries as a whole.
	UMaterialStaticSwitchBranchOverrideRegistry::SetTransientOverrides(Material, { MakeForceDynamicEntry(TestSwitchName, FName("NotTheTestShaderPlatform")) });
	UTEST_TRUE(TEXT("Transient overrides take precedence over stored entries"), ContainsTestSwitch(BuildShaderMapId(Material).GetStaticSwitchParameters()));
	UMaterialStaticSwitchBranchOverrideRegistry::ClearTransientOverrides(Material);
	UTEST_FALSE(TEXT("Clearing transient overrides brings the stored entry back"), ContainsTestSwitch(BuildShaderMapId(Material).GetStaticSwitchParameters()));

	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	UTEST_TRUE(TEXT("The registry package saves"), UPackage::SavePackage(Registry->GetPackage(), Registry, *Filename, SaveArgs));

	SetConfiguredRegistryPath(FString());
	UTEST_NULL(TEXT("An empty path configures no registry"), UMaterialStaticSwitchBranchOverrideRegistry::Get());
	UTEST_TRUE(TEXT("Switching away from the registry restores the baseline shader map id"), BuildShaderMapId(Material) == BaselineId);

	AddExpectedMessage(TEXT("No static switch branch override registry path is configured"), EAutomationExpectedMessageFlags::Contains, 2);
	UTEST_NULL(TEXT("GetOrCreate needs a configured path"), UMaterialStaticSwitchBranchOverrideRegistry::GetOrCreate());
	UTEST_FALSE(TEXT("The setter fails without a configured path"), Material.GetPartial<FMaterialBuildEngineData>().SetStaticSwitchBranchOverride(Switch, ShaderPlatform, EMaterialStaticSwitchBranchOverride::ForceDynamic));

	UnloadPackage(PackageName, false);
	UTEST_NULL(TEXT("The saved registry is no longer loaded"), FindPackage(nullptr, *PackageName));

	// A registry that is missing when the path resolves is picked up by a refresh once it appears at the same path.
	UTEST_TRUE(TEXT("The saved registry file moves aside"), IFileManager::Get().Move(*MovedFilename, *Filename));
	SetConfiguredRegistryPath(RegistryPath);
	UTEST_NULL(TEXT("A missing registry asset resolves to no registry"), UMaterialStaticSwitchBranchOverrideRegistry::Get());
	UTEST_TRUE(TEXT("The saved registry file moves back"), IFileManager::Get().Move(*Filename, *MovedFilename));
	UMaterialStaticSwitchBranchOverrideRegistry::RefreshFromConfig();
	Registry = UMaterialStaticSwitchBranchOverrideRegistry::Get();
	UTEST_NOT_NULL(TEXT("Refreshing an unchanged path loads a registry that appeared there"), Registry);
	UTEST_FALSE(TEXT("The loaded entry removes the switch from the shader map id"), ContainsTestSwitch(BuildShaderMapId(Material).GetStaticSwitchParameters()));
	UTEST_TRUE(TEXT("The loaded entry is reported for the expression and shader platform"),
		Material.GetPartial<FMaterialBuildEngineData>().GetStaticSwitchBranchOverride(Switch, ShaderPlatform) == EMaterialStaticSwitchBranchOverride::ForceDynamic);

	const FGuid StateId = Material.StateId;
	const bool bMaterialPackageWasDirty = Material.GetPackage()->IsDirty();
	UTEST_TRUE(TEXT("The setter clears the stored override"), Material.GetPartial<FMaterialBuildEngineData>().SetStaticSwitchBranchOverride(Switch, ShaderPlatform, EMaterialStaticSwitchBranchOverride::Inherit));
	UTEST_FALSE(TEXT("Clearing again changes nothing"), Material.GetPartial<FMaterialBuildEngineData>().SetStaticSwitchBranchOverride(Switch, ShaderPlatform, EMaterialStaticSwitchBranchOverride::Inherit));
	UTEST_TRUE(TEXT("The setter dirties the registry package"), Registry->GetPackage()->IsDirty());
	UTEST_TRUE(TEXT("The setter leaves the material package as it was"), Material.GetPackage()->IsDirty() == bMaterialPackageWasDirty);
	UTEST_TRUE(TEXT("The setter keeps the material state id"), Material.StateId == StateId);
	UTEST_TRUE(TEXT("Clearing the last entry restores the baseline shader map id"), BuildShaderMapId(Material) == BaselineId);

	// The function's switch has its own GUID, and the entry it sets still applies to the material's switch with that name.
	const FFunctionSwitch FunctionSwitch = CreateFunctionSwitch();
	UTEST_TRUE(TEXT("Storing Force Dynamic from a function's switch changes the registry"),
		Registry->SetOverride(Material, FunctionSwitch.Switch->GetParameterName(), ShaderPlatform, EMaterialStaticSwitchBranchOverride::ForceDynamic));
	UTEST_FALSE(TEXT("An entry set from a function's switch removes the material's switch with that name from the shader map id"),
		ContainsTestSwitch(BuildShaderMapId(Material).GetStaticSwitchParameters()));
	UTEST_FALSE(TEXT("The material's switch with the same name already has that entry"),
		Registry->SetOverride(Material, Switch->GetParameterName(), ShaderPlatform, EMaterialStaticSwitchBranchOverride::ForceDynamic));
	UTEST_TRUE(TEXT("The entry is reported for the material's switch"),
		Material.GetPartial<FMaterialBuildEngineData>().GetStaticSwitchBranchOverride(Switch, ShaderPlatform) == EMaterialStaticSwitchBranchOverride::ForceDynamic);
	UTEST_TRUE(TEXT("Clearing from the material's switch removes the shared entry"),
		Registry->SetOverride(Material, Switch->GetParameterName(), ShaderPlatform, EMaterialStaticSwitchBranchOverride::Inherit));
	UTEST_TRUE(TEXT("Removing the shared entry restores the baseline shader map id"), BuildShaderMapId(Material) == BaselineId);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
