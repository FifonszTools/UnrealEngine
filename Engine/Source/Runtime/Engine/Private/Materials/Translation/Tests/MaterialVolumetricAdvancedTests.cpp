// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "HAL/FileManager.h"
#include "MaterialDomain.h"
#include "MaterialShared.h"
#include "Materials/Translation/MaterialTranslator.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant4Vector.h"
#include "Materials/MaterialExpressionVolumetricAdvancedMaterialOutput.h"
#include "Materials/MaterialTranslatorProfile.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RHIGlobals.h"
#include "StaticParameterSet.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

/**
 * The settings of a Volumetric Advanced Material Output node become MATERIAL_VOLUMETRIC_ADVANCED* shader defines of
 * volume materials. The MIR translators must produce the same defines as the legacy translator, and none for other
 * material domains.
 */
namespace MaterialVolumetricAdvancedTests
{
	static const TCHAR* VolumetricAdvancedPrefix = TEXT("MATERIAL_VOLUMETRIC_ADVANCED");

	static TStrongObjectPtr<UMaterial> CreateTestMaterial(EMaterialDomain Domain, EMaterialTranslatorProfile Profile)
	{
		TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		Material->bMaterialTranslatorProfileOverridden = true;
		Material->MaterialTranslatorProfile = Profile;
		Material->MaterialDomain = Domain;
		if (Domain == MD_Volume)
		{
			Material->BlendMode = BLEND_Additive;
		}

		FMaterialExpressionCollection& Expressions = Material->GetPartial<FMaterialBuildData>().GetExpressionCollection();

		// Settings that differ from the node's defaults, so each define shows where it was read from.
		UMaterialExpressionVolumetricAdvancedMaterialOutput* Output = NewObject<UMaterialExpressionVolumetricAdvancedMaterialOutput>(Material.Get());
		Output->Material = Material.Get();
		Output->PerSamplePhaseEvaluation = true;
		Output->MultiScatteringApproximationOctaveCount = 2;
		Output->bGroundContribution = true;
		Output->bGrayScaleMaterial = true;
		Output->bRayMarchVolumeShadow = false;
		Output->bClampMultiScatteringContribution = false;
		Expressions.AddExpression(Output);

		UMaterialExpressionConstant4Vector* Density = NewObject<UMaterialExpressionConstant4Vector>(Material.Get());
		Density->Material = Material.Get();
		Density->Constant = FLinearColor(1.0f, 0.5f, 0.25f, 0.0f);
		Expressions.AddExpression(Density);
		Output->ConservativeDensity.Connect(0, Density);

		// Per-sample phase evaluation applies only while a phase input is connected.
		UMaterialExpressionConstant* PhaseG = NewObject<UMaterialExpressionConstant>(Material.Get());
		PhaseG->Material = Material.Get();
		PhaseG->R = 0.25f;
		Expressions.AddExpression(PhaseG);
		Output->PhaseG.Connect(0, PhaseG);

		Material->UpdateCachedExpressionData();
		return Material;
	}

	/** Translates Material for the running shader platform and returns its MATERIAL_VOLUMETRIC_ADVANCED* defines by name. */
	static bool TranslateVolumetricAdvancedDefines(FAutomationTestBase& Test, UMaterial& Material, const FString& Case, TMap<FString, FString>& OutDefines)
	{
		FMaterialResource Resource;
		Resource.SetMaterial(&Material, nullptr, GMaxRHIShaderPlatform, EMaterialQualityLevel::High);

		FStaticParameterSet StaticParameters;
		Resource.GetStaticParameterSet(StaticParameters);
		FMaterialShaderMapId ShaderMapId;
		Resource.BuildShaderMapId(ShaderMapId, nullptr);

		TArray<FString> CompileErrors;
		FTranslateMaterialParams Params;
		Params.Material = &Resource;
		Params.FeatureLevel = GMaxRHIFeatureLevel;
		Params.QualityLevel = Resource.GetQualityLevel();
		Params.StaticParameters = &StaticParameters;
		Params.ShaderMapId = &ShaderMapId;
		Params.OutCompileErrors = &CompileErrors;
		Params.bForceDisableTranslationDDC = true;

		FMaterialCompilationOutput CompilationOutput;
		TRefCountPtr<FSharedShaderCompilerEnvironment> MaterialEnvironment;
		if (MaterialTranslation::TranslateMaterialToHLSL(Params, CompilationOutput, MaterialEnvironment) != MaterialTranslation::EMaterialTranslationResult::Succeeded || !MaterialEnvironment.IsValid())
		{
			// The legacy translator reports its errors on the material resource instead.
			CompileErrors.Append(Resource.GetCompileErrors());
			for (const FString& Error : CompileErrors)
			{
				Test.AddError(FString::Printf(TEXT("%s %s"), *Case, *Error));
			}
			Test.AddError(FString::Printf(TEXT("%s Translating the test material failed."), *Case));
			return false;
		}

		// The environment has no accessor for define values, so read them back from its CSV dump.
		const FString CsvPath = FPaths::CreateTempFilename(*FPaths::AutomationTransientDir(), TEXT("VolumetricAdvancedDefines"), TEXT(".csv"));
		MaterialEnvironment->DumpDefinitionsAsCsv(CsvPath);
		TArray<FString> Lines;
		const bool bRead = FFileHelper::LoadFileToStringArray(Lines, *CsvPath);
		IFileManager::Get().Delete(*CsvPath);
		if (!bRead)
		{
			Test.AddError(FString::Printf(TEXT("%s The shader defines could not be dumped to %s."), *Case, *CsvPath));
			return false;
		}

		// Rows are "Name","Type","Value" after a header row; define names and values hold no commas or quotes.
		for (int32 LineIndex = 1; LineIndex < Lines.Num(); ++LineIndex)
		{
			TArray<FString> Columns;
			Lines[LineIndex].ParseIntoArray(Columns, TEXT(","), false);
			if (Columns.Num() >= 3)
			{
				const FString Name = Columns[0].TrimStartAndEnd().TrimQuotes();
				if (Name.StartsWith(VolumetricAdvancedPrefix))
				{
					OutDefines.Add(Name, Columns[2].TrimStartAndEnd().TrimQuotes());
				}
			}
		}
		return true;
	}

