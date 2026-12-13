// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "MaterialCacheAttemptValidation.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionCollectionTransform.h"
#include "Materials/MaterialExpressionMaterialAttributeLayers.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionInstance.h"
#include "Materials/MaterialLayersFunctions.h"
#include "Materials/MaterialParameterCollection.h"
#include "RHIGlobals.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

/**
 * What a shader cache attempt depends on through the Engine expressions and functions that name other assets: a collection
 * transform's parameter collection, a layers node's default layers, and a function instance's parent. Each expression reports
 * its dependency, and an attempt captured on the material is rejected once that dependency changes and valid again once it is
 * restored. The material does not need to render, so the test runs in any editor.
 */
namespace MaterialCacheAttemptDependencyTests
{
	template <typename ExpressionType>
	static ExpressionType* AddExpression(UMaterial& InOutMaterial)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&InOutMaterial);
		InOutMaterial.GetEditorOnlyData()->ExpressionCollection.Expressions.Add(Expression);
		Expression->Material = &InOutMaterial;
		return Expression;
	}

	static TStrongObjectPtr<UMaterialFunction> CreateFunction(EMaterialFunctionUsage InUsage)
	{
		TStrongObjectPtr<UMaterialFunction> Function(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
		Function->SetMaterialFunctionUsage(InUsage);
		Function->StateId = FGuid::NewGuid();
		return Function;
	}

	static FMaterialShaderMapId BuildShaderMapId(FMaterialResource& InResource)
	{
		FMaterialShaderMapId ShaderMapId;
		InResource.BuildShaderMapId(ShaderMapId, nullptr);
		return ShaderMapId;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCacheAttemptDependencyTest,
	"System.Engine.Materials.AsyncCacheRecovery.AttemptValidation.EngineExpressionDependencies",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialCacheAttemptDependencyTest::RunTest(const FString& Parameters)
{
	using namespace MaterialCacheAttemptDependencyTests;

	TStrongObjectPtr<UMaterialParameterCollection> Collection(NewObject<UMaterialParameterCollection>(GetTransientPackage(), NAME_None, RF_Transient));
	Collection->StateId = FGuid::NewGuid();
	TStrongObjectPtr<UMaterialFunction> Layer = CreateFunction(EMaterialFunctionUsage::MaterialLayer);
	TStrongObjectPtr<UMaterialFunction> OtherLayer = CreateFunction(EMaterialFunctionUsage::MaterialLayer);
	TStrongObjectPtr<UMaterialFunction> Parent = CreateFunction(EMaterialFunctionUsage::Default);
	TStrongObjectPtr<UMaterialFunction> OtherParent = CreateFunction(EMaterialFunctionUsage::Default);
	TStrongObjectPtr<UMaterialFunctionInstance> Instance(NewObject<UMaterialFunctionInstance>(GetTransientPackage(), NAME_None, RF_Transient));
	Instance->SetParent(Parent.Get());
	Instance->StateId = FGuid::NewGuid();

	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	Material->bUseMaterialAttributes = true;

	UMaterialExpressionCollectionTransform* Transform = AddExpression<UMaterialExpressionCollectionTransform>(*Material);
	Transform->Collection = Collection.Get();

	UMaterialExpressionMaterialAttributeLayers* Layers = AddExpression<UMaterialExpressionMaterialAttributeLayers>(*Material);
	FMaterialLayersFunctions Stack;
	Stack.AddDefaultBackgroundLayer();
	Stack.Layers[0] = Layer.Get();
	Layers->DefaultLayers = Stack;

	UMaterialExpressionMaterialFunctionCall* Call = AddExpression<UMaterialExpressionMaterialFunctionCall>(*Material);
	Call->MaterialFunction = Instance.Get();

	// Each expression names the asset it depends on, and only that one.
	const UMaterialExpression::FCacheAttemptDependency TransformDependency = Transform->GetCacheAttemptDependency();
	TestTrue(TEXT("A collection transform depends on its collection"), TransformDependency.Collection == Collection.Get());
	TestNull(TEXT("A collection transform depends on no function"), TransformDependency.Function);
	TestNull(TEXT("A collection transform depends on no layers"), TransformDependency.DefaultLayers);

	const UMaterialExpression::FCacheAttemptDependency LayersDependency = Layers->GetCacheAttemptDependency();
	TestTrue(TEXT("A layers node depends on its default layers"), LayersDependency.DefaultLayers == &Layers->DefaultLayers);
	TestNull(TEXT("A layers node depends on no function"), LayersDependency.Function);
	TestNull(TEXT("A layers node depends on no collection"), LayersDependency.Collection);

	TestTrue(TEXT("A call to a function instance depends on the instance"), Call->GetCacheAttemptDependency().Function == Instance.Get());

	// A function instance reports the parent it derives from; a plain function reports none.
	UMaterialFunctionInterface* ReportedParent = nullptr;
	TestTrue(TEXT("A function instance is an instance"), Instance->GetParentFunction(ReportedParent));
	TestTrue(TEXT("A function instance reports its parent"), ReportedParent == Parent.Get());
	TestFalse(TEXT("A plain function is not an instance"), Parent->GetParentFunction(ReportedParent));

	Material->UpdateCachedExpressionData();
	FMaterialResource Resource;
	Resource.SetMaterial(Material.Get(), nullptr, GMaxRHIShaderPlatform);

	// An attempt captured now is rejected once StateId changes, and valid again once it is restored.
	const auto ExpectRejectedWhileChanged = [this, &Resource](const TCHAR* Dependency, FGuid& StateId)
	{
		const FMaterialCacheAttemptValidation Validation(Resource, BuildShaderMapId(Resource));
		FString Reason;
		TestTrue(FString::Printf(TEXT("An attempt is valid before the %s changes"), Dependency), Validation.IsValid(Resource, Reason));

		const FGuid OriginalStateId = StateId;
		StateId = FGuid::NewGuid();
		TestFalse(FString::Printf(TEXT("An attempt is rejected once the %s changes"), Dependency), Validation.IsValid(Resource, Reason));

		StateId = OriginalStateId;
		TestTrue(FString::Printf(TEXT("An attempt is valid again once the %s is restored"), Dependency), Validation.IsValid(Resource, Reason));
	};
	ExpectRejectedWhileChanged(TEXT("transformed collection"), Collection->StateId);
	ExpectRejectedWhileChanged(TEXT("default layer function"), Layer->StateId);
	ExpectRejectedWhileChanged(TEXT("called function instance"), Instance->StateId);
	ExpectRejectedWhileChanged(TEXT("function instance's parent"), Parent->StateId);

	// The attempt follows the instance's live parent, so moving the instance to another parent rejects it too.
	{
		const FMaterialCacheAttemptValidation Validation(Resource, BuildShaderMapId(Resource));
		FString Reason;
		Instance->Parent = OtherParent.Get();
		TestFalse(TEXT("An attempt is rejected once the function instance has another parent"), Validation.IsValid(Resource, Reason));
		Instance->Parent = Parent.Get();
		TestTrue(TEXT("An attempt is valid again once the function instance's parent is restored"), Validation.IsValid(Resource, Reason));
	}

	// The attempt follows the material's layers as an edit leaves them: the node's default layers, recached into the static
	// parameters the shader map key uses. Replacing the layer function rejects it too.
	{
		const FMaterialCacheAttemptValidation Validation(Resource, BuildShaderMapId(Resource));
		FString Reason;
		Layers->DefaultLayers.Layers[0] = OtherLayer.Get();
		Material->UpdateCachedExpressionData();
		TestFalse(TEXT("An attempt is rejected once the default layer is another function"), Validation.IsValid(Resource, Reason));
		Layers->DefaultLayers.Layers[0] = Layer.Get();
		Material->UpdateCachedExpressionData();
		TestTrue(TEXT("An attempt is valid again once the default layer is restored"), Validation.IsValid(Resource, Reason));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
