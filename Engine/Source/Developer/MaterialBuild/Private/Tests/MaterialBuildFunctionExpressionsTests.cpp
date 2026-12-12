// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Materials/Material.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionEditorOnlyData.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

/**
 * A function call node takes its pins from the function it calls, keeps the links to an output whose name changed and
 * breaks the links to an output that was removed. Reading a function's inputs and outputs needs Engine's material build
 * host, so this runs in the editor; MaterialBuild's own tests cover the parts that need no function.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialBuildFunctionExpressionsTest, "System.Engine.Materials.FunctionExpressions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialBuildFunctionExpressionsTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMaterialFunction> Function(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
	auto AddFunctionExpression = [&Function]<typename T>(T* Expression)
	{
		Function->GetEditorOnlyData()->ExpressionCollection.AddExpression(Expression);
		Expression->Function = Function.Get();
		Expression->ConditionallyGenerateId(true);
		return Expression;
	};
	UMaterialExpressionFunctionInput* FunctionInput = AddFunctionExpression(NewObject<UMaterialExpressionFunctionInput>(Function.Get()));
	FunctionInput->InputName = TEXT("Value");
	UMaterialExpressionFunctionOutput* FunctionOutput = AddFunctionExpression(NewObject<UMaterialExpressionFunctionOutput>(Function.Get()));
	FunctionOutput->OutputName = TEXT("Result");

	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	UMaterialEditorOnlyData* EditorOnlyData = Material->GetEditorOnlyData();
	UMaterialExpressionMaterialFunctionCall* Call = NewObject<UMaterialExpressionMaterialFunctionCall>(Material.Get());
	Call->Material = Material.Get();
	EditorOnlyData->ExpressionCollection.AddExpression(Call);

	TestTrue(TEXT("A call without a function has no pins"), Call->FunctionInputs.IsEmpty() && Call->Outputs.IsEmpty());
	TestTrue(TEXT("Setting the function succeeds"), Call->SetMaterialFunction(Function.Get()));
	if (!TestEqual(TEXT("The call takes the function's input"), Call->FunctionInputs.Num(), 1)
		|| !TestEqual(TEXT("The call takes the function's output"), Call->Outputs.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("The input pin shows the input's name and type"), Call->GetInputName(0), FName(TEXT("Value (V3)")));
	TestEqual(TEXT("The output pin has the output's name"), Call->Outputs[0].OutputName, FName(TEXT("Result")));

	EditorOnlyData->BaseColor.Connect(0, Call);
	FunctionOutput->OutputName = TEXT("Renamed");
	Call->UpdateFromFunctionResource(false, false);
	TestEqual(TEXT("The output pin takes the new name"), Call->Outputs[0].OutputName, FName(TEXT("Renamed")));
	TestTrue(TEXT("The material keeps its link to the renamed output"), EditorOnlyData->BaseColor.Expression == Call);

	// FName comparison ignores case, but the editor shows the name, so a case-only rename must still refresh the pin.
	FunctionOutput->OutputName = TEXT("renamed");
	Call->UpdateFromFunctionResource(false, false);
	TestTrue(TEXT("The output pin takes a case-only rename"), Call->Outputs[0].OutputName.ToString().Equals(TEXT("renamed"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The material keeps its link through a case-only rename"), EditorOnlyData->BaseColor.Expression == Call);

	Function->GetEditorOnlyData()->ExpressionCollection.RemoveExpression(FunctionOutput);
	Call->UpdateFromFunctionResource(false, false);
	TestEqual(TEXT("The call drops the removed output"), Call->Outputs.Num(), 0);
	TestTrue(TEXT("The material's link to the removed output breaks"), EditorOnlyData->BaseColor.Expression == nullptr);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
