// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "ISemanticSearchModule.h"
#include "Settings/SemanticSearchSettings.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/SoftObjectPath.h"

namespace UE::SemanticSearch
{
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexedFolderTest,
		"System.SemanticSearch.Indexing.IndexedFolder",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchIndexedFolderTest::RunTest(const FString& Parameters)
	{
		const TArray<FString> Folder = {TEXT("/Game/Props")};
		TestTrue(TEXT("An asset in the folder is indexed"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/Game/Props/Chair"), Folder));
		TestTrue(TEXT("An asset in a subfolder is indexed"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/Game/Props/Old/Chair"), Folder));
		TestTrue(TEXT("An object path in the folder is indexed"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/Game/Props/Chair.Chair"), Folder));
		TestTrue(TEXT("The folder itself is indexed"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/Game/Props"), Folder));
		TestTrue(TEXT("Folder matching ignores case, like package names"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/game/props/Chair"), Folder));
		TestFalse(TEXT("A sibling folder sharing the name prefix is not indexed"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/Game/PropsOld/Chair"), Folder));
		TestFalse(TEXT("A package sharing the name prefix is not indexed"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/Game/Props_WIP"), Folder));
		TestFalse(TEXT("An unrelated folder is not indexed"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/Other/Chair"), Folder));

		const TArray<FString> SlashTerminated = {TEXT("/Game/Props/")};
		TestTrue(TEXT("A slash-terminated folder holds its assets"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/Game/Props/Chair"), SlashTerminated));
		TestFalse(TEXT("A slash-terminated folder excludes its siblings"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/Game/PropsOld/Chair"), SlashTerminated));

		const TArray<FString> Root = {TEXT("/")};
		TestTrue(TEXT("The root folder holds every mount"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/Engine/BasicShapes/Cube"), Root));
		TestFalse(TEXT("No folders index nothing"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/Game/Props/Chair"), TArray<FString>()));
		TestFalse(TEXT("An empty path is outside a folder"), ISemanticSearchModule::IsInIndexedFolder(FStringView(), Folder));
		TestFalse(TEXT("An empty path is outside the root folder"), ISemanticSearchModule::IsInIndexedFolder(FStringView(), Root));

		const TArray<FString> Blank = {FString()};
		TestFalse(TEXT("A blank entry matches no asset"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/Game/Props/Chair"), Blank));
		TestFalse(TEXT("A blank entry does not match an empty path"), ISemanticSearchModule::IsInIndexedFolder(FStringView(), Blank));
		const TArray<FString> BlankAndRoot = {FString(), TEXT("/")};
		TestTrue(TEXT("A blank entry leaves the other entries in effect"), ISemanticSearchModule::IsInIndexedFolder(TEXT("/Game/Props/Chair"), BlankAndRoot));

		FDirectoryPath Props;
		Props.Path = TEXT("/Game/Props");
		TGuardValue<TArray<FDirectoryPath>> IndexedPaths(GetMutableDefault<USemanticSearchSettings>()->IndexedPaths, TArray<FDirectoryPath>{Props});
		FAssetData Chair;
		Chair.PackageName = FName(TEXT("/Game/Props/Chair"));
		FAssetData OldChair;
		OldChair.PackageName = FName(TEXT("/Game/PropsOld/Chair"));
		TestTrue(TEXT("The settings overload indexes the folder"), ISemanticSearchModule::IsInIndexedFolder(FStringView(TEXT("/Game/Props/Chair"))));
		TestFalse(TEXT("The settings overload excludes siblings"), ISemanticSearchModule::IsInIndexedFolder(FStringView(TEXT("/Game/PropsOld/Chair"))));
		TestTrue(TEXT("The asset overload indexes the folder"), ISemanticSearchModule::IsInIndexedFolder(Chair));
		TestFalse(TEXT("The asset overload excludes siblings"), ISemanticSearchModule::IsInIndexedFolder(OldChair));
		TestFalse(TEXT("The settings overload keeps an empty path outside its folders"), ISemanticSearchModule::IsInIndexedFolder(FStringView()));

		TGuardValue<TArray<FDirectoryPath>> BlankIndexedPaths(GetMutableDefault<USemanticSearchSettings>()->IndexedPaths, TArray<FDirectoryPath>{FDirectoryPath()});
		TestFalse(TEXT("The settings overload ignores a blank row"), ISemanticSearchModule::IsInIndexedFolder(FStringView(TEXT("/Game/Props/Chair"))));
		TestFalse(TEXT("The asset overload ignores a blank row"), ISemanticSearchModule::IsInIndexedFolder(Chair));
		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
