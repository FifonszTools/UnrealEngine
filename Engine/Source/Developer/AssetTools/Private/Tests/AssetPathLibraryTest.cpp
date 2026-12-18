// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "AssetPathLibrary.h"
#include "AssetPathLibraryToolset.h"
#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetScriptingUtils.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "Components/SceneComponent.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Engine/World.h"
#include "Features/IModularFeatures.h"
#include "GameFramework/Actor.h"
#include "HAL/FileManager.h"
#include "IAssetTools.h"
#include "Interfaces/IPluginManager.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "ToolsetCore/ToolsetRegistrar.h"
#include "UObject/Class.h"
#include "UObject/Package.h"

BEGIN_DEFINE_SPEC(FAssetPathLibrarySpec, "System.AssetTools.AssetPathLibrary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	const FString PackagePath = TEXT("/Engine/BasicShapes/Cube");
	const FString ObjectPath = TEXT("/Engine/BasicShapes/Cube.Cube");
	const FString FolderPath = TEXT("/Engine/BasicShapes");

	/** A plugin of this editor, one whose friendly name is not its name when there is one, so that the two are told apart */
	static TSharedPtr<IPlugin> FindPluginToName()
	{
		TSharedPtr<IPlugin> Found;
		for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPlugins())
		{
			if (!Found)
			{
				Found = Plugin;
			}
			if (Plugin->GetFriendlyName() != Plugin->GetName())
			{
				return Plugin;
			}
		}
		return Found;
	}
END_DEFINE_SPEC(FAssetPathLibrarySpec)

