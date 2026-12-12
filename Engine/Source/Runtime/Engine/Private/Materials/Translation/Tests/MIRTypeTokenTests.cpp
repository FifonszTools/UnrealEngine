// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "MIR/MIREmitter.h"
#include "MIR/MIRModule.h"
#include "MIR/MIRUserData.h"
#include "MIR/MIRValues.h"
#include "MIR/Tests/MIRTestUtils.h"
#include "Misc/MemStack.h"

// The MIR type tokens, which key externs, user data and user types, are the same in Engine as in MaterialBuild, so the
// values one module emits or sets are found and merged by the other. Only a modular build has two modules to compare; a
// monolithic one runs the same checks within one binary.
namespace UE::MIRTypeTokenTests
{

// The same hash MaterialBuild's MIRTestUtils.cpp checks: the name without a class or struct keyword.
static_assert(MIR::GetTypeToken<UE::MIRTests::FTestInputExtern>() == MIR::HashTypeName("UE::MIRTests::FTestInputExtern"));

} // namespace UE::MIRTypeTokenTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMIRTypeTokensAcrossModulesTest, "System.Engine.MIR.TypeTokensAcrossModules", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMIRTypeTokensAcrossModulesTest::RunTest(const FString& Parameters)
{
	using namespace UE::MIRTests;

	FMemMark MemMark{ FMemStack::Get() };
	MIR::FModule Module;
	FTestErrorCollector Frontend;
	FTestEmitter Em{ { .Module = &Module, .Frontend = &Frontend }, /*bCompatibilityMode*/ false };

	const MIR::FValueRef FromMaterialBuild = EmitTestInputFromMaterialBuild(Em);
	const MIR::FValueRef FromEngine = Em.Extern<FTestInputExtern>({});
	UTEST_TRUE(TEXT("MaterialBuild emits the extern"), FromMaterialBuild.IsValid());
	UTEST_TRUE(TEXT("The same pure extern emitted from Engine and from MaterialBuild is one value"), FromEngine.Value == FromMaterialBuild.Value);
	UTEST_NOT_NULL(TEXT("Engine reads the definition of an extern MaterialBuild emitted"), FromMaterialBuild->AsExternDefinition<FTestInputExtern>());

	SetTestUserDataFromMaterialBuild(Em.ModuleUserData(), 42);
	const FTestUserData* UserData = Em.ModuleUserData().Get<FTestUserData>();
	UTEST_NOT_NULL(TEXT("Engine finds the user data MaterialBuild set"), UserData);
	UTEST_EQUAL(TEXT("Engine reads the value MaterialBuild set"), UserData ? UserData->Value : 0, 42);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
