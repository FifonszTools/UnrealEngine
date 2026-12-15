// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/StaticMesh.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

#if WITH_DEV_AUTOMATION_TESTS

/**
 * GetStaticMeshDescription is a Blueprint function of UStaticMesh in every build, games included, although an Engine partial declares it:
 * Blueprint call nodes in cooked games find it on the class and call it through ProcessEvent. A mesh without source models returns null,
 * as every mesh does in a game.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshScriptFunctionsTest, "System.Engine.StaticMesh.ScriptFunctions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FStaticMeshScriptFunctionsTest::RunTest(const FString& Parameters)
{
	UFunction* Function = UStaticMesh::StaticClass()->FindFunctionByName(TEXT("GetStaticMeshDescription"));
	UTEST_NOT_NULL(TEXT("UStaticMesh has the function GetStaticMeshDescription"), Function);
	UTEST_TRUE(TEXT("It is a Blueprint-callable function of UStaticMesh"), Function->GetOuter() == UStaticMesh::StaticClass() && Function->HasAnyFunctionFlags(FUNC_BlueprintCallable));
	UTEST_FALSE(TEXT("It isn't editor-only"), Function->HasAnyFunctionFlags(FUNC_EditorOnly));

	UStaticMesh* Mesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
	TArray<uint8> Parms;
	Parms.SetNumZeroed(Function->ParmsSize);
	Function->InitializeStruct(Parms.GetData());
	CastFieldChecked<FIntProperty>(Function->FindPropertyByName(TEXT("LODIndex")))->SetPropertyValue_InContainer(Parms.GetData(), 0);
	// A non-null return value before the call shows that the call wrote it
	FObjectProperty* ReturnProperty = CastFieldChecked<FObjectProperty>(Function->GetReturnProperty());
	ReturnProperty->SetObjectPropertyValue_InContainer(Parms.GetData(), Mesh);
	Mesh->ProcessEvent(Function, Parms.GetData());
	const UObject* Result = ReturnProperty->GetObjectPropertyValue_InContainer(Parms.GetData());
	Function->DestroyStruct(Parms.GetData());
	UTEST_NULL(TEXT("A mesh without source models returns null"), Result);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
