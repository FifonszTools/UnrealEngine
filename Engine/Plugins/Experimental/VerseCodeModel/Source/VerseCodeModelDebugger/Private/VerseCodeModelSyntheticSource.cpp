// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelSyntheticSource.h"

#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/IPluginManager.h"
#include "Math/RandomStream.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/StringBuilder.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "VerseCodeModelDebuggerLog.h"

// Named, not anonymous: a unity build puts this file's helpers next to those of the module's other files.
namespace UE::VerseCodeModelDebugger::SyntheticSourcePrivate
{

// The folder of the generated Verse below a plugin's content folder, and so the name of the root module.
const TCHAR* const RootModuleName = TEXT("scaling_stress");

// Words of names, so that a name is about as long as a real one and a text search tests as many characters.
const TCHAR* const NameWords[] = {
	TEXT("prop"), TEXT("door"), TEXT("light"), TEXT("spawner"), TEXT("trigger"), TEXT("volume"), TEXT("device"), TEXT("hud"),
	TEXT("weapon"), TEXT("ability"), TEXT("effect"), TEXT("crate"), TEXT("table"), TEXT("lamp"), TEXT("sensor"), TEXT("panel"),
};

FString MakeName(FRandomStream& Stream, const TCHAR* Prefix, int32 Index, bool bHasChair)
{
	const int32 WordCount = UE_ARRAY_COUNT(NameWords);
	const TCHAR* First = NameWords[Stream.RandHelper(WordCount)];
	const TCHAR* Second = NameWords[Stream.RandHelper(WordCount)];
	return bHasChair
		? FString::Printf(TEXT("%s_%s_chair_%s%d"), First, Second, Prefix, Index)
		: FString::Printf(TEXT("%s_%s_%s%d"), First, Second, Prefix, Index);
}

const TCHAR* GetKindKeyword(ESyntheticDefinitionKind Kind)
{
	switch (Kind)
	{
	case ESyntheticDefinitionKind::Module:
		return TEXT("module");
	case ESyntheticDefinitionKind::Class:
		return TEXT("class");
	case ESyntheticDefinitionKind::Interface:
		return TEXT("interface");
	case ESyntheticDefinitionKind::Struct:
		return TEXT("struct");
	}
	checkf(false, TEXT("Unknown kind %d"), static_cast<int32>(Kind));
	return TEXT("");
}

const TCHAR* GetNamePrefix(ESyntheticDefinitionKind Kind)
{
	switch (Kind)
	{
	case ESyntheticDefinitionKind::Module:
		return TEXT("m");
	case ESyntheticDefinitionKind::Class:
		return TEXT("c");
	case ESyntheticDefinitionKind::Interface:
		return TEXT("i");
	case ESyntheticDefinitionKind::Struct:
		return TEXT("s");
	}
	checkf(false, TEXT("Unknown kind %d"), static_cast<int32>(Kind));
	return TEXT("");
}

const TCHAR* GetAccessSpecifier(ESyntheticDefinitionAccess Access)
{
	switch (Access)
	{
	case ESyntheticDefinitionAccess::Public:
		return TEXT("<public>");
	case ESyntheticDefinitionAccess::Internal:
		return TEXT("<internal>");
	}
	checkf(false, TEXT("Unknown access %d"), static_cast<int32>(Access));
	return TEXT("");
}

void AppendDefinitionTree(
	const FSyntheticProgram& Program,
	const TArray<TArray<int32>>& Children,
	int32 RootIndex,
	FStringBuilderBase& OutText)
{
	// Depth first without recursion: the deep shape nests modules eight levels down.
	TArray<TPair<int32, int32>> Stack;
	Stack.Emplace(RootIndex, 0);
	while (!Stack.IsEmpty())
	{
		const TPair<int32, int32> Entry = Stack.Pop(EAllowShrinking::No);
		const FSyntheticDefinition& Definition = Program.Definitions[Entry.Key];
		for (int32 Level = 0; Level < Entry.Value; ++Level)
		{
			OutText.Append(TEXT("    "));
		}
		OutText.Append(Definition.Name);
		OutText.Append(GetAccessSpecifier(Definition.Access));
		OutText.Append(TEXT(" := "));
		OutText.Append(GetKindKeyword(Definition.Kind));
		if (Definition.Kind == ESyntheticDefinitionKind::Module)
		{
			OutText.Append(TEXT(":\n"));
			const TArray<int32>& ModuleChildren = Children[Entry.Key];
			for (int32 Child = ModuleChildren.Num() - 1; Child >= 0; --Child)
			{
				Stack.Emplace(ModuleChildren[Child], Entry.Value + 1);
			}
			continue;
		}
		if (EnumHasAnyFlags(Definition.Specifiers, ESyntheticDefinitionSpecifiers::Abstract))
		{
			OutText.Append(TEXT("<abstract>"));
		}
		if (EnumHasAnyFlags(Definition.Specifiers, ESyntheticDefinitionSpecifiers::Final))
		{
			OutText.Append(TEXT("<final>"));
		}
		if (EnumHasAnyFlags(Definition.Specifiers, ESyntheticDefinitionSpecifiers::Concrete))
		{
			OutText.Append(TEXT("<concrete>"));
		}
		if (EnumHasAnyFlags(Definition.Specifiers, ESyntheticDefinitionSpecifiers::Unique))
		{
			OutText.Append(TEXT("<unique>"));
		}
		OutText.Append(TEXT("{}\n"));
	}
}

/** The enabled plugin named Name, or for an empty Name the first project plugin that has a Verse path. */
TSharedPtr<IPlugin> FindVersePlugin(const FString& Name)
{
	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPluginsWithVerse())
	{
		const bool bMatches = Name.IsEmpty()
			? Plugin->GetLoadedFrom() == EPluginLoadedFrom::Project && !Plugin->GetVersePath().IsEmpty()
			: Plugin->GetName() == Name;
		if (bMatches)
		{
			return Plugin;
		}
	}
	return nullptr;
}

