// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DetailsPanel/DetailsPanelDebug.h"
#include "HAL/IConsoleManager.h"
#include "VerseCodeModelListingBench.h"
#include "VerseCodeModelSyntheticSource.h"

// Every console command of this module is declared here, so that they can be read as one list. Each body, with the
// parsing of its arguments, is next to the code it runs.
namespace
{

FAutoConsoleCommand PrintTreeConsoleCommand(
	TEXT("vce.CodeModelDebugger.DetailsPanelPrintTree"),
	TEXT("vce.CodeModelDebugger.DetailsPanelPrintTree /Domain/Module/class_name - build the details panel's node tree for ")
	TEXT("a Verse class and log it. Shows each field's declared type, the value this instance gives it or ")
	TEXT("<unset>, the type a composite field expands into, each function's signature and the expressions of its body. Reads only."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&UE::VerseCodeModelDebugger::PrintDetailsPanelTreeCommand));

FAutoConsoleCommand WriteSyntheticSourceConsoleCommand(
	TEXT("vce.CodeModelDebugger.WriteSyntheticSource"),
	TEXT("vce.CodeModelDebugger.WriteSyntheticSource [Count=<n>] [Shape=lyra|deep] [Seed=<n>] [Plugin=<name>] - stress data: ")
	TEXT("write Count empty Verse definitions (modules, classes, interfaces, structs; 10000 by default) as .verse files ")
	TEXT("into the scaling_stress folder of a project Verse plugin's content, replacing what that folder held. The same ")
	TEXT("arguments write the same files. Plugin defaults to the first project plugin with a Verse path. The files are ")
	TEXT("written straight to disk, past the code model and source control, and are compiled by the next Verse build: ")
	TEXT("restart the editor. Do not submit them."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&UE::VerseCodeModelDebugger::WriteSyntheticSourceCommand));

FAutoConsoleCommand ClearSyntheticSourceConsoleCommand(
	TEXT("vce.CodeModelDebugger.ClearSyntheticSource"),
	TEXT("vce.CodeModelDebugger.ClearSyntheticSource [Plugin=<name>] - delete the scaling_stress folder that ")
	TEXT("vce.CodeModelDebugger.WriteSyntheticSource wrote in a project Verse plugin's content. The next Verse build ")
	TEXT("drops its definitions."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&UE::VerseCodeModelDebugger::ClearSyntheticSourceCommand));

FAutoConsoleCommand BenchListingsConsoleCommand(
	TEXT("vce.CodeModelDebugger.BenchListings"),
	TEXT("vce.CodeModelDebugger.BenchListings [Quit] - timing: once the code model has a program, ask one listing the searches ")
	TEXT("the pickers ask, with no picker open, and log what each took in frames. Turn vce.CodeModel.EnableListingCache off ")
	TEXT("first for the path with no cache. With Quit the editor exits at the end."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&UE::VerseCodeModelDebugger::BenchListingsCommand));

} // namespace
