// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/Engine.h"
#include "Engine/Texture.h"
#include "Misc/AutomationTest.h"
#include "Tests/Loading/AsyncLoadingTests_Shared.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#if WITH_DEV_AUTOMATION_TESTS

#undef TEST_NAME_ROOT
#define TEST_NAME_ROOT "System.Engine.Loading"

namespace UE::Engine::Tests::ScriptPackage
{
	static const TCHAR* ClassPath = TEXT("/Script/Engine.ScriptPackageTestObject");

	/** Sets an int property of an object by name; RenderAssets' test types aren't exported */
	static void SetIntProperty(void* Container, const UStruct* Struct, FName Name, int32 Value)
	{
		if (const FIntProperty* Property = CastField<FIntProperty>(Struct->FindPropertyByName(Name)))
		{
			Property->SetPropertyValue_InContainer(Container, Value);
		}
	}

	static int32 GetIntProperty(const void* Container, const UStruct* Struct, FName Name)
	{
		const FIntProperty* Property = CastField<FIntProperty>(Struct->FindPropertyByName(Name));
		return Property ? Property->GetPropertyValue_InContainer(Container) : INDEX_NONE;
	}
}

/**
 * Types of RenderAssets with ScriptPackage=Engine are in the same /Script/Engine package as Engine's types,
 * and an object of them saves and loads with that path.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLoadingTests_ScriptPackage_TypesKeepEnginePath, TEXT(TEST_NAME_ROOT ".ScriptPackage.TypesKeepEnginePath"), EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FLoadingTests_ScriptPackage_TypesKeepEnginePath::RunTest(const FString& Parameters)
{
	using namespace UE::Engine::Tests::ScriptPackage;

	UClass* Class = FindObject<UClass>(nullptr, ClassPath);
	if (!TestNotNull(TEXT("RenderAssets' class is found at its Engine path"), Class))
	{
		return false;
	}
	UPackage* EnginePackage = UEngine::StaticClass()->GetOutermost();
	TestTrue(TEXT("RenderAssets' class is in Engine's package object"), Class->GetOutermost() == EnginePackage);
	TestEqual(TEXT("RenderAssets' own types stay in its package"), UTexture::StaticClass()->GetOutermost()->GetFName(), FName(TEXT("/Script/RenderAssets")));
	TestNotNull(TEXT("Struct at the Engine path"), FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.ScriptPackageTestStruct")));
	TestNotNull(TEXT("Enum at the Engine path"), FindObject<UEnum>(nullptr, TEXT("/Script/Engine.EScriptPackageTestEnum")));
	TestNotNull(TEXT("Interface at the Engine path"), FindObject<UClass>(nullptr, TEXT("/Script/Engine.ScriptPackageTestInterface")));
	TestFalse(TEXT("Engine's package keeps its flags"), EnginePackage->HasAnyPackageFlags(PKG_EditorOnly | PKG_Developer | PKG_UncookedOnly));
#if WITH_EDITORONLY_DATA
	// The GUID Engine's registration sets; RenderAssets' registration must not replace it
	const FGuid PackageGuid = EnginePackage->GetPersistentGuid();
	TestTrue(TEXT("Engine's package has a deterministic GUID"), PackageGuid.C == 0u && PackageGuid.D == 0u);
#endif

	const FStructProperty* StructProperty = CastField<FStructProperty>(Class->FindPropertyByName(TEXT("Struct")));
	if (!TestNotNull(TEXT("Struct property"), StructProperty))
	{
		return false;
	}

	FLoadingTestsScope LoadingTestScope(this,
		[Class, StructProperty](FLoadingTestsScope& Scope)
		{
			UObject* Inner = NewObject<UObject>(Scope.Object1, Class, TEXT("ScriptPackageObject"));
			SetIntProperty(StructProperty->ContainerPtrToValuePtr<void>(Inner), StructProperty->Struct, TEXT("Value"), 42);
			Scope.Object1->HardReference = Inner;
		});

	LoadingTestScope.LoadObjects();

	// The scope's object pointers are from before the garbage collection that unloaded them
	UAsyncLoadingTests_Shared* LoadedOuter = FindObject<UAsyncLoadingTests_Shared>(nullptr, FLoadingTestsScope::ObjectPath1);
	UObject* Loaded = LoadedOuter ? LoadedOuter->HardReference.Get() : nullptr;
	if (!TestNotNull(TEXT("The object of RenderAssets' class loads"), Loaded))
	{
		return false;
	}
	if (!TestTrue(TEXT("It loads with the class at the Engine path"), Loaded->GetClass() == Class))
	{
		return false;
	}
	TestEqual(TEXT("Its struct value loads"), GetIntProperty(StructProperty->ContainerPtrToValuePtr<void>(Loaded), StructProperty->Struct, TEXT("Value")), 42);
#if WITH_EDITORONLY_DATA
	TestEqual(TEXT("Engine's package GUID is unchanged"), EnginePackage->GetPersistentGuid(), PackageGuid);
#endif
	return true;
}

/**
 * The view types RenderScene declares with ScriptPackage=Engine, and the post-process enums RenderAssets declares,
 * are found at the /Script/Engine paths that saved properties of scene captures, post-process volumes and cameras use.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLoadingTests_ScriptPackage_ViewTypesKeepEnginePath, TEXT(TEST_NAME_ROOT ".ScriptPackage.ViewTypesKeepEnginePath"), EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FLoadingTests_ScriptPackage_ViewTypesKeepEnginePath::RunTest(const FString& Parameters)
{
	UPackage* EnginePackage = UEngine::StaticClass()->GetOutermost();

	const UScriptStruct* ExposureSettings = FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.ExposureSettings"));
	if (TestNotNull(TEXT("FExposureSettings at the Engine path"), ExposureSettings))
	{
		TestTrue(TEXT("FExposureSettings is in Engine's package object"), ExposureSettings->GetOuter() == EnginePackage);
		TestNotNull(TEXT("FExposureSettings keeps FixedEV100"), ExposureSettings->FindPropertyByName(TEXT("FixedEV100")));
		TestNotNull(TEXT("FExposureSettings keeps bFixed"), ExposureSettings->FindPropertyByName(TEXT("bFixed")));
	}

	const TCHAR* EnumPaths[] =
	{
		// RenderScene
		TEXT("/Script/Engine.ETranslucentSortPolicy"),
		TEXT("/Script/Engine.ESceneCaptureSource"),
		TEXT("/Script/Engine.ESceneCaptureCompositeMode"),
		TEXT("/Script/Engine.EAntiAliasingMethod"),
		TEXT("/Script/Engine.EViewModeIndex"),
		// RenderAssets
		TEXT("/Script/Engine.EDynamicGlobalIlluminationMethod"),
		TEXT("/Script/Engine.EReflectionMethod"),
	};
	for (const TCHAR* EnumPath : EnumPaths)
	{
		const UEnum* Enum = FindObject<UEnum>(nullptr, EnumPath);
		if (TestNotNull(FString::Printf(TEXT("%s is found"), EnumPath), Enum))
		{
			TestTrue(FString::Printf(TEXT("%s is in Engine's package object"), EnumPath), Enum->GetOuter() == EnginePackage);
			TestTrue(FString::Printf(TEXT("%s has its values"), EnumPath), Enum->NumEnums() > 1);
		}
	}
	return true;
}

// MaterialBuild is only in targets with the editor
#if WITH_EDITOR
/**
 * Types of the developer module MaterialBuild with ScriptPackage=Engine are in Engine's package without changing its flags,
 * and an object of them saves and loads in the editor with that path.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLoadingTests_ScriptPackage_DeveloperTypesKeepEnginePath, TEXT(TEST_NAME_ROOT ".ScriptPackage.DeveloperTypesKeepEnginePath"), EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FLoadingTests_ScriptPackage_DeveloperTypesKeepEnginePath::RunTest(const FString& Parameters)
{
	using namespace UE::Engine::Tests::ScriptPackage;

	UClass* Class = FindObject<UClass>(nullptr, TEXT("/Script/Engine.ScriptPackageDeveloperTestObject"));
	if (!TestNotNull(TEXT("MaterialBuild's class is found at its Engine path"), Class))
	{
		return false;
	}
	UPackage* EnginePackage = UEngine::StaticClass()->GetOutermost();
	TestTrue(TEXT("MaterialBuild's class is in Engine's package object"), Class->GetOutermost() == EnginePackage);
	TestTrue(TEXT("It is optional, so cooked games never need it"), Class->HasAnyClassFlags(CLASS_Optional));
	TestNotNull(TEXT("Struct at the Engine path"), FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.ScriptPackageDeveloperTestStruct")));
	TestNotNull(TEXT("Enum at the Engine path"), FindObject<UEnum>(nullptr, TEXT("/Script/Engine.EScriptPackageDeveloperTestEnum")));
	TestFalse(TEXT("Engine's package keeps its runtime flags"), EnginePackage->HasAnyPackageFlags(PKG_EditorOnly | PKG_Developer | PKG_UncookedOnly));

	const FStructProperty* StructProperty = CastField<FStructProperty>(Class->FindPropertyByName(TEXT("Struct")));
	if (!TestNotNull(TEXT("Struct property"), StructProperty))
	{
		return false;
	}

	// MaterialBuild constructs its NoExport structs in Engine's package, also one that no property uses
	const FStructProperty* NoExportProperty = CastField<FStructProperty>(Class->FindPropertyByName(TEXT("NoExportStruct")));
	if (!TestNotNull(TEXT("NoExport struct property"), NoExportProperty))
	{
		return false;
	}
	TestTrue(TEXT("NoExport struct at the Engine path"), FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.ScriptPackageDeveloperTestNoExportStruct")) == NoExportProperty->Struct);
	TestTrue(TEXT("NoExport struct in Engine's package object"), NoExportProperty->Struct->GetOuter() == EnginePackage);
	TestNull(TEXT("No NoExport struct at the MaterialBuild path"), FindObject<UScriptStruct>(nullptr, TEXT("/Script/MaterialBuild.ScriptPackageDeveloperTestNoExportStruct")));
	const UScriptStruct* UnusedNoExportStruct = FindObject<UScriptStruct>(nullptr, TEXT("/Script/Engine.ScriptPackageDeveloperTestUnusedNoExportStruct"));
	TestTrue(TEXT("Unused NoExport struct in Engine's package object"), UnusedNoExportStruct != nullptr && UnusedNoExportStruct->GetOuter() == EnginePackage);

	FLoadingTestsScope LoadingTestScope(this,
		[Class, StructProperty, NoExportProperty](FLoadingTestsScope& Scope)
		{
			UObject* Inner = NewObject<UObject>(Scope.Object1, Class, TEXT("ScriptPackageDeveloperObject"));
			SetIntProperty(StructProperty->ContainerPtrToValuePtr<void>(Inner), StructProperty->Struct, TEXT("Value"), 42);
			SetIntProperty(NoExportProperty->ContainerPtrToValuePtr<void>(Inner), NoExportProperty->Struct, TEXT("Value"), 7);
			Scope.Object1->HardReference = Inner;
		});

	LoadingTestScope.LoadObjects();

	UAsyncLoadingTests_Shared* LoadedOuter = FindObject<UAsyncLoadingTests_Shared>(nullptr, FLoadingTestsScope::ObjectPath1);
	UObject* Loaded = LoadedOuter ? LoadedOuter->HardReference.Get() : nullptr;
	if (!TestTrue(TEXT("The object of MaterialBuild's class loads with the class at the Engine path"), Loaded != nullptr && Loaded->GetClass() == Class))
	{
		return false;
	}
	TestEqual(TEXT("Its struct value loads"), GetIntProperty(StructProperty->ContainerPtrToValuePtr<void>(Loaded), StructProperty->Struct, TEXT("Value")), 42);
	TestEqual(TEXT("Its NoExport struct value loads"), GetIntProperty(NoExportProperty->ContainerPtrToValuePtr<void>(Loaded), NoExportProperty->Struct, TEXT("Value")), 7);
	return true;
}

#endif // WITH_EDITOR

#endif // WITH_DEV_AUTOMATION_TESTS
