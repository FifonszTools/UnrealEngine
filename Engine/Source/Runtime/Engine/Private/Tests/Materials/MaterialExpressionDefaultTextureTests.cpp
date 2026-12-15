// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "AssetRegistry/AssetData.h"
#include "Engine/Texture2D.h"
#include "Engine/Texture2DArray.h"
#include "Engine/TextureCube.h"
#include "Engine/TextureCubeArray.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/TextureRenderTarget2DArray.h"
#include "Engine/TextureRenderTargetCube.h"
#include "Engine/TextureRenderTargetVolume.h"
#include "Engine/VolumeTexture.h"
#include "HAL/FileManager.h"
#include "Materials/MaterialExpressionAntialiasedTextureMask.h"
#include "Materials/MaterialExpressionTextureObject.h"
#include "Materials/MaterialExpressionTextureObjectParameter.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#include "Materials/MaterialExpressionTextureSampleParameterCube.h"
#include "Materials/MaterialExpressionTextureSampleParameterSubUV.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"

/**
 * A texture expression that starts with a default texture gets it from its constructor, on its class default object and on every
 * object of the class. Saved expressions only write a texture that differs from the class default, and on load the constructor's
 * texture stays when nothing is written. So the constructor must keep setting exactly this texture, or content saved with the
 * default loads with another one.
 */
namespace MaterialExpressionDefaultTextureTests
{
	static const TCHAR* DefaultTexture2DPath = TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture");
	static const TCHAR* DefaultTextureCubePath = TEXT("/Engine/EngineResources/DefaultTextureCube.DefaultTextureCube");