void FAssetPathLibrarySpec::Define()
{
	Describe("ResolveAssetPath", [this]()
	{
		It("Keeps an internal asset path", [this]()
		{
			TestEqual(TEXT("Asset path"), UAssetPathLibrary::ResolveAssetPath(ObjectPath), FTopLevelAssetPath(ObjectPath));
			const FString ClassPath = UObject::StaticClass()->GetPathName();
			TestEqual(TEXT("Class path"), UAssetPathLibrary::ResolveAssetPath(ClassPath), FTopLevelAssetPath(ClassPath));
		});

		It("Takes a package path for its main asset", [this]()
		{
			TestEqual(TEXT("Package path"), UAssetPathLibrary::ResolveAssetPath(PackagePath), FTopLevelAssetPath(ObjectPath));
		});

		It("Takes a package path for a main asset that is not named after its package", [this]()
		{
			const FString OtherPackagePath = FString::Printf(TEXT("/Temp/AssetPathLibraryTest/Package_%s"), *FGuid::NewGuid().ToString());
			UObject* MainAsset = NewObject<USceneComponent>(CreatePackage(*OtherPackagePath), TEXT("OtherName"), RF_Public | RF_Standalone);
			IAssetRegistry::GetChecked().AssetCreated(MainAsset);
			ON_SCOPE_EXIT
			{
				IAssetRegistry::GetChecked().AssetDeleted(MainAsset);
				// Deleting its only asset leaves the package listed as an empty one, which nothing else would clear
				IAssetRegistry::GetChecked().RemoveEmptyPackage(FName(*OtherPackagePath));
				MainAsset->ClearFlags(RF_Public | RF_Standalone);
				MainAsset->MarkAsGarbage();
			};

			TestEqual(TEXT("Package path"), UAssetPathLibrary::ResolveAssetPath(OtherPackagePath), FTopLevelAssetPath(MainAsset));
		});

		It("Resolves virtual paths", [this]()
		{
			const FString VirtualObjectPath = AssetScriptingUtils::ConvertToVirtualPath(ObjectPath);
			if (VirtualObjectPath == ObjectPath)
			{
				AddWarning(TEXT("This editor shows engine content at its internal path, so no virtual path is resolved"));
			}
			TestEqual(TEXT("Virtual asset path"), UAssetPathLibrary::ResolveAssetPath(VirtualObjectPath), FTopLevelAssetPath(ObjectPath));
			TestEqual(TEXT("Virtual package path"), UAssetPathLibrary::ResolveAssetPath(AssetScriptingUtils::ConvertToVirtualPath(PackagePath)),
				FTopLevelAssetPath(ObjectPath));
		});

		It("Resolves a package path whose asset path is longer than a name can be", [this]()
		{
			// The package and the asset are names of their own, so only each of them is limited
			const FString AssetName = FString::ChrN(600, TEXT('a'));
			const FString LongPackagePath = TEXT("/Engine/") + AssetName;
			TestEqual(TEXT("Long package path"), UAssetPathLibrary::ResolveAssetPath(LongPackagePath),
				FTopLevelAssetPath(FName(LongPackagePath), FName(AssetName)));
		});

		It("Returns a null path for an empty or invalid path, or an object inside an asset", [this]()
		{
			TestTrue(TEXT("Empty path"), UAssetPathLibrary::ResolveAssetPath(FString()).IsNull());
			TestTrue(TEXT("Not a path"), UAssetPathLibrary::ResolveAssetPath(TEXT("Cube")).IsNull());
			TestTrue(TEXT("Above the root"), UAssetPathLibrary::ResolveAssetPath(TEXT("/Engine/../../Cube.Cube")).IsNull());
			TestTrue(TEXT("Object inside an asset"), UAssetPathLibrary::ResolveAssetPath(ObjectPath + TEXT(":BodySetup")).IsNull());
			TestTrue(TEXT("Doubled delimiters"), UAssetPathLibrary::ResolveAssetPath(TEXT("/Engine/BasicShapes/Cube.Cube..Bar")).IsNull());
			TestTrue(TEXT("Too long to parse"), UAssetPathLibrary::ResolveAssetPath(TEXT("/Engine/") + FString::ChrN(NAME_SIZE, TEXT('a'))).IsNull());
			TestTrue(TEXT("No asset name"), UAssetPathLibrary::ResolveAssetPath(PackagePath + TEXT(".None")).IsNull());
		});

		It("Raises a script error for a path it does not resolve", [this]()
		{
			{
				FScopedScriptExceptionCapture Capture;
				FScopedScriptExceptionCapture::CallWithinScriptContext([]()
					{
						UAssetPathLibrary::ResolveAssetPath(TEXT("Cube"));
					});
				TestTrue(TEXT("Not a path"), Capture.GetCapturedMessage().Contains(TEXT("is not the path of an asset or of a package")));
			}
			{
				FScopedScriptExceptionCapture Capture;
				FScopedScriptExceptionCapture::CallWithinScriptContext([this]()
					{
						UAssetPathLibrary::ResolveAssetPath(ObjectPath + TEXT(":BodySetup"));
					});
				TestTrue(TEXT("Object inside an asset"), Capture.GetCapturedMessage().Contains(TEXT("is the path of an object inside the asset")));
			}
			{
				FScopedScriptExceptionCapture Capture;
				FScopedScriptExceptionCapture::CallWithinScriptContext([this]()
					{
						UAssetPathLibrary::ResolveAssetPath(ObjectPath);
					});
				TestTrue(TEXT("None for a path it resolves"), Capture.GetCapturedMessage().IsEmpty());
			}
		});

		It("Takes a package path under a read-only root for its main asset", [this]()
		{
			TestEqual(TEXT("Package path"), UAssetPathLibrary::ResolveAssetPath(TEXT("/Temp/AssetPathLibraryTest/Lamp")),
				FTopLevelAssetPath(TEXT("/Temp/AssetPathLibraryTest/Lamp.Lamp")));
		});
	});

	Describe("A null path made by a script", [this]()
	{
		It("Is made from no path at all, for an asset path as for an object path, and raises nothing", [this]()
		{
			FScopedScriptExceptionCapture Capture;
			FScopedScriptExceptionCapture::CallWithinScriptContext([this]()
				{
					TestTrue(TEXT("Asset path"), UKismetSystemLibrary::MakeTopLevelAssetPath(FString(), FString()).IsNull());
					TestTrue(TEXT("Object path"), UKismetSystemLibrary::MakeSoftObjectPath(FString()).IsNull());
				});
			TestTrue(TEXT("No script error"), Capture.GetCapturedMessage().IsEmpty());
		});

		It("Still reports an asset name with no package as a runtime error", [this]()
		{
			// The make function logs a runtime error: its message, its script call stack or both come out as errors,
			// depending on whether the same message was logged before
			AddExpectedError(TEXT("not valid for MakeTopLevelAssetPath|Script call stack"), EAutomationExpectedErrorFlags::Contains, 0);
			TestTrue(TEXT("Asset path"), UKismetSystemLibrary::MakeTopLevelAssetPath(FString(), TEXT("Cube")).IsNull());
		});
	});

	Describe("GetAssetPath", [this]()
	{
		It("Is the asset an object path names", [this]()
		{
			TestEqual(TEXT("Asset"), UAssetPathLibrary::GetAssetPath(FSoftObjectPath(ObjectPath)), FTopLevelAssetPath(ObjectPath));
			TestEqual(TEXT("Object inside an asset"), UAssetPathLibrary::GetAssetPath(FSoftObjectPath(ObjectPath + TEXT(":BodySetup"))),
				FTopLevelAssetPath(ObjectPath));
			TestTrue(TEXT("Null path"), UAssetPathLibrary::GetAssetPath(FSoftObjectPath()).IsNull());
		});
	});

	Describe("GetUserFacingPath of an asset path", [this]()
	{
		It("Is the path the editor shows for the asset or package", [this]()
		{
			TestEqual(TEXT("Asset"), UAssetPathLibrary::GetAssetUserFacingPath(FTopLevelAssetPath(ObjectPath)),
				IAssetTools::Get().GetUserFacingObjectPath(FSoftObjectPath(ObjectPath)));
			TestEqual(TEXT("Package"), UAssetPathLibrary::GetAssetUserFacingPath(FTopLevelAssetPath(PackagePath)),
				IAssetTools::Get().GetUserFacingObjectPath(FSoftObjectPath(PackagePath)));
		});

		It("Is the internal path when the editor shows no Verse path for the asset", [this]()
		{
			if (IAssetTools::Get().ShowingContentVersePath()
				&& IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(ObjectPath)).GetVersePath().IsValid())
			{
				AddWarning(TEXT("This editor shows engine content by its Verse path, so no internal path is compared"));
				return;
			}
			TestEqual(TEXT("Asset"), UAssetPathLibrary::GetAssetUserFacingPath(FTopLevelAssetPath(ObjectPath)), ObjectPath);
			TestEqual(TEXT("Package"), UAssetPathLibrary::GetAssetUserFacingPath(FTopLevelAssetPath(PackagePath)), PackagePath);
		});

		It("Resolves back to the asset", [this]()
		{
			const FString UserFacingPath = UAssetPathLibrary::GetAssetUserFacingPath(FTopLevelAssetPath(ObjectPath));
			TestEqual(TEXT("Resolved"), UAssetPathLibrary::ResolveAssetPath(UserFacingPath), FTopLevelAssetPath(ObjectPath));
		});

		It("Leaves a class path as it is and is empty for a null path", [this]()
		{
			TestEqual(TEXT("Class path"), UAssetPathLibrary::GetAssetUserFacingPath(AActor::StaticClass()->GetClassPathName()), AActor::StaticClass()->GetPathName());
			TestEqual(TEXT("Null path"), UAssetPathLibrary::GetAssetUserFacingPath(FTopLevelAssetPath()), FString());
		});
	});

	Describe("GetUserFacingPath of an object path", [this]()
	{
		It("Is the user facing path of the asset for an asset, and empty for a null path", [this]()
		{
			TestEqual(TEXT("Asset"), UAssetPathLibrary::GetObjectUserFacingPath(FSoftObjectPath(ObjectPath)),
				UAssetPathLibrary::GetAssetUserFacingPath(FTopLevelAssetPath(ObjectPath)));
			TestEqual(TEXT("Null path"), UAssetPathLibrary::GetObjectUserFacingPath(FSoftObjectPath()), FString());
		});

		It("Is the path the editor shows for an object inside an asset", [this]()
		{
			const FSoftObjectPath InnerPath(ObjectPath + TEXT(":BodySetup"));
			TestEqual(TEXT("Object inside an asset"), UAssetPathLibrary::GetObjectUserFacingPath(InnerPath), IAssetTools::Get().GetUserFacingObjectPath(InnerPath));
		});
	});

	Describe("GetFilePath of an object path", [this]()
	{
		It("Is the file of the asset for an object saved in the package of its asset", [this]()
		{
			const FString AssetFilePath = UAssetPathLibrary::GetAssetFilePath(FTopLevelAssetPath(ObjectPath));
			TestEqual(TEXT("Asset"), UAssetPathLibrary::GetObjectFilePath(FSoftObjectPath(ObjectPath)), AssetFilePath);
			TestEqual(TEXT("Object inside the asset"), UAssetPathLibrary::GetObjectFilePath(FSoftObjectPath(ObjectPath + TEXT(":BodySetup"))), AssetFilePath);
		});

		It("Is the file of the package a loaded object is saved in, not of its asset", [this]()
		{
			// The asset is on disk and the object's own package is not, so the two answers differ
			if (!FPackageName::DoesPackageExist(PackagePath))
			{
				AddWarning(TEXT("Engine content is not saved as package files in this editor, so the external package cannot be told apart"));
				return;
			}
			UObject* Cube = FSoftObjectPath(ObjectPath).TryLoad();
			if (!TestNotNull(TEXT("The cube loads"), Cube))
			{
				return;
			}
			UObject* External = NewObject<USceneComponent>(Cube, TEXT("AssetPathLibraryTestExternal"), RF_Transient);
			External->SetExternalPackage(CreatePackage(TEXT("/Temp/AssetPathLibraryTest/External")));
			ON_SCOPE_EXIT
			{
				External->SetExternalPackage(nullptr);
				External->MarkAsGarbage();
			};
			TestEqual(TEXT("External package"), UAssetPathLibrary::GetObjectFilePath(FSoftObjectPath(External)), FString());
		});

		It("Is the file of the package an object is saved in apart from its asset, without loading it", [this]()
		{
			// Any object of engine content the asset registry lists as saved in a package of its own, such as an actor of a
			// level that saves one file per actor
			FARFilter Filter;
			Filter.PackagePaths.Add(TEXT("/Engine"));
			Filter.bRecursivePaths = true;
			FAssetData ExternalAssetData;
			IAssetRegistry::GetChecked().EnumerateAssets(Filter, [&ExternalAssetData](const FAssetData& AssetData)
				{
					// One that is not in memory, so that its file has to come from the asset registry
				if (AssetData.GetOptionalOuterPathName().IsNone() || AssetData.IsAssetLoaded() || !FPackageName::DoesPackageExist(AssetData.PackageName.ToString()))
					{
						return true;
					}
					ExternalAssetData = AssetData;
					return false;
				});
			if (!ExternalAssetData.IsValid())
			{
				AddWarning(TEXT("Engine content has no object saved in a package of its own in this editor, so none is looked up"));
				return;
			}

			const FSoftObjectPath ExternalPath = ExternalAssetData.GetSoftObjectPath();
			const FString ExternalFilePath = UAssetPathLibrary::GetAssetFilePath(FTopLevelAssetPath(ExternalAssetData.PackageName, NAME_None));
			TestFalse(TEXT("The external package has a file"), ExternalFilePath.IsEmpty());
			TestNotEqual(TEXT("Not the file of its asset"), ExternalFilePath, UAssetPathLibrary::GetAssetFilePath(ExternalPath.GetAssetPath()));
			TestEqual(TEXT("The object"), UAssetPathLibrary::GetObjectFilePath(ExternalPath), ExternalFilePath);
			TestEqual(TEXT("An object inside it"),
				UAssetPathLibrary::GetObjectFilePath(FSoftObjectPath(ExternalPath.ToString() + TEXT(".AssetPathLibraryTestNoSuchObject"))), ExternalFilePath);
		});

		It("Is the file of the asset for an object whose name is too long to exist", [this]()
		{
			const FSoftObjectPath OverlongPath(FTopLevelAssetPath(ObjectPath), FString::ChrN(NAME_SIZE, TEXT('a')));
			TestEqual(TEXT("Overlong name"), UAssetPathLibrary::GetObjectFilePath(OverlongPath), UAssetPathLibrary::GetAssetFilePath(FTopLevelAssetPath(ObjectPath)));
		});

		It("Is empty for a null or script path", [this]()
		{
			TestEqual(TEXT("Null path"), UAssetPathLibrary::GetObjectFilePath(FSoftObjectPath()), FString());
			TestEqual(TEXT("Script path"), UAssetPathLibrary::GetObjectFilePath(FSoftObjectPath(AActor::StaticClass())), FString());
		});
	});

	Describe("GetFilePath", [this]()
	{
		It("Is the absolute path of the package file of an asset or a package", [this]()
		{
			if (!FPackageName::DoesPackageExist(PackagePath))
			{
				AddWarning(TEXT("Engine content is not saved as package files in this editor, so no file path is compared"));
				return;
			}
			const FString FilePath = UAssetPathLibrary::GetAssetFilePath(FTopLevelAssetPath(ObjectPath));
			TestFalse(TEXT("Empty"), FilePath.IsEmpty());
			TestFalse(TEXT("Absolute"), FPaths::IsRelative(FilePath));
			TestTrue(TEXT("The package file"), FilePath.EndsWith(TEXT("/BasicShapes/Cube.uasset")));
			TestTrue(TEXT("Exists"), IFileManager::Get().FileExists(*FilePath));
			TestEqual(TEXT("Package alone"), UAssetPathLibrary::GetAssetFilePath(FTopLevelAssetPath(PackagePath)), FilePath);
		});

		It("Is empty for a package not on disk, a script package or a null path", [this]()
		{
			TestEqual(TEXT("Missing package"), UAssetPathLibrary::GetAssetFilePath(FTopLevelAssetPath(TEXT("/Engine/NoSuchFolder/NoSuchAsset.NoSuchAsset"))), FString());
			TestEqual(TEXT("Script package"), UAssetPathLibrary::GetAssetFilePath(UObject::StaticClass()->GetClassPathName()), FString());
			TestEqual(TEXT("Null path"), UAssetPathLibrary::GetAssetFilePath(FTopLevelAssetPath()), FString());
		});
	});

	Describe("ResolveFolderPath", [this]()
	{
		It("Keeps an internal folder path, without a slash at its end", [this]()
		{
			TestEqual(TEXT("Folder"), UAssetPathLibrary::ResolveFolderPath(FolderPath), FolderPath);
			TestEqual(TEXT("Slash at the end"), UAssetPathLibrary::ResolveFolderPath(FolderPath + TEXT("/")), FolderPath);
			TestEqual(TEXT("Root"), UAssetPathLibrary::ResolveFolderPath(TEXT("/Engine")), FString(TEXT("/Engine")));
			TestEqual(TEXT("Doubled slashes"), UAssetPathLibrary::ResolveFolderPath(TEXT("/Engine//BasicShapes")), FolderPath);
		});

		It("Keeps the path of a folder that does not exist", [this]()
		{
			const FString NewFolderPath = TEXT("/Engine/AssetPathLibraryTestNoSuchFolder/Inside");
			TestEqual(TEXT("Folder to create"), UAssetPathLibrary::ResolveFolderPath(NewFolderPath), NewFolderPath);
		});

		It("Resolves a virtual path", [this]()
		{
			const FString VirtualFolderPath = AssetScriptingUtils::ConvertToVirtualPath(FolderPath);
			if (VirtualFolderPath == FolderPath)
			{
				AddWarning(TEXT("This editor shows engine content at its internal path, so no virtual path is resolved"));
			}
			TestEqual(TEXT("Virtual folder"), UAssetPathLibrary::ResolveFolderPath(VirtualFolderPath), FolderPath);
			TestEqual(TEXT("Folder to create in a virtual folder"),
				UAssetPathLibrary::ResolveFolderPath(VirtualFolderPath + TEXT("/AssetPathLibraryTestNoSuchFolder")),
				FolderPath + TEXT("/AssetPathLibraryTestNoSuchFolder"));
		});

		It("Returns an empty path for an empty path or one that is not the path of a folder", [this]()
		{
			TestEqual(TEXT("Empty path"), UAssetPathLibrary::ResolveFolderPath(FString()), FString());
			TestEqual(TEXT("Not a path"), UAssetPathLibrary::ResolveFolderPath(TEXT("BasicShapes")), FString());
			TestEqual(TEXT("No such root"), UAssetPathLibrary::ResolveFolderPath(TEXT("/AssetPathLibraryTestNoSuchRoot/Folder")), FString());
			TestEqual(TEXT("Above the root"), UAssetPathLibrary::ResolveFolderPath(TEXT("/Engine/../../BasicShapes")), FString());
			TestEqual(TEXT("Too long to parse"), UAssetPathLibrary::ResolveFolderPath(TEXT("/Engine/") + FString::ChrN(NAME_SIZE, TEXT('a'))), FString());
		});

		It("Raises a script error for a path it does not resolve", [this]()
		{
			{
				FScopedScriptExceptionCapture Capture;
				FScopedScriptExceptionCapture::CallWithinScriptContext([]()
					{
						UAssetPathLibrary::ResolveFolderPath(TEXT("BasicShapes"));
					});
				TestTrue(TEXT("Not a path"), Capture.GetCapturedMessage().Contains(TEXT("is not the path of a folder")));
			}
			{
				FScopedScriptExceptionCapture Capture;
				FScopedScriptExceptionCapture::CallWithinScriptContext([this]()
					{
						UAssetPathLibrary::ResolveFolderPath(FolderPath);
					});
				TestTrue(TEXT("None for a path it resolves"), Capture.GetCapturedMessage().IsEmpty());
			}
		});
	});

	Describe("GetFolderUserFacingPath", [this]()
	{
		It("Is the path the editor shows for the folder", [this]()
		{
			TestEqual(TEXT("Folder"), UAssetPathLibrary::GetFolderUserFacingPath(FolderPath), IAssetTools::Get().GetUserFacingLongPackagePath(FolderPath));
			TestEqual(TEXT("Empty path"), UAssetPathLibrary::GetFolderUserFacingPath(FString()), FString());
		});

		It("Is the internal path when the editor shows no Verse path for the folder", [this]()
		{
			if (IAssetTools::Get().ShowingContentVersePath() && FPackageName::LongPackagePathToVersePath(FolderPath).IsValid())
			{
				AddWarning(TEXT("This editor shows engine content by its Verse path, so no internal path is compared"));
				return;
			}
			TestEqual(TEXT("Folder"), UAssetPathLibrary::GetFolderUserFacingPath(FolderPath), FolderPath);
		});

		It("Resolves back to the folder", [this]()
		{
			TestEqual(TEXT("Resolved"), UAssetPathLibrary::ResolveFolderPath(UAssetPathLibrary::GetFolderUserFacingPath(FolderPath)), FolderPath);
		});
	});

	Describe("GetUserFacingPluginName", [this]()
	{
		It("Is the name the editor shows for the plugin", [this]()
		{
			const TSharedPtr<IPlugin> Plugin = FindPluginToName();
			if (!TestTrue(TEXT("The editor has a plugin"), Plugin.IsValid()))
			{
				return;
			}
			const FString UserFacingName = UAssetPathLibrary::GetUserFacingPluginName(Plugin->GetName());
			TestFalse(TEXT("Empty"), UserFacingName.IsEmpty());
			TestEqual(TEXT("Name"), UserFacingName, IAssetTools::Get().GetUserFacingPluginName(*Plugin));
		});

		It("Is the friendly name of a plugin the editor shows no Verse path for", [this]()
		{
			const TSharedPtr<IPlugin> Plugin = FindPluginToName();
			if (!TestTrue(TEXT("The editor has a plugin"), Plugin.IsValid()))
			{
				return;
			}
			if (IAssetTools::Get().ShowingContentVersePath() && !Plugin->GetVersePath().IsEmpty())
			{
				AddWarning(TEXT("This editor shows the plugin by its Verse path, so no friendly name is compared"));
				return;
			}
			TestEqual(TEXT("Name"), UAssetPathLibrary::GetUserFacingPluginName(Plugin->GetName()), Plugin->GetFriendlyName());
		});

		It("Leaves a name that is not the name of a known plugin as it is", [this]()
		{
			TestEqual(TEXT("Unknown plugin"), UAssetPathLibrary::GetUserFacingPluginName(TEXT("AssetPathLibraryTestNoSuchPlugin")), FString(TEXT("AssetPathLibraryTestNoSuchPlugin")));
			TestEqual(TEXT("Empty name"), UAssetPathLibrary::GetUserFacingPluginName(FString()), FString());
		});
	});

	Describe("Toolset", [this]()
	{
		It("Offers the name the editor shows for a plugin as a tool that changes nothing", [this]()
		{
			const UFunction* Function = UAssetPathLibrary::StaticClass()->FindFunctionByName(TEXT("GetUserFacingPluginName"));
			if (TestNotNull(TEXT("Function"), Function))
			{
				TestTrue(TEXT("Tool"), Function->HasMetaData(TEXT("AICallable")));
				TestEqual(TEXT("Access"), Function->GetMetaData(TEXT("AIAccessMode")), FString(TEXT("Read")));
			}
		});

		It("Offers the path functions as read-only tools", [this]()
		{
			for (const TCHAR* FunctionName : { TEXT("ResolveAssetPath"), TEXT("GetAssetPath"), TEXT("GetAssetUserFacingPath"),
				TEXT("GetObjectUserFacingPath"), TEXT("GetAssetFilePath"), TEXT("GetObjectFilePath"), TEXT("ResolveFolderPath"),
				TEXT("GetFolderUserFacingPath") })
			{
				const UFunction* Function = UAssetPathLibrary::StaticClass()->FindFunctionByName(FunctionName);
				if (TestNotNull(FunctionName, Function))
				{
					TestTrue(TEXT("Tool"), Function->HasMetaData(TEXT("AICallable")));
					TestEqual(TEXT("Access"), Function->GetMetaData(TEXT("AIAccessMode")), FString(TEXT("Read")));
				}
			}
		});

		It("Is registered with the toolset registry while the module is loaded", [this]()
		{
			if (!IModularFeatures::Get().IsModularFeatureAvailable(UE::Toolset::IToolsetRegistrar::ModularFeatureName))
			{
				AddWarning(TEXT("Skipped: no toolset registry is loaded"));
				return;
			}
			TestTrue(TEXT("Registered"), UE::AssetPathLibrary::Private::IsToolsetRegistered());
		});
	});
}

#endif