/** The synthetic source folder of the plugin the Plugin= argument names. Logs and returns false when there is none. */
bool FindSyntheticSourceFolder(const FString& Arguments, FString& OutFolder, FString& OutRootVersePath)
{
	FString PluginName;
	FParse::Value(*Arguments, TEXT("Plugin="), PluginName);
	const TSharedPtr<IPlugin> Plugin = FindVersePlugin(PluginName);
	if (!Plugin.IsValid())
	{
		if (PluginName.IsEmpty())
		{
			UE_LOGF(LogVerseCodeModelDebugger, Error, "No project plugin has a Verse path: name one with Plugin=<name>.");
		}
		else
		{
			UE_LOGF(LogVerseCodeModelDebugger, Error, "No enabled plugin named '%ls' can contain Verse.", *PluginName);
		}
		return false;
	}
	OutFolder = FPaths::ConvertRelativePathToFull(FPaths::Combine(Plugin->GetContentDir(), RootModuleName));
	OutRootVersePath = Plugin->GetVersePath() + TEXT("/") + RootModuleName;
	return true;
}

} // namespace UE::VerseCodeModelDebugger::SyntheticSourcePrivate

namespace UE::VerseCodeModelDebugger
{

TOptional<FSyntheticShape> FindSyntheticShape(FStringView Name)
{
	// Lyra's Verse program in December 2026: 1077 modules, 9304 classes, 45 interfaces and 41 structs, a definition 5.4
	// steps below the root on average. The root module is 3 steps down (/Lyra.com/Lyra/scaling_stress), so 2 levels of
	// modules below it put most definitions 6 steps down.
	FSyntheticShape Lyra;
	Lyra.Name = TEXT("lyra");
	Lyra.Depth = 2;
	Lyra.ModuleShare = 1077.0 / 10467.0;
	Lyra.InterfaceShare = 45.0 / 10467.0;
	Lyra.StructShare = 41.0 / 10467.0;
	// Lyra has no name with chair. The rate is the Verse editor sandbox's: 3 of 4671 definitions.
	Lyra.ChairShare = 3.0 / 4671.0;
	Lyra.PublicShare = 0.6;
	if (Name.IsEmpty() || Name.Equals(TEXT("lyra"), ESearchCase::IgnoreCase))
	{
		return Lyra;
	}
	if (Name.Equals(TEXT("deep"), ESearchCase::IgnoreCase))
	{
		FSyntheticShape Deep = Lyra;
		Deep.Name = TEXT("deep");
		Deep.Depth = 8;
		return Deep;
	}
	return {};
}

FSyntheticKindCounts FSyntheticProgram::CountKinds() const
{
	FSyntheticKindCounts Counts;
	for (const FSyntheticDefinition& Definition : Definitions)
	{
		switch (Definition.Kind)
		{
		case ESyntheticDefinitionKind::Module:
			++Counts.Modules;
			continue;
		case ESyntheticDefinitionKind::Class:
			++Counts.Classes;
			continue;
		case ESyntheticDefinitionKind::Interface:
			++Counts.Interfaces;
			continue;
		case ESyntheticDefinitionKind::Struct:
			++Counts.Structs;
			continue;
		}
		checkf(false, TEXT("Unknown kind %d"), static_cast<int32>(Definition.Kind));
	}
	return Counts;
}

// The order of the draws from the random stream is what makes a program: changing it changes what every seed gives.
FSyntheticProgram GenerateSyntheticProgram(int32 Count, const FSyntheticShape& Shape, int32 Seed)
{
	FSyntheticProgram Program;
	Program.Shape = Shape;
	Program.Seed = Seed;
	if (Count <= 0)
	{
		return Program;
	}
	FRandomStream Stream(Seed);
	TArray<FSyntheticDefinition>& Definitions = Program.Definitions;
	Definitions.Reserve(Count);

	// The modules, level by level, each under a module of the level above it. The branching factor is the smallest
	// that lets Shape.Depth levels hold them all.
	const int32 Depth = FMath::Max(Shape.Depth, 1);
	const int32 ModuleCount = FMath::Clamp(FMath::RoundToInt32(Count * Shape.ModuleShare), 1, Count);
	auto CountForBranching = [Depth](double Factor)
	{
		double Total = 0.0;
		double Level = 1.0;
		for (int32 Index = 0; Index < Depth; ++Index)
		{
			Level *= Factor;
			Total += Level;
		}
		return Total;
	};
	double Branching = 1.0;
	while (CountForBranching(Branching) < ModuleCount)
	{
		Branching *= 1.01;
	}
	TArray<int32> PreviousLevel;
	int32 ModulesMade = 0;
	double LevelSize = 1.0;
	for (int32 Level = 0; Level < Depth && ModulesMade < ModuleCount; ++Level)
	{
		LevelSize *= Branching;
		const int32 Remaining = ModuleCount - ModulesMade;
		const int32 ThisLevel = Level == Depth - 1 ? Remaining : FMath::Clamp(FMath::RoundToInt32(LevelSize), 1, Remaining);
		TArray<int32> CurrentLevel;
		for (int32 Index = 0; Index < ThisLevel; ++Index)
		{
			FSyntheticDefinition& Module = Definitions.AddDefaulted_GetRef();
			Module.Kind = ESyntheticDefinitionKind::Module;
			Module.Name = SyntheticSourcePrivate::MakeName(Stream, SyntheticSourcePrivate::GetNamePrefix(Module.Kind), ModulesMade, /*bHasChair=*/ false);
			// Each module of the level above gets one child before any gets a second, so no module of a level stays empty.
			if (PreviousLevel.IsEmpty())
			{
				Module.ParentIndex = INDEX_NONE;
			}
			else if (Index < PreviousLevel.Num())
			{
				Module.ParentIndex = PreviousLevel[Index];
			}
			else
			{
				Module.ParentIndex = PreviousLevel[Stream.RandHelper(PreviousLevel.Num())];
			}
			Module.Access = Stream.FRand() < Shape.PublicShare ? ESyntheticDefinitionAccess::Public : ESyntheticDefinitionAccess::Internal;
			CurrentLevel.Add(Definitions.Num() - 1);
			++ModulesMade;
		}
		PreviousLevel = MoveTemp(CurrentLevel);
	}
	const int32 ModuleEnd = Definitions.Num();

	// The classes, interfaces and structs: every module gets one first, so none is empty, then each goes to a module at random.
	const int32 TypeCount = Count - ModuleEnd;
	const double TypeShare = FMath::Max(1.0 - Shape.ModuleShare, UE_KINDA_SMALL_NUMBER);
	const double InterfaceShare = Shape.InterfaceShare / TypeShare;
	const double StructShare = Shape.StructShare / TypeShare;
	for (int32 Index = 0; Index < TypeCount; ++Index)
	{
		FSyntheticDefinition& Definition = Definitions.AddDefaulted_GetRef();
		const double KindDraw = Stream.FRand();
		if (KindDraw < InterfaceShare)
		{
			Definition.Kind = ESyntheticDefinitionKind::Interface;
		}
		else if (KindDraw < InterfaceShare + StructShare)
		{
			Definition.Kind = ESyntheticDefinitionKind::Struct;
		}
		else
		{
			Definition.Kind = ESyntheticDefinitionKind::Class;
		}
		Definition.Name = SyntheticSourcePrivate::MakeName(Stream, SyntheticSourcePrivate::GetNamePrefix(Definition.Kind), Index, Stream.FRand() < Shape.ChairShare);
		Definition.ParentIndex = Index < ModuleEnd ? Index : Stream.RandHelper(ModuleEnd);
		Definition.Access = Stream.FRand() < Shape.PublicShare ? ESyntheticDefinitionAccess::Public : ESyntheticDefinitionAccess::Internal;
		if (Definition.Kind == ESyntheticDefinitionKind::Class)
		{
			// One specifier at most: abstract and final contradict each other.
			const double SpecifierDraw = Stream.FRand();
			if (SpecifierDraw < 0.05)
			{
				Definition.Specifiers = ESyntheticDefinitionSpecifiers::Abstract;
			}
			else if (SpecifierDraw < 0.15)
			{
				Definition.Specifiers = ESyntheticDefinitionSpecifiers::Final;
			}
			else if (SpecifierDraw < 0.35)
			{
				Definition.Specifiers = ESyntheticDefinitionSpecifiers::Concrete;
			}
			else if (SpecifierDraw < 0.40)
			{
				Definition.Specifiers = ESyntheticDefinitionSpecifiers::Unique;
			}
		}
	}
	return Program;
}

int32 WriteSyntheticVerseSource(const FSyntheticProgram& Program, const FString& Folder)
{
	IFileManager& FileManager = IFileManager::Get();
	FileManager.DeleteDirectory(*Folder, /*bRequireExists=*/ false, /*bTree=*/ true);
	FileManager.MakeDirectory(*Folder, /*bTree=*/ true);

	TArray<TArray<int32>> Children;
	Children.SetNum(Program.Definitions.Num());
	TArray<int32> Roots;
	for (int32 Index = 0; Index < Program.Definitions.Num(); ++Index)
	{
		const int32 Parent = Program.Definitions[Index].ParentIndex;
		if (Parent == INDEX_NONE)
		{
			Roots.Add(Index);
		}
		else
		{
			Children[Parent].Add(Index);
		}
	}

	int32 FileCount = 0;
	for (const int32 RootIndex : Roots)
	{
		TStringBuilder<4096> Text;
		Text.Append(TEXT("# Generated by vce.CodeModelDebugger.WriteSyntheticSource. Do not edit, do not submit.\n"));
		SyntheticSourcePrivate::AppendDefinitionTree(Program, Children, RootIndex, Text);
		const FString File = FPaths::Combine(Folder, Program.Definitions[RootIndex].Name + TEXT(".verse"));
		if (FFileHelper::SaveStringToFile(Text.ToView(), *File, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			++FileCount;
		}
		else
		{
			UE_LOGF(LogVerseCodeModelDebugger, Error, "Could not write '%ls'.", *File);
		}
	}
	return FileCount;
}

void WriteSyntheticSourceCommand(const TArray<FString>& Args)
{
	const FString Arguments = FString::Join(Args, TEXT(" "));
	int32 Count = 10000;
	int32 Seed = 1;
	FString ShapeName;
	FParse::Value(*Arguments, TEXT("Count="), Count);
	FParse::Value(*Arguments, TEXT("Seed="), Seed);
	FParse::Value(*Arguments, TEXT("Shape="), ShapeName);
	const TOptional<FSyntheticShape> Shape = FindSyntheticShape(ShapeName);
	if (!Shape.IsSet())
	{
		UE_LOGF(LogVerseCodeModelDebugger, Error, "Unknown shape '%ls': lyra or deep.", *ShapeName);
		return;
	}
	FString Folder;
	FString RootVersePath;
	if (!SyntheticSourcePrivate::FindSyntheticSourceFolder(Arguments, Folder, RootVersePath))
	{
		return;
	}

	const double GenerateStart = FPlatformTime::Seconds();
	const FSyntheticProgram Program = GenerateSyntheticProgram(Count, *Shape, Seed);
	const double WriteStart = FPlatformTime::Seconds();
	const int32 FileCount = WriteSyntheticVerseSource(Program, Folder);
	const double WriteEnd = FPlatformTime::Seconds();

	const FSyntheticKindCounts Counts = Program.CountKinds();
	UE_LOGF(LogVerseCodeModelDebugger, Display,
		"Wrote %d synthetic definitions under '%ls' (%d modules, %d classes, %d interfaces, %d structs; shape %ls, seed %d) "
		"as %d Verse files in '%ls'. Generated in %.1f ms, written in %.1f ms. The next Verse build compiles them: restart the editor.",
		Program.Definitions.Num(), *RootVersePath, Counts.Modules, Counts.Classes, Counts.Interfaces, Counts.Structs,
		*Shape->Name, Seed, FileCount, *Folder, (WriteStart - GenerateStart) * 1000.0, (WriteEnd - WriteStart) * 1000.0);
}

void ClearSyntheticSourceCommand(const TArray<FString>& Args)
{
	FString Folder;
	FString RootVersePath;
	if (!SyntheticSourcePrivate::FindSyntheticSourceFolder(FString::Join(Args, TEXT(" ")), Folder, RootVersePath))
	{
		return;
	}
	if (!IFileManager::Get().DirectoryExists(*Folder))
	{
		UE_LOGF(LogVerseCodeModelDebugger, Display, "No synthetic source to delete: '%ls' does not exist.", *Folder);
		return;
	}
	if (!IFileManager::Get().DeleteDirectory(*Folder, /*bRequireExists=*/ false, /*bTree=*/ true))
	{
		UE_LOGF(LogVerseCodeModelDebugger, Error, "Could not delete '%ls'.", *Folder);
		return;
	}
	UE_LOGF(LogVerseCodeModelDebugger, Display, "Deleted '%ls'. The next Verse build drops the definitions under '%ls'.", *Folder, *RootVersePath);
}

} // namespace UE::VerseCodeModelDebugger