	/** Checks the class default object and a new object of Class. */
	static void TestClassDefaultTexture(FAutomationTestBase& Test, const UClass* Class, const UTexture* Expected)
	{
		const UMaterialExpressionTextureBase* Default = CastChecked<UMaterialExpressionTextureBase>(Class->GetDefaultObject());
		Test.TestTrue(FString::Printf(TEXT("%s's class default object has the default texture"), *Class->GetName()), Default->Texture == Expected);

		UMaterialExpressionTextureBase* Expression = NewObject<UMaterialExpressionTextureBase>(GetTransientPackage(), Class, NAME_None, RF_Transient);
		ON_SCOPE_EXIT
		{
			Expression->MarkAsGarbage();
		};
		Test.TestTrue(FString::Printf(TEXT("A new %s has the default texture"), *Class->GetName()), Expression->Texture == Expected);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialExpressionDefaultTextureTest,
	"System.Engine.Materials.ExpressionDefaults.DefaultTexture",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialExpressionDefaultTextureTest::RunTest(const FString& Parameters)
{
	using namespace MaterialExpressionDefaultTextureTests;

	const UTexture2D* DefaultTexture2D = LoadObject<UTexture2D>(nullptr, DefaultTexture2DPath);
	const UTextureCube* DefaultTextureCube = LoadObject<UTextureCube>(nullptr, DefaultTextureCubePath);
	UTEST_NOT_NULL(TEXT("The default 2D texture loads"), DefaultTexture2D);
	UTEST_NOT_NULL(TEXT("The default cube texture loads"), DefaultTextureCube);

	TestClassDefaultTexture(*this, UMaterialExpressionTextureSampleParameter2D::StaticClass(), DefaultTexture2D);
	TestClassDefaultTexture(*this, UMaterialExpressionTextureSampleParameterSubUV::StaticClass(), DefaultTexture2D);
	TestClassDefaultTexture(*this, UMaterialExpressionAntialiasedTextureMask::StaticClass(), DefaultTexture2D);
	TestClassDefaultTexture(*this, UMaterialExpressionTextureObject::StaticClass(), DefaultTexture2D);
	TestClassDefaultTexture(*this, UMaterialExpressionTextureObjectParameter::StaticClass(), DefaultTexture2D);
	TestClassDefaultTexture(*this, UMaterialExpressionTextureSampleParameterCube::StaticClass(), DefaultTextureCube);

	// Plugin subclasses inherit the parameter's constructor; they are checked when their plugin is loaded.
	const TCHAR* PluginClassPaths[] =
	{
		TEXT("/Script/Paper2D.MaterialExpressionSpriteTextureSampler"),
		TEXT("/Script/InterchangeImport.MaterialExpressionMaterialXTextureSampleParameterBlur"),
	};
	for (const TCHAR* ClassPath : PluginClassPaths)
	{
		if (const UClass* PluginClass = FindObject<UClass>(FTopLevelAssetPath(ClassPath)))
		{
			TestClassDefaultTexture(*this, PluginClass, DefaultTexture2D);
		}
		else
		{
			AddInfo(FString::Printf(TEXT("%s is not loaded, not checked"), ClassPath));
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialExpressionDefaultTextureRoundTripTest,
	"System.Engine.Materials.ExpressionDefaults.DefaultTextureRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

/**
 * Saves texture expressions that keep their default texture, that have another texture and that have none, and loads them
 * back: each must load with the texture it was saved with.
 */
bool FMaterialExpressionDefaultTextureRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace MaterialExpressionDefaultTextureTests;

	UTexture2D* DefaultTexture2D = LoadObject<UTexture2D>(nullptr, DefaultTexture2DPath);
	UTextureCube* DefaultTextureCube = LoadObject<UTextureCube>(nullptr, DefaultTextureCubePath);
	UTexture2D* OtherTexture2D = LoadObject<UTexture2D>(nullptr, TEXT("/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture"));
	UTEST_NOT_NULL(TEXT("The default 2D texture loads"), DefaultTexture2D);
	UTEST_NOT_NULL(TEXT("The default cube texture loads"), DefaultTextureCube);
	UTEST_NOT_NULL(TEXT("The other 2D texture loads"), OtherTexture2D);

	struct FCase
	{
		const TCHAR* Name;
		UClass* Class;
		UTexture* Texture;
	};
	const FCase Cases[] =
	{
		{ TEXT("Param2DDefault"), UMaterialExpressionTextureSampleParameter2D::StaticClass(), DefaultTexture2D },
		{ TEXT("Param2DOther"), UMaterialExpressionTextureSampleParameter2D::StaticClass(), OtherTexture2D },
		{ TEXT("Param2DNone"), UMaterialExpressionTextureSampleParameter2D::StaticClass(), nullptr },
		{ TEXT("TextureObjectDefault"), UMaterialExpressionTextureObject::StaticClass(), DefaultTexture2D },
		{ TEXT("TextureObjectNone"), UMaterialExpressionTextureObject::StaticClass(), nullptr },
		{ TEXT("ParamCubeDefault"), UMaterialExpressionTextureSampleParameterCube::StaticClass(), DefaultTextureCube },
		{ TEXT("ParamCubeNone"), UMaterialExpressionTextureSampleParameterCube::StaticClass(), nullptr },
	};

	const FString PackageName = TEXT("/Temp/Automation/MaterialExpressionDefaultTextureRoundTrip");
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	IFileManager::Get().Delete(*Filename, /*RequireExists=*/false, /*EvenReadOnly=*/true);
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*Filename, /*RequireExists=*/false, /*EvenReadOnly=*/true);
	};

	{
		UPackage* Package = CreatePackage(*PackageName);
		TArray<UObject*> SavedObjects;
		for (const FCase& Case : Cases)
		{
			UMaterialExpressionTextureBase* Expression = NewObject<UMaterialExpressionTextureBase>(Package, Case.Class, Case.Name, RF_Public | RF_Standalone);
			Expression->Texture = Case.Texture;
			SavedObjects.Add(Expression);
		}

		// Moves the saved objects out of the way, so the load reads them from the file, also when the save fails.
		ON_SCOPE_EXIT
		{
			for (UObject* Saved : SavedObjects)
			{
				Saved->ClearFlags(RF_Public | RF_Standalone);
				Saved->MarkAsGarbage();
			}
			Package->Rename(*MakeUniqueObjectName(nullptr, UPackage::StaticClass(), TEXT("/Temp/Automation/MaterialExpressionDefaultTextureRoundTripSaved")).ToString(),
				nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
			Package->MarkAsGarbage();
		};

		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Standalone;
		SaveArgs.SaveFlags = SAVE_NoError;
		UTEST_TRUE(TEXT("The package saves"), UPackage::SavePackage(Package, nullptr, *Filename, SaveArgs));
	}

	UPackage* Loaded = LoadPackage(nullptr, *PackageName, LOAD_None);
	UTEST_NOT_NULL(TEXT("The package loads"), Loaded);
	ON_SCOPE_EXIT
	{
		// Releases the file the load opened, so it can be deleted.
		ResetLoaders(Loaded);
		ForEachObjectWithPackage(Loaded, [](UObject* Object)
		{
			Object->ClearFlags(RF_Public | RF_Standalone);
			Object->MarkAsGarbage();
			return true;
		});
		Loaded->MarkAsGarbage();
	};

	for (const FCase& Case : Cases)
	{
		const UMaterialExpressionTextureBase* Expression = FindObject<UMaterialExpressionTextureBase>(Loaded, Case.Name);
		if (!TestNotNull(FString::Printf(TEXT("%s loads"), Case.Name), Expression))
		{
			continue;
		}
		TestTrue(FString::Printf(TEXT("%s loads with the texture it was saved with"), Case.Name), Expression->Texture == Case.Texture);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialExpressionTextureClassTest,
	"System.Engine.Materials.ExpressionDefaults.TextureClasses",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

/**
 * The texture expressions tell texture classes apart, some of them Engine classes they find by path: the asset picker filters of
 * the 2D and cube parameters, the output type of Texture Object, the texture checks of the parameters, and the default texture
 * they set on request.
 */
bool FMaterialExpressionTextureClassTest::RunTest(const FString& Parameters)
{
	using namespace MaterialExpressionDefaultTextureTests;

	UMaterialExpressionTextureSampleParameter2D* Param2D = NewObject<UMaterialExpressionTextureSampleParameter2D>(GetTransientPackage(), NAME_None, RF_Transient);
	UMaterialExpressionTextureSampleParameterCube* ParamCube = NewObject<UMaterialExpressionTextureSampleParameterCube>(GetTransientPackage(), NAME_None, RF_Transient);
	UMaterialExpressionAntialiasedTextureMask* Mask = NewObject<UMaterialExpressionAntialiasedTextureMask>(GetTransientPackage(), NAME_None, RF_Transient);
	UMaterialExpressionTextureSampleParameterSubUV* SubUV = NewObject<UMaterialExpressionTextureSampleParameterSubUV>(GetTransientPackage(), NAME_None, RF_Transient);
	UMaterialExpressionTextureObject* TextureObject = NewObject<UMaterialExpressionTextureObject>(GetTransientPackage(), NAME_None, RF_Transient);
	TArray<UObject*> Created = { Param2D, ParamCube, Mask, SubUV, TextureObject };
	ON_SCOPE_EXIT
	{
		for (UObject* Object : Created)
		{
			Object->MarkAsGarbage();
		}
	};

	// Asset picker filters.
	struct FFilterCase
	{
		UClass* Class;
		bool bAllowedIn2D;
		bool bAllowedInCube;
	};
	const FFilterCase FilterCases[] =
	{
		{ UTexture2D::StaticClass(), true, false },
		{ UTextureRenderTarget2D::StaticClass(), true, false },
		{ UTexture2DArray::StaticClass(), false, false },
		{ UTextureCube::StaticClass(), false, true },
		{ UTextureCubeArray::StaticClass(), false, false },
		{ UVolumeTexture::StaticClass(), false, false },
		{ UTextureRenderTarget2DArray::StaticClass(), false, false },
		{ UTextureRenderTargetCube::StaticClass(), false, true },
		{ UTextureRenderTargetVolume::StaticClass(), false, false },
	};
	for (const FFilterCase& Case : FilterCases)
	{
		const FAssetData AssetData(TEXT("/Temp/Automation/TextureClassAsset"), TEXT("/Temp/Automation"), TEXT("TextureClassAsset"), Case.Class->GetClassPathName());
		TestEqual(FString::Printf(TEXT("The 2D parameter's picker allows %s"), *Case.Class->GetName()), Param2D->IsAllowedTextureAsset(AssetData), Case.bAllowedIn2D);
		TestEqual(FString::Printf(TEXT("The cube parameter's picker allows %s"), *Case.Class->GetName()), ParamCube->IsAllowedTextureAsset(AssetData), Case.bAllowedInCube);
	}

	// Texture Object's output type, and the parameters' texture checks.
	struct FTextureCase
	{
		UClass* Class;
		EMaterialValueType OutputType;
		bool bValidIn2D;
		bool bValidInCube;
	};
	const FTextureCase TextureCases[] =
	{
		{ UTexture2D::StaticClass(), MCT_Texture2D, true, false },
		{ UTextureCube::StaticClass(), MCT_TextureCube, false, true },
		{ UTexture2DArray::StaticClass(), MCT_Texture2DArray, false, false },
		{ UTextureCubeArray::StaticClass(), MCT_TextureCubeArray, false, false },
		{ UVolumeTexture::StaticClass(), MCT_VolumeTexture, false, false },
	};
	for (const FTextureCase& Case : TextureCases)
	{
		UTexture* Texture = NewObject<UTexture>(GetTransientPackage(), Case.Class, NAME_None, RF_Transient);
		Created.Add(Texture);
		const FString ClassName = Case.Class->GetName();

		TextureObject->Texture = Texture;
		TestEqual(FString::Printf(TEXT("Texture Object with a %s outputs its type"), *ClassName), static_cast<int64>(TextureObject->GetOutputValueType(0)), static_cast<int64>(Case.OutputType));

		FString Message;
		TestEqual(FString::Printf(TEXT("The 2D parameter accepts %s"), *ClassName), Param2D->TextureIsValid(Texture, Message), Case.bValidIn2D);
		TestEqual(FString::Printf(TEXT("Parameter SubUV accepts %s"), *ClassName), SubUV->TextureIsValid(Texture, Message), Case.bValidIn2D);
		TestEqual(FString::Printf(TEXT("Antialiased Texture Mask accepts %s"), *ClassName), Mask->TextureIsValid(Texture, Message), Case.bValidIn2D);
		TestEqual(FString::Printf(TEXT("The cube parameter accepts %s"), *ClassName), ParamCube->TextureIsValid(Texture, Message), Case.bValidInCube);
	}
	FString Message;
	TestFalse(TEXT("The 2D parameter rejects no texture"), Param2D->TextureIsValid(nullptr, Message));
	TestFalse(TEXT("The cube parameter rejects no texture"), ParamCube->TextureIsValid(nullptr, Message));

	// The default texture set on request.
	const UTexture2D* DefaultTexture2D = LoadObject<UTexture2D>(nullptr, DefaultTexture2DPath);
	const UTextureCube* DefaultTextureCube = LoadObject<UTextureCube>(nullptr, DefaultTextureCubePath);
	UTEST_NOT_NULL(TEXT("The default 2D texture loads"), DefaultTexture2D);
	UTEST_NOT_NULL(TEXT("The default cube texture loads"), DefaultTextureCube);
	Param2D->Texture = nullptr;
	ParamCube->Texture = nullptr;
	Mask->Texture = nullptr;
	Param2D->SetDefaultTexture();
	ParamCube->SetDefaultTexture();
	Mask->SetDefaultTexture();
	TestTrue(TEXT("The 2D parameter sets the default 2D texture"), Param2D->Texture == DefaultTexture2D);
	TestTrue(TEXT("The cube parameter sets the default cube texture"), ParamCube->Texture == DefaultTextureCube);
	TestTrue(TEXT("Antialiased Texture Mask sets the default 2D texture"), Mask->Texture == DefaultTexture2D);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
