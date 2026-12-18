// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "ComponentRecreateRenderStateContext.h"
#include "EditorFramework/AssetImportData.h"
#include "Engine/Texture2D.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstanceBuildData.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceConstantBuildData.h"
#include "Materials/MaterialInterfaceBuildData.h"
#include "Materials/MaterialInterfaceExtension.h"
#include "Materials/MaterialShaderRecache.h"
#include "Misc/App.h"
#include "Misc/ScopeExit.h"
#include "RHIGlobals.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

/**
 * The editor build data that RenderAssets reaches through FMaterialInterfaceExtension, overridden by the Engine extension partials of
 * UMaterial and UMaterialInstance: the lighting guids, the texture streaming build state, the import source, the textures and functions
 * of a material's graph, its front material input, the Lightmass texture tracking and the parameter state of a constant instance chain.
 * Each check goes through the public UMaterialInterface, UMaterial or UMaterialInstance call that RenderAssets forwards to the extension.
 */
namespace MaterialBuildExtensionTests
{
	template <typename ExpressionType>
	static ExpressionType* AddExpression(UMaterial& InOutMaterial)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&InOutMaterial);
		InOutMaterial.GetEditorOnlyData()->ExpressionCollection.Expressions.Add(Expression);
		Expression->Material = &InOutMaterial;
		return Expression;
	}

	static TStrongObjectPtr<UMaterial> CreateMaterial()
	{
		return TStrongObjectPtr<UMaterial>(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	}

	static TStrongObjectPtr<UMaterialInstanceConstant> CreateInstance(UMaterialInterface& InParent)
	{
		TStrongObjectPtr<UMaterialInstanceConstant> Instance(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
		Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(&InParent);
		return Instance;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialBuildExtensionLightingGuidTest,
	"System.Engine.Materials.BuildExtension.LightingGuid",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialBuildExtensionLightingGuidTest::RunTest(const FString& Parameters)
{
	using namespace MaterialBuildExtensionTests;

	TStrongObjectPtr<UMaterial> Material = CreateMaterial();
	TStrongObjectPtr<UMaterialInstanceConstant> Instance = CreateInstance(*Material);

	// The lighting guid is kept in the Engine build data of a material and of an instance.
	const FGuid MaterialGuid = FGuid::NewGuid();
	const FGuid InstanceGuid = FGuid::NewGuid();
	Material->SetLightingGuid(MaterialGuid);
	Instance->SetLightingGuid(InstanceGuid);
	TestEqual(TEXT("A material returns the lighting guid it was given"), Material->GetLightingGuid(), MaterialGuid);
	TestEqual(TEXT("An instance returns the lighting guid it was given"), Instance->GetLightingGuid(), InstanceGuid);
	TestEqual(TEXT("The lighting guid is the one in the build data"), Material->GetPartial<FMaterialInterfaceBuildData>().LightingGuid, MaterialGuid);

	// The lighting guid chain of an instance has its own guid, its parent's and the guids of the textures it was built from.
	TArray<FGuid> Chain;
	Instance->GetLightingGuidChain(true, Chain);
	TestTrue(TEXT("The chain of an instance has its lighting guid"), Chain.Contains(InstanceGuid));
	TestTrue(TEXT("The chain of an instance has its parent's lighting guid"), Chain.Contains(MaterialGuid));

	const FGuid TextureGuid = FGuid::NewGuid();
	Instance->GetPartial<FMaterialInstanceBuildData>().ReferencedTextureGuids.Add(TextureGuid);
	Chain.Reset();
	Instance->GetLightingGuidChain(true, Chain);
	TestTrue(TEXT("The chain of an instance has the lighting guids of its textures"), Chain.Contains(TextureGuid));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialBuildExtensionTextureStreamingTest,
	"System.Engine.Materials.BuildExtension.TextureStreaming",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialBuildExtensionTextureStreamingTest::RunTest(const FString& Parameters)
{
	using namespace MaterialBuildExtensionTests;

	TStrongObjectPtr<UMaterial> Material = CreateMaterial();
	FMaterialInterfaceExtension& Extension = Material->GetPartial<FMaterialInterfaceExtension>();
	const FMaterialInterfaceBuildData& BuildData = Material->GetPartial<FMaterialInterfaceBuildData>();

	// Setting empty streaming data records data version 0, which PostLoad treats as outdated, and leaves the data sorted.
	Material->SetTextureStreamingData(TArray<FMaterialTextureInfo>());
	TestEqual(TEXT("Empty streaming data records version 0"), BuildData.TextureStreamingDataVersion, 0);
	TestTrue(TEXT("Data built with another version is outdated"), Extension.IsTextureStreamingDataOutdated(1));
	TestFalse(TEXT("Data built with the current version is not outdated"), Extension.IsTextureStreamingDataOutdated(0));
	TestTrue(TEXT("Setting streaming data sorts it"), Extension.IsTextureStreamingDataSorted());

	// A reset build state is unsorted and has no missing entries until it is sorted again.
	Extension.ResetTextureStreamingDataBuildState(1);
	TestFalse(TEXT("A reset build state is unsorted"), BuildData.bTextureStreamingDataSorted);
	TestEqual(TEXT("A reset build state records the given version"), BuildData.TextureStreamingDataVersion, 1);
	Material->SortTextureStreamingData(false, false);
	TestTrue(TEXT("Sorting marks the streaming data sorted"), BuildData.bTextureStreamingDataSorted);

	// An instance keeps the same build state in its own build data.
	TStrongObjectPtr<UMaterialInstanceConstant> Instance = CreateInstance(*Material);
	FMaterialInterfaceExtension& InstanceExtension = Instance->GetPartial<FMaterialInterfaceExtension>();
	InstanceExtension.ResetTextureStreamingDataBuildState(1);
	TestFalse(TEXT("A reset build state of an instance is unsorted"), InstanceExtension.IsTextureStreamingDataSorted());
	TestTrue(TEXT("Data an instance built with another version is outdated"), InstanceExtension.IsTextureStreamingDataOutdated(2));
	TestFalse(TEXT("Data an instance built with the current version is not outdated"), InstanceExtension.IsTextureStreamingDataOutdated(1));
	InstanceExtension.SetTextureStreamingDataSorted(true);
	TestTrue(TEXT("An instance's streaming data can be marked sorted"), Instance->GetPartial<FMaterialInterfaceBuildData>().bTextureStreamingDataSorted);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialBuildExtensionImportDataTest,
	"System.Engine.Materials.BuildExtension.ImportData",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialBuildExtensionImportDataTest::RunTest(const FString& Parameters)
{
	using namespace MaterialBuildExtensionTests;

	TStrongObjectPtr<UMaterial> Material = CreateMaterial();
	FMaterialInterfaceExtension& Extension = Material->GetPartial<FMaterialInterfaceExtension>();

	// Without import data there is no import source, and the output is left as it was.
	FString Json(TEXT("Unchanged"));
	TestFalse(TEXT("A material without import data has no import source"), Extension.GetAssetImportDataJson(Json));
	TestEqual(TEXT("The output is unchanged without import data"), Json, FString(TEXT("Unchanged")));

	// With import data the source files come back as json.
	UAssetImportData* ImportData = NewObject<UAssetImportData>(Material.Get());
	ImportData->UpdateFilenameOnly(TEXT("C:/MaterialBuildExtensionTests/Source.fbx"));
	Material->GetPartial<FMaterialInterfaceBuildData>().AssetImportData = ImportData;
	TestTrue(TEXT("A material with import data has an import source"), Extension.GetAssetImportDataJson(Json));
	TestTrue(TEXT("The import source names the source file"), Json.Contains(TEXT("Source.fbx")));

	// An instance has an import source of its own, not its parent's.
	TStrongObjectPtr<UMaterialInstanceConstant> Instance = CreateInstance(*Material);
	FMaterialInterfaceExtension& InstanceExtension = Instance->GetPartial<FMaterialInterfaceExtension>();
	FString InstanceJson(TEXT("Unchanged"));
	TestFalse(TEXT("An instance without import data has no import source"), InstanceExtension.GetAssetImportDataJson(InstanceJson));
	UAssetImportData* InstanceImportData = NewObject<UAssetImportData>(Instance.Get());
	InstanceImportData->UpdateFilenameOnly(TEXT("C:/MaterialBuildExtensionTests/InstanceSource.fbx"));
	Instance->GetPartial<FMaterialInterfaceBuildData>().AssetImportData = InstanceImportData;
	TestTrue(TEXT("An instance with import data has an import source"), InstanceExtension.GetAssetImportDataJson(InstanceJson));
	TestTrue(TEXT("The import source of an instance names its source file"), InstanceJson.Contains(TEXT("InstanceSource.fbx")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialBuildExtensionGraphTest,
	"System.Engine.Materials.BuildExtension.Graph",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialBuildExtensionGraphTest::RunTest(const FString& Parameters)
{
	using namespace MaterialBuildExtensionTests;

	TStrongObjectPtr<UMaterial> Material = CreateMaterial();
	TStrongObjectPtr<UTexture2D> Texture(NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UMaterialFunction> Function(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));

	UMaterialExpressionTextureSample* Sample = AddExpression<UMaterialExpressionTextureSample>(*Material);
	Sample->Texture = Texture.Get();
	Material->GetEditorOnlyData()->BaseColor.Connect(0, Sample);
	UMaterialExpressionMaterialFunctionCall* Call = AddExpression<UMaterialExpressionMaterialFunctionCall>(*Material);
	Call->MaterialFunction = Function.Get();

	// The textures of a property chain are the textures its expressions sample.
	TArray<UTexture*> Textures;
	TestTrue(TEXT("The base color chain is found"), Material->GetTexturesInPropertyChain(MP_BaseColor, Textures, nullptr, nullptr, GMaxRHIFeatureLevel, EMaterialQualityLevel::High));
	TestTrue(TEXT("The base color chain samples the texture"), Textures.Contains(Texture.Get()));

	// The dependent functions are the functions the graph calls.
	TArray<UMaterialFunctionInterface*> Functions;
	Material->GetDependentFunctions(Functions);
	TestTrue(TEXT("The called function is a dependent function"), Functions.Contains(Function.Get()));

	// The front material counts as connected once an expression drives it.
	FMaterialInterfaceExtension& Extension = Material->GetPartial<FMaterialInterfaceExtension>();
	TestFalse(TEXT("An unconnected front material is not connected"), Extension.IsFrontMaterialConnected(false));
	UMaterialExpressionConstant3Vector* Color = AddExpression<UMaterialExpressionConstant3Vector>(*Material);
	Material->GetEditorOnlyData()->FrontMaterial.Connect(0, Color);
	TestTrue(TEXT("A driven front material is connected"), Extension.IsFrontMaterialConnected(false));

	// A color is not Substrate data. Disconnect it so that a recache of all materials, before garbage collection frees this one, does not
	// rebuild its shading models from an invalid front material.
	Material->GetEditorOnlyData()->FrontMaterial.Expression = nullptr;
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialBuildExtensionLightmassTrackingTest,
	"System.Engine.Materials.BuildExtension.LightmassTracking",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialBuildExtensionLightmassTrackingTest::RunTest(const FString& Parameters)
{
	using namespace MaterialBuildExtensionTests;

	TStrongObjectPtr<UMaterial> Material = CreateMaterial();
	TStrongObjectPtr<UMaterialInstanceConstant> Instance = CreateInstance(*Material);

	// Tracking reports a change only when the recorded texture guids differ from the used textures' guids. These have no compiled
	// resources and so use no textures: a recorded guid is stale, and the first pass drops it.
	Material->GetPartial<FMaterialBuildData>().ReferencedTextureGuids.Add(FGuid::NewGuid());
	Instance->GetPartial<FMaterialInstanceBuildData>().ReferencedTextureGuids.Add(FGuid::NewGuid());
	TestTrue(TEXT("Tracking of a material finds a stale texture guid"), Material->UpdateLightmassTextureTracking());
	TestTrue(TEXT("Tracking of a material drops the stale texture guid"), Material->GetPartial<FMaterialBuildData>().ReferencedTextureGuids.IsEmpty());
	TestFalse(TEXT("A second tracking pass of a material finds no change"), Material->UpdateLightmassTextureTracking());
	TestTrue(TEXT("Tracking of an instance finds a stale texture guid"), Instance->UpdateLightmassTextureTracking());
	TestTrue(TEXT("Tracking of an instance drops the stale texture guid"), Instance->GetPartial<FMaterialInstanceBuildData>().ReferencedTextureGuids.IsEmpty());
	TestFalse(TEXT("A second tracking pass of an instance finds no change"), Instance->UpdateLightmassTextureTracking());

	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped the compiled material checks because this process cannot render."));
		return true;
	}

	// A compiled material uses the textures it samples: tracking records their guids, and reports a change when one of them changes.
	UTexture2D* Texture = LoadObject<UTexture2D>(nullptr, TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture"));
	UTEST_NOT_NULL(TEXT("The engine default texture loads"), Texture);
	const FGuid TextureGuid = Texture->GetLightingGuid();
	ON_SCOPE_EXIT { Texture->SetLightingGuid(TextureGuid); };

	TStrongObjectPtr<UMaterial> TexturedMaterial = CreateMaterial();
	UMaterialExpressionTextureSample* Sample = AddExpression<UMaterialExpressionTextureSample>(*TexturedMaterial);
	Sample->Texture = Texture;
	TexturedMaterial->GetEditorOnlyData()->BaseColor.Connect(0, Sample);
	TexturedMaterial->ForceRecompileForRendering(EMaterialShaderPrecompileMode::None);
	const TArray<FGuid>& TrackedGuids = TexturedMaterial->GetPartial<FMaterialBuildData>().ReferencedTextureGuids;
	TestTrue(TEXT("Tracking of a compiled material records its textures"), TexturedMaterial->UpdateLightmassTextureTracking());
	TestTrue(TEXT("The recorded guids are the sampled texture's"), !TrackedGuids.IsEmpty() && !TrackedGuids.ContainsByPredicate([&TextureGuid](const FGuid& Guid) { return Guid != TextureGuid; }));
	TestFalse(TEXT("A second tracking pass of a compiled material finds no change"), TexturedMaterial->UpdateLightmassTextureTracking());
	Texture->SetLightingGuid(FGuid::NewGuid());
	TestTrue(TEXT("Tracking finds a new lighting guid of a used texture"), TexturedMaterial->UpdateLightmassTextureTracking());
	TestTrue(TEXT("Tracking records the new lighting guid"), TrackedGuids.Contains(Texture->GetLightingGuid()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialBuildExtensionInstanceTest,
	"System.Engine.Materials.BuildExtension.Instance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialBuildExtensionInstanceTest::RunTest(const FString& Parameters)
{
	using namespace MaterialBuildExtensionTests;

	TStrongObjectPtr<UMaterial> Material = CreateMaterial();
	TStrongObjectPtr<UMaterialInstanceConstant> Parent = CreateInstance(*Material);
	TStrongObjectPtr<UMaterialInstanceConstant> Child = CreateInstance(*Parent);

	// An instance of a material without parameters has none to update.
	FMaterialInterfaceExtension& ChildExtension = Child->GetPartial<FMaterialInterfaceExtension>();
	TestFalse(TEXT("An instance without parameters has none to update"), ChildExtension.UpdateParameters());

	// An override whose parameter was renamed in the material takes the new name, found by the parameter's expression guid.
	UMaterialExpressionScalarParameter* Roughness = AddExpression<UMaterialExpressionScalarParameter>(*Material);
	Roughness->ParameterName = TEXT("Roughness");
	Roughness->ExpressionGUID = FGuid::NewGuid();
	Material->GetEditorOnlyData()->Roughness.Connect(0, Roughness);
	Material->UpdateCachedExpressionData();
	FScalarParameterValue& Override = Child->ScalarParameterValues.AddDefaulted_GetRef();
	Override.ParameterInfo.Name = TEXT("OldRoughness");
	Override.ExpressionGUID = Roughness->ExpressionGUID;
	TestTrue(TEXT("A renamed parameter is updated"), ChildExtension.UpdateParameters());
	TestEqual(TEXT("The override takes the parameter's new name"), Child->ScalarParameterValues[0].ParameterInfo.Name, FName(TEXT("Roughness")));
	TestFalse(TEXT("An updated override has nothing more to update"), ChildExtension.UpdateParameters());

	// The state of an instance hashes the parameter state of every constant instance above it.
	const uint32 CRCBefore = Child->ComputeAllStateCRC();
	Parent->GetPartial<FMaterialInstanceConstantBuildData>().ParameterStateId = FGuid::NewGuid();
	TestNotEqual(TEXT("A new parameter state of the parent changes the child's state"), Child->ComputeAllStateCRC(), CRCBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialBuildExtensionRecacheTest,
	"System.Engine.Materials.BuildExtension.Recache",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialBuildExtensionRecacheTest::RunTest(const FString& Parameters)
{
	using namespace MaterialBuildExtensionTests;

	TStrongObjectPtr<UMaterial> Material = CreateMaterial();
	TStrongObjectPtr<UMaterialInstanceConstant> Instance = CreateInstance(*Material);
	Instance->UpdateOverridableBaseProperties();

	// A new material has no resource to render with until its shaders are cached, which recaching every material does.
	UTEST_NULL(TEXT("A new material has no resource for the running shader platform"), Material->GetMaterialResource(GMaxRHIShaderPlatform));
	const bool bTwoSided = !Instance->IsTwoSided();
	Material->TwoSided = bTwoSided;
	{
		// Every loaded material gets new shader maps, so the render state of every primitive is rebuilt once they are cached.
		FGlobalComponentRecreateRenderStateContext RecreateRenderState;
		UE::Materials::FMaterialShaderRecache::CacheAllMaterials(false, false);
		UE::Materials::FMaterialShaderRecache::CacheAllMaterialInstances(false, false);
	}
	// Only a process that can render creates material resources.
	if (FApp::CanEverRender())
	{
		TestNotNull(TEXT("Recaching every material creates the resource of a loaded material"), Material->GetMaterialResource(GMaxRHIShaderPlatform));
	}
	// Recaching every instance refreshes the base properties each instance takes from its parent.
	TestEqual(TEXT("Recaching every instance refreshes a loaded instance's base properties from its parent"), Instance->IsTwoSided(), bTwoSided);

	// Recompiling one instance refreshes its base properties the same way.
	Material->TwoSided = !bTwoSided;
	Instance->ForceRecompileForRendering(EMaterialShaderPrecompileMode::None);
	TestEqual(TEXT("Recompiling an instance refreshes its base properties from its parent"), Instance->IsTwoSided(), !bTwoSided);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialBuildExtensionParentChangedTest,
	"System.Engine.Materials.BuildExtension.ParentChanged",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialBuildExtensionParentChangedTest::RunTest(const FString& Parameters)
{
	using namespace MaterialBuildExtensionTests;

	TStrongObjectPtr<UMaterial> Material = CreateMaterial();
	TStrongObjectPtr<UMaterialInstanceConstant> FinalInstance = CreateInstance(*Material);
	FinalInstance->bFinal = true;
	TStrongObjectPtr<UMaterialInstanceConstant> Middle = CreateInstance(*Material);
	TStrongObjectPtr<UMaterialInstanceConstant> Child = CreateInstance(*Middle);
	Child->ValidateStaticPermutationAllowed();
	UTEST_FALSE(TEXT("The child starts allowed to permute"), static_cast<bool>(Child->bDisallowStaticParameterPermutations));

	// When an instance gets a final ancestor, the static permutation rules of its loaded descendants are enforced again.
	Middle->Parent = FinalInstance.Get();
	Middle->GetPartial<FMaterialInterfaceExtension>().OnParentChangedEditor();
	TestTrue(TEXT("A descendant of an instance that gets a final ancestor is disallowed from permuting"), static_cast<bool>(Child->bDisallowStaticParameterPermutations));

	Middle->Parent = Material.Get();
	Middle->GetPartial<FMaterialInterfaceExtension>().OnParentChangedEditor();
	TestFalse(TEXT("A descendant of an instance that loses its final ancestor may permute again"), static_cast<bool>(Child->bDisallowStaticParameterPermutations));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialBuildExtensionUsageTest,
	"System.Engine.Materials.BuildExtension.Usage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialBuildExtensionUsageTest::RunTest(const FString& Parameters)
{
	using namespace MaterialBuildExtensionTests;

	if (!GIsEditor || FApp::IsGame())
	{
		AddInfo(TEXT("Skipped: usage flags are only set automatically in the editor."));
		return true;
	}

	// A surface material that may set its usage flags in the editor turns a missing one on when it is used that way.
	TStrongObjectPtr<UMaterial> Material = CreateMaterial();
	Material->MaterialDomain = MD_Surface;
	Material->bAutomaticallySetUsageInEditor = true;
	Material->SetUsageByFlag(MATUSAGE_SkeletalMesh, false);
	TestTrue(TEXT("A material that may set its usage flags can be used with skeletal meshes"), Material->SetMaterialUsage(MATUSAGE_SkeletalMesh));
	TestTrue(TEXT("The material has the usage flag"), Material->GetUsageByFlag(MATUSAGE_SkeletalMesh));

	// Without permission the flag stays off, with a warning that the default material renders in its place.
	AddExpectedMessage(TEXT("missing usage flag"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1, false);
	Material->bAutomaticallySetUsageInEditor = false;
	Material->SetUsageByFlag(MATUSAGE_StaticLighting, false);
	TestFalse(TEXT("A material that may not set its usage flags cannot be used that way"), Material->SetMaterialUsage(MATUSAGE_StaticLighting));
	TestFalse(TEXT("The material does not get the usage flag"), Material->GetUsageByFlag(MATUSAGE_StaticLighting));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialBuildExtensionClearFinalStashTest,
	"System.Engine.Materials.BuildExtension.ClearFinalStash",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialBuildExtensionClearFinalStashTest::RunTest(const FString& Parameters)
{
	using namespace MaterialBuildExtensionTests;

	// An override that changes shader code, made below a final instance, is stashed until the final ancestor goes away.
	TStrongObjectPtr<UMaterial> Material = CreateMaterial();
	TStrongObjectPtr<UMaterialInstanceConstant> FinalInstance = CreateInstance(*Material);
	FinalInstance->bFinal = true;
	TStrongObjectPtr<UMaterialInstanceConstant> Child = CreateInstance(*FinalInstance);
	Child->BasePropertyOverrides.bOverride_TwoSided = true;
	Child->BasePropertyOverrides.TwoSided = true;
	Child->EnforceFinal();
	UTEST_TRUE(TEXT("The child starts with its override stashed"), Child->HasStashedStaticPermutationOverrides());

	// Clearing the static parameters of an instance clears its stash, so the override does not come back.
	Child->GetPartial<FMaterialInterfaceExtension>().ClearFinalStash();
	TestFalse(TEXT("Nothing is stashed after the stash is cleared"), Child->HasStashedStaticPermutationOverrides());

	FinalInstance->bFinal = false;
	TestFalse(TEXT("Nothing is put back when the final ancestor goes away"), Child->EnforceFinal());
	TestFalse(TEXT("The two sided override is gone"), static_cast<bool>(Child->BasePropertyOverrides.bOverride_TwoSided));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
