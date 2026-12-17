// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EditorOnlyModuleClasses.h"
#include "TestHarness.h"
#include "UhtEditorClassTestTypes.h"
#include "UObject/Class.h"
#include "UObject/UObjectGlobals.h"

TEST_CASE("UHT EditorClassLeftOutWithoutEditor", "[CoreUObject][UHT]")
{
#if !WITH_EDITOR
	// The header of the class compiles without the generated code of the class, and the class isn't registered
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/FoundationTests.UhtEditorClassLeftOutTestObject")) == nullptr);
#endif
}

TEST_CASE("UHT EditorInterfaceLeftOutWithoutEditor", "[CoreUObject][UHT]")
{
#if !WITH_EDITOR
	// The header of the interface compiles without the generated code of the interface, and the interface isn't registered
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/FoundationTests.UhtEditorInterfaceLeftOutTest")) == nullptr);
#endif
}

TEST_CASE("UHT ComparedEditorOnlyInterfaceLeftOutWithoutEditor", "[CoreUObject][UHT]")
{
#if !WITH_EDITOR
	// #if WITH_EDITOR != 0 holds only with the editor, so the interface is left out like one inside #if WITH_EDITOR
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/FoundationTests.UhtComparedEditorOnlyInterfaceTest")) == nullptr);
#endif
}

TEST_CASE("UHT ModuleWithOnlyEditorClassesBuildsWithoutEditor", "[CoreUObject][UHT]")
{
#if !WITH_EDITOR
	// FoundationTestsEditorOnly links although UHT leaves out every class it declares, and the class isn't registered
	CHECK(FindObject<UClass>(nullptr, TEXT("/Script/FoundationTestsEditorOnly.EditorOnlyModuleTestObject")) == nullptr);
#endif
}
