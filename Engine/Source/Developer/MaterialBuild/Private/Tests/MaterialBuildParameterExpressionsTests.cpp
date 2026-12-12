// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Materials/Material.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "UObject/Package.h"

/**
 * A material's parameter expressions get unique names within their class, an unnamed one gets the default name, and a
 * vector parameter names its channel outputs after its channel names.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialBuildParameterExpressionsTest, "System.Engine.Materials.ParameterExpressions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialBuildParameterExpressionsTest::RunTest(const FString& Parameters)
{
	UMaterial* Material = NewObject<UMaterial>(GetTransientPackage());
	TArray<TObjectPtr<UMaterialExpression>>& Expressions = Material->GetEditorOnlyData()->ExpressionCollection.Expressions;
	auto AddParameter = [Material, &Expressions]<typename T>(T* Expression, FName Name)
	{
		Expression->Material = Material;
		Expression->ParameterName = Name;
		Expressions.Add(Expression);
		return Expression;
	};

	const FName Foo(TEXT("Foo"));
	UMaterialExpressionScalarParameter* First = AddParameter(NewObject<UMaterialExpressionScalarParameter>(Material), Foo);
	UMaterialExpressionScalarParameter* Second = AddParameter(NewObject<UMaterialExpressionScalarParameter>(Material), Foo);
	UMaterialExpressionVectorParameter* Vector = AddParameter(NewObject<UMaterialExpressionVectorParameter>(Material), Foo);
	UMaterialExpressionScalarParameter* Unnamed = AddParameter(NewObject<UMaterialExpressionScalarParameter>(Material), NAME_None);

	Second->ValidateParameterName(false);
	TestEqual(TEXT("A second scalar named Foo gets the next free number"), Second->ParameterName, FName(TEXT("Foo"), 2));
	First->ValidateParameterName(false);
	TestEqual(TEXT("The first one keeps its name"), First->ParameterName, Foo);
	Vector->ValidateParameterName(false);
	TestEqual(TEXT("A vector may share a scalar's name"), Vector->ParameterName, Foo);
	Unnamed->ValidateParameterName(false);
	TestEqual(TEXT("An unnamed parameter gets the default name"), Unnamed->ParameterName, UMaterialExpressionParameter::ParameterDefaultName);

	TestEqual(TEXT("A new vector names its red output R"), Vector->Outputs[1].OutputName, FName(TEXT("R")));
	Vector->ChannelNames.R = INVTEXT("Red");
	Vector->ApplyChannelNames();
	TestEqual(TEXT("Its red output takes the channel name"), Vector->Outputs[1].OutputName, FName(TEXT("Red")));
	TestEqual(TEXT("Unnamed channels keep their letters"), Vector->Outputs[2].OutputName, FName(TEXT("G")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
