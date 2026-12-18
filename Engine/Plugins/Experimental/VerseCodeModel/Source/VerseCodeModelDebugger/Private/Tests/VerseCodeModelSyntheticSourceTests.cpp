// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "VerseCodeModelSyntheticSource.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSyntheticSourceTest, "System.VerseCodeModelDebugger.SyntheticSource", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVerseCodeModelSyntheticSourceTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModelDebugger;

	TestFalse(TEXT("An unknown shape name gives no shape"), FindSyntheticShape(TEXT("flat")).IsSet());
	const TOptional<FSyntheticShape> Shape = FindSyntheticShape(TEXT("lyra"));
	if (!TestTrue(TEXT("The lyra shape exists"), Shape.IsSet()))
	{
		return false;
	}

	TestEqual(TEXT("A negative count gives an empty program"), GenerateSyntheticProgram(-1, *Shape, 1).Definitions.Num(), 0);

	const int32 Count = 1000;
	const FSyntheticProgram Program = GenerateSyntheticProgram(Count, *Shape, 1);
	TestEqual(TEXT("The program has the count asked for"), Program.Definitions.Num(), Count);

	const FSyntheticKindCounts Counts = Program.CountKinds();
	TestEqual(TEXT("The kinds add up to the count"), Counts.Modules + Counts.Classes + Counts.Interfaces + Counts.Structs, Count);
	TestEqual(TEXT("The lyra shape makes about a tenth of the definitions modules"), Counts.Modules, 103);

	int32 RootModuleCount = 0;
	bool bEveryParentIsAnEarlierModule = true;
	for (int32 Index = 0; Index < Program.Definitions.Num(); ++Index)
	{
		const FSyntheticDefinition& Definition = Program.Definitions[Index];
		if (Definition.ParentIndex == INDEX_NONE)
		{
			++RootModuleCount;
			bEveryParentIsAnEarlierModule &= Definition.Kind == ESyntheticDefinitionKind::Module;
		}
		else
		{
			bEveryParentIsAnEarlierModule &= Definition.ParentIndex < Index
				&& Program.Definitions[Definition.ParentIndex].Kind == ESyntheticDefinitionKind::Module;
		}
	}
	TestTrue(TEXT("Every definition sits in a module that comes before it, and only modules sit at the root"), bEveryParentIsAnEarlierModule);

	const FSyntheticProgram Again = GenerateSyntheticProgram(Count, *Shape, 1);
	const FSyntheticProgram Other = GenerateSyntheticProgram(Count, *Shape, 2);
	bool bSameAsAgain = Again.Definitions.Num() == Count;
	bool bSameAsOther = Other.Definitions.Num() == Count;
	for (int32 Index = 0; Index < Count && (bSameAsAgain || bSameAsOther); ++Index)
	{
		const FSyntheticDefinition& Definition = Program.Definitions[Index];
		bSameAsAgain = bSameAsAgain
			&& Definition.Name == Again.Definitions[Index].Name
			&& Definition.Kind == Again.Definitions[Index].Kind
			&& Definition.ParentIndex == Again.Definitions[Index].ParentIndex
			&& Definition.Access == Again.Definitions[Index].Access
			&& Definition.Specifiers == Again.Definitions[Index].Specifiers;
		bSameAsOther = bSameAsOther && Definition.Name == Other.Definitions[Index].Name;
	}
	TestTrue(TEXT("The same seed gives the same program"), bSameAsAgain);
	TestFalse(TEXT("Another seed gives other names"), bSameAsOther);

	const FString Folder = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("VerseCodeModelSyntheticSource"));
	IFileManager& FileManager = IFileManager::Get();
	FileManager.MakeDirectory(*Folder, /*bTree=*/ true);
	const FString StaleFile = FPaths::Combine(Folder, TEXT("stale.verse"));
	FFileHelper::SaveStringToFile(TEXT("# stale"), *StaleFile);

	TestEqual(TEXT("One file is written for each module of the first level"), WriteSyntheticVerseSource(Program, Folder), RootModuleCount);
	TestFalse(TEXT("What the folder held is deleted"), FileManager.FileExists(*StaleFile));

	TArray<FString> Files;
	FileManager.FindFiles(Files, *Folder, TEXT("verse"));
	TestEqual(TEXT("The folder holds the files written and nothing else"), Files.Num(), RootModuleCount);

	const FSyntheticDefinition& FirstModule = Program.Definitions[0];
	FString Text;
	if (TestTrue(TEXT("The first module's file can be read"), FFileHelper::LoadFileToString(Text, *FPaths::Combine(Folder, FirstModule.Name + TEXT(".verse")))))
	{
		const FString Access = FirstModule.Access == ESyntheticDefinitionAccess::Public ? TEXT("<public>") : TEXT("<internal>");
		TestTrue(TEXT("The file declares its module"), Text.Contains(FirstModule.Name + Access + TEXT(" := module:\n"), ESearchCase::CaseSensitive));
		TestTrue(TEXT("The definitions of a module are indented under it"), Text.Contains(TEXT("\n    "), ESearchCase::CaseSensitive));
	}

	FileManager.DeleteDirectory(*Folder, /*bRequireExists=*/ false, /*bTree=*/ true);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