	static FString DescribeDefines(const TMap<FString, FString>& Defines)
	{
		TArray<FString> Entries;
		for (const TPair<FString, FString>& Define : Defines)
		{
			Entries.Add(FString::Printf(TEXT("%s=%s"), *Define.Key, *Define.Value));
		}
		Entries.Sort();
		return Entries.IsEmpty() ? FString(TEXT("none")) : FString::Join(Entries, TEXT(", "));
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialVolumetricAdvancedTest,
	"System.Engine.Materials.Translation.VolumetricAdvanced",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialVolumetricAdvancedTest::RunTest(const FString& Parameters)
{
	using namespace MaterialVolumetricAdvancedTests;

	TMap<FString, FString> LegacyDefines;
	{
		const TStrongObjectPtr<UMaterial> Material = CreateTestMaterial(MD_Volume, EMaterialTranslatorProfile::Legacy);
		if (!TranslateVolumetricAdvancedDefines(*this, *Material, TEXT("[Volume, Legacy translator profile]"), LegacyDefines))
		{
			return false;
		}
	}
	UTEST_TRUE(*FString::Printf(TEXT("The legacy translator sets the volumetric advanced defines (got: %s)"), *DescribeDefines(LegacyDefines)),
		LegacyDefines.Contains(TEXT("MATERIAL_VOLUMETRIC_ADVANCED")) && LegacyDefines.Contains(TEXT("MATERIAL_VOLUMETRIC_ADVANCED_PHASE_PERSAMPLE")));

	for (const EMaterialTranslatorProfile Profile : { EMaterialTranslatorProfile::Standard, EMaterialTranslatorProfile::Compatibility })
	{
		const TCHAR* ProfileName = Profile == EMaterialTranslatorProfile::Standard ? TEXT("Standard") : TEXT("Compatibility");

		TMap<FString, FString> VolumeDefines;
		const FString VolumeCase = FString::Printf(TEXT("[Volume, %s translator profile]"), ProfileName);
		const TStrongObjectPtr<UMaterial> VolumeMaterial = CreateTestMaterial(MD_Volume, Profile);
		if (!TranslateVolumetricAdvancedDefines(*this, *VolumeMaterial, VolumeCase, VolumeDefines))
		{
			return false;
		}
		UTEST_TRUE(*FString::Printf(TEXT("%s The defines match the legacy translator's (legacy: %s; got: %s)"), *VolumeCase, *DescribeDefines(LegacyDefines), *DescribeDefines(VolumeDefines)),
			VolumeDefines.OrderIndependentCompareEqual(LegacyDefines));

		TMap<FString, FString> SurfaceDefines;
		const FString SurfaceCase = FString::Printf(TEXT("[Surface, %s translator profile]"), ProfileName);
		const TStrongObjectPtr<UMaterial> SurfaceMaterial = CreateTestMaterial(MD_Surface, Profile);
		if (!TranslateVolumetricAdvancedDefines(*this, *SurfaceMaterial, SurfaceCase, SurfaceDefines))
		{
			return false;
		}
		UTEST_TRUE(*FString::Printf(TEXT("%s A surface material gets no volumetric advanced defines (got: %s)"), *SurfaceCase, *DescribeDefines(SurfaceDefines)),
			SurfaceDefines.IsEmpty());
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
