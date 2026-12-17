// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/UhtEditorClassTestTypes.h"

#include "Misc/AutomationTest.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/StructuredArchiveAdapters.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

/**
 * An Engine class declared inside WITH_EDITOR registers in the editor with its MaterialBuild parent, and its properties
 * aren't editor-only unless they are inside their own WITH_EDITORONLY_DATA.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUhtEditorClassTest, "System.Engine.UHT.EditorClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FUhtEditorClassTest::RunTest(const FString& Parameters)
{
	UClass* Class = FindObject<UClass>(nullptr, TEXT("/Script/Engine.UhtEditorClassTestObject"));
	if (!TestNotNull(TEXT("The class is registered at its Engine path"), Class))
	{
		return false;
	}
	TestTrue(TEXT("It is the class of the C++ type"), Class == UUhtEditorClassTestObject::StaticClass());
	UClass* BaseClass = FindObject<UClass>(nullptr, TEXT("/Script/MaterialBuild.UhtEditorClassTestBase"));
	TestTrue(TEXT("Its parent is the MaterialBuild class"), BaseClass != nullptr && Class->GetSuperClass() == BaseClass);
	TestNotNull(TEXT("It has the parent's property"), Class->FindPropertyByName(TEXT("BaseValue")));

	const FStructProperty* StructProperty = CastField<FStructProperty>(Class->FindPropertyByName(TEXT("Struct")));
	if (TestNotNull(TEXT("Struct property"), StructProperty))
	{
		TestTrue(TEXT("Bound to the MaterialBuild struct"), StructProperty->Struct == FUhtEditorClassTestStruct::StaticStruct());
		TestFalse(TEXT("Not editor-only"), StructProperty->HasAnyPropertyFlags(CPF_EditorOnly));
	}
	const FObjectPropertyBase* OtherProperty = CastField<FObjectPropertyBase>(Class->FindPropertyByName(TEXT("Other")));
	if (TestNotNull(TEXT("Object property"), OtherProperty))
	{
		TestTrue(TEXT("Bound to the MaterialBuild class"), OtherProperty->PropertyClass == BaseClass);
	}
	const FProperty* EditorOnlyProperty = Class->FindPropertyByName(TEXT("EditorOnlyValue"));
	if (TestNotNull(TEXT("Property inside its own WITH_EDITORONLY_DATA"), EditorOnlyProperty))
	{
		TestTrue(TEXT("It stays editor-only"), EditorOnlyProperty->HasAnyPropertyFlags(CPF_EditorOnly));
	}
	TestNotNull(TEXT("Its default object is constructed"), Class->GetDefaultObject(false));

	UUhtEditorClassTestObject* Object = NewObject<UUhtEditorClassTestObject>(GetTransientPackage());
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	Object->Serialize(Writer);
	TestEqual(TEXT("Its Serialize override runs"), Object->SerializeCalls, 1);

	// The structured archive overload is the adapter UHT generates for the class's FArchive Serialize
	FMemoryWriter StructuredWriter(Bytes);
	FStructuredArchiveFromArchive StructuredArchive(StructuredWriter);
	Object->Serialize(StructuredArchive.GetSlot().EnterRecord());
	TestEqual(TEXT("The generated structured archive adapter calls it"), Object->SerializeCalls, 2);
	return true;
}

/** An Engine interface declared inside WITH_EDITOR registers in the editor, and a class there implements it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUhtEditorInterfaceTest, "System.Engine.UHT.EditorInterface", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FUhtEditorInterfaceTest::RunTest(const FString& Parameters)
{
	UClass* Interface = FindObject<UClass>(nullptr, TEXT("/Script/Engine.UhtEditorInterfaceTest"));
	if (!TestNotNull(TEXT("The interface is registered at its Engine path"), Interface))
	{
		return false;
	}
	TestTrue(TEXT("It is the class of the C++ type"), Interface == UUhtEditorInterfaceTest::StaticClass());
	TestTrue(TEXT("It is an interface"), Interface->HasAnyClassFlags(CLASS_Interface));
	TestTrue(TEXT("The editor class implements it"), UUhtEditorClassTestObject::StaticClass()->ImplementsInterface(Interface));

	UUhtEditorClassTestObject* Object = NewObject<UUhtEditorClassTestObject>(GetTransientPackage());
	const IUhtEditorInterfaceTest* Implementation = Cast<IUhtEditorInterfaceTest>(Object);
	if (TestNotNull(TEXT("Cast finds the native interface"), Implementation))
	{
		TestEqual(TEXT("Calls reach the implementation"), Implementation->GetEditorInterfaceValue(), 42);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
