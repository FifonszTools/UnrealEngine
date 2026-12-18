// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Async/TaskGraphInterfaces.h"
#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiledProgram.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Compiler/VerseCodeModelLocalBuild.h"
#include "CoreGlobals.h"
#include "HAL/PlatformProcess.h"
#include "Compiler/VerseCodeModelProjectSourceState.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/StringConv.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "HAL/PlatformTime.h"
#include "ISolarisIde.h"
#include "Misc/Crc.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "SolarisLoadCompilerModule.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"

#include "uLang/Common/Containers/SharedPointer.h"
#include "uLang/Common/Misc/Optional.h"
#include "uLang/CompilerPasses/IIRGeneratorPass.h"
#include "uLang/SourceProject/PackageRole.h"
#include "uLang/SourceProject/SourceProject.h"
#include "uLang/Toolchain/ModularFeatureManager.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelProjectSourceTestsPrivate
{

static const TCHAR* const AddedClassName = TEXT("project_source_test_added");

/** One variant of the editor's program, compiled to its end on the game thread. */
struct FCompiledVariant
{
	bool bDescribed = false;

	bool bSucceeded = false;

	/** Whether the program declares AddedClassName. */
	bool bHasAddedClass = false;

	int32 DiagnosticNum = 0;
};

/** Compiles the editor's program with Overrides: over the project source its compiler hands out, or over one of the compile's own. */
static FCompiledVariant CompileVariant(const FVerseCodeModel& HostCodeModel, TConstArrayView<FVerseCodeModelSourceOverride> Overrides, bool bShareProjectSource)
{
	FCompiledVariant Variant;

	TOptional<FVerseCodeModelBuildInputs> Inputs = HostCodeModel.Source().DescribeInputsWithOverrides(Overrides);
	if (!Inputs.IsSet())
	{
		return Variant;
	}
	Variant.bDescribed = true;

	if (!bShareProjectSource)
	{
		Inputs->ProjectSource.Reset();
	}

	const TSharedRef<FVerseCodeModelCompiler> Compiler = FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs.GetValue()));
	const TSharedPtr<IVerseCodeModelProgram> Program = Compiler->Compile();
	if (!Program.IsValid())
	{
		return Variant;
	}

	Variant.bSucceeded = Program->Succeeded();
	Variant.DiagnosticNum = Program->GetDiagnostics().Num();

	const FVerseCodeModel VariantCodeModel(Compiler);
	TArray<UE::Core::FVersePath> ClassPaths;
	VariantCodeModel.Query().GatherAllClassVersePaths(ClassPaths);
	Variant.bHasAddedClass = ClassPaths.ContainsByPredicate(
		[](const UE::Core::FVersePath& ClassPath)
		{
			return GetVersePathLeaf(ClassPath).Equals(AddedClassName, ESearchCase::CaseSensitive);
		});
	return Variant;
}

/** The file of the first class of the editor's program whose source is a file to edit. Empty when it has none. */
static FString FindEditableSourceFile(const FVerseCodeModel& CodeModel)
{
	TArray<UE::Core::FVersePath> ClassPaths;
	CodeModel.Query().GatherAllClassVersePaths(ClassPaths);
	for (const UE::Core::FVersePath& ClassPath : ClassPaths)
	{
		const FString FilePath = CodeModel.Source().GetClassSourceFilePath(ClassPath);
		if (CodeModel.Source().IsSourceTextEditable(ClassPath) && !FilePath.IsEmpty() && FPaths::FileExists(FilePath))
		{
			return FilePath;
		}
	}

	return FString();
}

/** The reference count of every package, module, file and digest of Project, by the object's address. */
static TMap<const uLang::CSharedMix*, uint32> GatherProjectObjects(const uLang::CSourceProject& Project)
{
	TMap<const uLang::CSharedMix*, uint32> RefCounts;
	for (const uLang::CSourceProject::SPackage& Entry : Project._Packages)
	{
		if (!Entry._Package.IsValid())
		{
			continue;
		}

		const uLang::CSourcePackage& Package = *Entry._Package;
		RefCounts.Add(&Package, Package.GetRefCount());
		if (Package._Digest.IsSet())
		{
			RefCounts.Add(Package._Digest->_Snippet.Get(), Package._Digest->_Snippet->GetRefCount());
		}

		Package._RootModule->VisitAll(
			[&RefCounts](const uLang::CSourceModule& Module) -> bool
			{
				RefCounts.Add(&Module, Module.GetRefCount());
				// Iterated rather than indexed: indexing hands out a counted reference.
				for (const uLang::TSRef<uLang::ISourceSnippet>& Snippet : Module._SourceSnippets)
				{
					RefCounts.Add(Snippet.Get(), Snippet->GetRefCount());
				}
				return true;
			});
	}
	return RefCounts;
}

static int32 CountSharedObjects(const TMap<const uLang::CSharedMix*, uint32>& Objects, const TMap<const uLang::CSharedMix*, uint32>& OtherObjects)
{
	int32 NumShared = 0;
	for (const TPair<const uLang::CSharedMix*, uint32>& Object : Objects)
	{
		NumShared += OtherObjects.Contains(Object.Key) ? 1 : 0;
	}
	return NumShared;
}

/** The files of a package of a source project, to compare with another project's. */
struct FPackageSources
{
	int32 NumFiles = 0;

	/** Of the path and the text of every file of the package, whatever their order. */
	uint32 Crc = 0;

	bool operator==(const FPackageSources& Other) const
	{
		return NumFiles == Other.NumFiles && Crc == Other.Crc;
	}
};

static TMap<FString, FPackageSources> GatherPackageSources(const uLang::CSourceProject& Project)
{
	TMap<FString, FPackageSources> Sources;
	for (const uLang::CSourceProject::SPackage& Entry : Project._Packages)
	{
		if (!Entry._Package.IsValid())
		{
			continue;
		}

		FPackageSources PackageSources;
		Entry._Package->_RootModule->VisitAll(
			[&PackageSources](const uLang::CSourceModule& Module) -> bool
			{
				// Iterated rather than indexed: indexing hands out a counted reference.
				for (const uLang::TSRef<uLang::ISourceSnippet>& Snippet : Module._SourceSnippets)
				{
					++PackageSources.NumFiles;
					const uLang::CUTF8String Path = Snippet->GetPath();
					const uint32 PathCrc = FCrc::MemCrc32(Path.AsCString(), static_cast<int32>(Path.ByteLen()));
					const uLang::TOptional<uLang::CUTF8String> Text = Snippet->GetText();
					PackageSources.Crc ^= Text.IsSet() ? FCrc::MemCrc32(Text->AsCString(), static_cast<int32>(Text->ByteLen()), PathCrc) : PathCrc;
				}
				return true;
			});
		Sources.Add(FString(UTF8_TO_TCHAR(Entry._Package->GetName().AsCString())), PackageSources);
	}
	return Sources;
}

/** Empty when the two projects have the same packages, with the same files and text; what differs otherwise. */
static FString SummarizeSourceDifferences(const TMap<FString, FPackageSources>& First, const TMap<FString, FPackageSources>& Second)
{
	int32 NumOnlyInFirst = 0;
	int32 NumOnlyInSecond = 0;
	int32 NumDiffer = 0;
	for (const TPair<FString, FPackageSources>& Package : First)
	{
		const FPackageSources* Other = Second.Find(Package.Key);
		NumOnlyInFirst += Other == nullptr ? 1 : 0;
		NumDiffer += (Other != nullptr && !(*Other == Package.Value)) ? 1 : 0;
	}
	for (const TPair<FString, FPackageSources>& Package : Second)
	{
		NumOnlyInSecond += First.Contains(Package.Key) ? 0 : 1;
	}

	return NumOnlyInFirst + NumOnlyInSecond + NumDiffer == 0
		? FString()
		: FString::Printf(TEXT("%d package(s) only in the first, %d only in the second, %d with other files or text"), NumOnlyInFirst, NumOnlyInSecond, NumDiffer);
}

static TMap<FString, uLang::EPackageRole> GatherPackageRoles(const uLang::CSourceProject& Project)
{
	TMap<FString, uLang::EPackageRole> Roles;
	for (const uLang::CSourceProject::SPackage& Entry : Project._Packages)
	{
		if (Entry._Package.IsValid())
		{
			Roles.Add(FString(UTF8_TO_TCHAR(Entry._Package->GetName().AsCString())), Entry._Package->GetSettings()._Role);
		}
	}
	return Roles;
}

/** A local compile of the editor's program over a given project source: what it compiled, and what its program declares. */
struct FCompiledOver
{
	bool bSucceeded = false;

	/** Whether the program declares AddedClassName. */
	bool bHasAddedClass = false;

	int32 DiagnosticNum = 0;

	double Seconds = 0.0;

	TSet<FString> ClassPaths;

	TMap<FString, FPackageSources> Packages;

	/** Of the packages of the project compiled. */
	TMap<FString, uLang::EPackageRole> Roles;

	/** As the compile's timing names it. */
	FString Route;
};

static FCompiledOver CompileOver(const FVerseCodeModel& HostCodeModel, TConstArrayView<FVerseCodeModelSourceOverride> Overrides, const TSharedPtr<FVerseCodeModelProjectSource>& ProjectSource)
{
	FCompiledOver Result;

	TOptional<FVerseCodeModelBuildInputs> Inputs = HostCodeModel.Source().DescribeInputsWithOverrides(Overrides);
	if (!Inputs.IsSet())
	{
		return Result;
	}
	Inputs->ProjectSource = ProjectSource;

	const double StartSeconds = FPlatformTime::Seconds();
	const TSharedRef<FVerseCodeModelCompiler> Compiler = FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs.GetValue()));
	const TSharedPtr<IVerseCodeModelProgram> Program = Compiler->Compile();
	Result.Seconds = FPlatformTime::Seconds() - StartSeconds;
	if (!Program.IsValid())
	{
		return Result;
	}

	Result.bSucceeded = Program->Succeeded();
	Result.DiagnosticNum = Program->GetDiagnostics().Num();
	const UE::VerseCodeModel::FCompiledProgram& Compiled = UE::VerseCodeModel::FCompiledProgram::Get(*Program);
	Result.Packages = GatherPackageSources(*Compiled.GetSourceProject());
	Result.Roles = GatherPackageRoles(*Compiled.GetSourceProject());
	Result.Route = Compiled.GetCompileTiming().Route;

	const FVerseCodeModel CodeModel(Compiler);
	TArray<UE::Core::FVersePath> ClassPaths;
	CodeModel.Query().GatherAllClassVersePaths(ClassPaths);
	for (const UE::Core::FVersePath& ClassPath : ClassPaths)
	{
		Result.bHasAddedClass |= GetVersePathLeaf(ClassPath).Equals(AddedClassName, ESearchCase::CaseSensitive);
		Result.ClassPaths.Add(FString(ClassPath.AsStringView()));
	}
	return Result;
}

static FString DescribeCompiledOver(const FCompiledOver& Compiled)
{
	return FString::Printf(TEXT("succeeded %d, %d diagnostic(s), %d class(es), %.3f s"),
		Compiled.bSucceeded ? 1 : 0, Compiled.DiagnosticNum, Compiled.ClassPaths.Num(), Compiled.Seconds);
}

} // namespace VerseCodeModelProjectSourceTestsPrivate

// -----------------------------------------------------------------------------------------------------
// The project source the editor's compiler hands out with the inputs it describes: one for its program,
// taken from its Verse build. Each compile over it loads its own project from the .vproject, so a
// compile's override changes its own project only, and the next compile reads the file as it is; and a
// compile over it gives what a compile that assembles its own gives.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelProjectSourceSharedTest, "System.VerseCodeModel.ProjectSource.SharedByVariants", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelProjectSourceSharedTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelProjectSourceTestsPrivate;

	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr || CodeModelSubsystem->GetCodeModel().GetState() != EVerseCodeModelState::Available)
	{
		AddInfo(TEXT("The editor has no Verse program to vary; the project source is not checked."));
		return true;
	}

	const FVerseCodeModel& HostCodeModel = CodeModelSubsystem->GetCodeModel();
	const FString FilePath = FindEditableSourceFile(HostCodeModel);
	FString FileText;
	if (FilePath.IsEmpty() || !FFileHelper::LoadFileToString(FileText, *FilePath))
	{
		AddInfo(TEXT("The editor's program has no class in a file to edit; the project source is not checked."));
		return true;
	}

	const TOptional<FVerseCodeModelBuildInputs> FirstInputs = HostCodeModel.Source().DescribeInputsWithOverrides(TConstArrayView<FVerseCodeModelSourceOverride>());
	const TOptional<FVerseCodeModelBuildInputs> SecondInputs = HostCodeModel.Source().DescribeInputsWithOverrides(TConstArrayView<FVerseCodeModelSourceOverride>());
	if (!TestTrue(TEXT("The editor's compiler describes its inputs"), FirstInputs.IsSet() && SecondInputs.IsSet())
		|| !TestTrue(TEXT("The inputs carry a project source"), FirstInputs->ProjectSource.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("Every description of the same program carries the same project source"), FirstInputs->ProjectSource == SecondInputs->ProjectSource);

	const FVerseCodeModelProjectSource::FState& State = UE::VerseCodeModel::FProjectSourceAccess::GetState(*FirstInputs->ProjectSource);
	TestTrue(TEXT("The project source was taken from the editor's Verse build, with the source of its packages"), State.PackageSources.IsValid() && !State.PackageSources->IsEmpty());

	// A class of its own at the end of the file, which nothing else in the project names.
	const FVerseCodeModelSourceOverride Override{ FilePath, FileText + FString::Printf(TEXT("\n%s := class {}\n"), AddedClassName) };
	const TConstArrayView<FVerseCodeModelSourceOverride> WithOverride = MakeArrayView(&Override, 1);
	const TConstArrayView<FVerseCodeModelSourceOverride> WithoutOverride;

	const FCompiledVariant Typed = CompileVariant(HostCodeModel, WithOverride, /*bShareProjectSource*/ true);
	TestTrue(TEXT("A variant over the project source compiles"), Typed.bDescribed && Typed.bSucceeded);
	TestTrue(TEXT("And declares the class its override adds"), Typed.bHasAddedClass);

	const FCompiledVariant Untyped = CompileVariant(HostCodeModel, WithoutOverride, /*bShareProjectSource*/ true);
	TestTrue(TEXT("The next variant over the project source compiles"), Untyped.bDescribed && Untyped.bSucceeded);
	TestFalse(TEXT("And reads the file as it is: the override before it changed a project of its own"), Untyped.bHasAddedClass);

	const FCompiledVariant TypedAgain = CompileVariant(HostCodeModel, WithOverride, /*bShareProjectSource*/ true);
	TestTrue(TEXT("The same override compiles over the project source again"), TypedAgain.bSucceeded && TypedAgain.bHasAddedClass);

	const FCompiledVariant Own = CompileVariant(HostCodeModel, WithOverride, /*bShareProjectSource*/ false);
	TestTrue(TEXT("A variant that assembles its own project source compiles"), Own.bDescribed && Own.bSucceeded && Own.bHasAddedClass);
	TestEqual(TEXT("And reports what the variant over the project source reports"), Typed.DiagnosticNum, Own.DiagnosticNum);

	// Two compiles at once over the same project source: each loads its own project.
	TOptional<FVerseCodeModelBuildInputs> RunningInputs = HostCodeModel.Source().DescribeInputsWithOverrides(WithOverride);
	if (TestTrue(TEXT("The inputs are described once more"), RunningInputs.IsSet()))
	{
		const TSharedRef<FVerseCodeModelCompiler> RunningCompiler = FVerseCodeModelCompiler::MakeLocal(MoveTemp(RunningInputs.GetValue()));
		TSharedPtr<IVerseCodeModelProgram> RunningProgram;
		RunningCompiler->CompileAsync(
			[&RunningProgram](TSharedPtr<IVerseCodeModelProgram> Program)
			{
				RunningProgram = MoveTemp(Program);
			});

		const FCompiledVariant Beside = CompileVariant(HostCodeModel, WithoutOverride, /*bShareProjectSource*/ true);
		TestTrue(TEXT("A variant compiled while another runs over the project source compiles"), Beside.bSucceeded && !Beside.bHasAddedClass);

		RunningCompiler->WaitForCompile();
		TestTrue(TEXT("The compile that was running is over, and compiled"), RunningProgram.IsValid() && RunningProgram->Succeeded());
	}

	// The compiler above went with its program, which is freed off the game thread while this compile loads its project.
	const FCompiledVariant AfterFree = CompileVariant(HostCodeModel, WithOverride, /*bShareProjectSource*/ true);
	TestTrue(TEXT("A variant compiled while the program before it is freed compiles"), AfterFree.bSucceeded && AfterFree.bHasAddedClass);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// What lets a compile build, and its program be freed, off the game thread: the project it compiles
// shares no object with the editor's project, which Solaris goes on using on the game thread. uLang
// counts references without atomics, so one shared object would be a race.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelProjectSourceSharesNothingTest, "System.VerseCodeModel.ProjectSource.CompilesShareNothing", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelProjectSourceSharesNothingTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelProjectSourceTestsPrivate;

	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr || CodeModelSubsystem->GetCodeModel().GetState() != EVerseCodeModelState::Available)
	{
		AddInfo(TEXT("The editor has no Verse program to vary; the project source is not checked."));
		return true;
	}

	const TSharedPtr<ISolIdeSourceProject>& EditorProject = ISolarisLoadCompilerModule::Get().GetSourceProject();
	if (!EditorProject.IsValid())
	{
		AddInfo(TEXT("The editor's Verse build left no source project; what a compile shares is not checked."));
		return true;
	}

	const FVerseCodeModel& HostCodeModel = CodeModelSubsystem->GetCodeModel();
	const FString FilePath = FindEditableSourceFile(HostCodeModel);
	FString FileText;
	if (FilePath.IsEmpty() || !FFileHelper::LoadFileToString(FileText, *FilePath))
	{
		AddInfo(TEXT("The editor's program has no class in a file to edit; the project source is not checked."));
		return true;
	}

	const FVerseCodeModelSourceOverride Override{ FilePath, FileText + FString::Printf(TEXT("\n%s := class {}\n"), AddedClassName) };
	const TConstArrayView<FVerseCodeModelSourceOverride> WithOverride = MakeArrayView(&Override, 1);
	const TConstArrayView<FVerseCodeModelSourceOverride> WithoutOverride;

	TOptional<FVerseCodeModelBuildInputs> Inputs = HostCodeModel.Source().DescribeInputsWithOverrides(WithOverride);
	if (!TestTrue(TEXT("The editor's compiler describes its inputs, with a project source"), Inputs.IsSet() && Inputs->ProjectSource.IsValid()))
	{
		return false;
	}

	// Read before the optional below goes: it counts as a reference itself, for as long as it lives.
	const uLang::TOptional<uLang::TSRef<uLang::IIrGeneratorPass>> RegisteredIrGenerator = uLang::GetModularFeature<uLang::IIrGeneratorPass>();
	const uint32 IrGeneratorRefCount = RegisteredIrGenerator.IsSet() ? (*RegisteredIrGenerator)->GetRefCount() : 0;

	const uLang::CSourceProject& EditorSourceProject = *EditorProject->GetProject();
	const TMap<const uLang::CSharedMix*, uint32> EditorObjects = GatherProjectObjects(EditorSourceProject);
	TestTrue(TEXT("The editor's project holds packages, modules and files"), EditorObjects.Num() > 0);

	TSharedPtr<FVerseCodeModelCompiler> Compiler = FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs.GetValue()));
	TSharedPtr<IVerseCodeModelProgram> Program = Compiler->Compile();
	if (RegisteredIrGenerator.IsSet())
	{
		TestEqual(TEXT("The compiled program holds no reference to the registered IR generator, which every build manager would share"),
			static_cast<int32>((*RegisteredIrGenerator)->GetRefCount()), static_cast<int32>(IrGeneratorRefCount));
	}
	else
	{
		AddInfo(TEXT("No IR generator is registered; that a compiled program holds none is not checked."));
	}
	if (!TestTrue(TEXT("A variant over the project source compiles"), Program.IsValid() && Program->Succeeded()))
	{
		return false;
	}
	TestEqual(TEXT("It loaded its project from the .vproject"), FString(UE::VerseCodeModel::FCompiledProgram::Get(*Program).GetCompileTiming().Route), FString(TEXT("verse-project")));

	{
		const TMap<const uLang::CSharedMix*, uint32> CompiledObjects = GatherProjectObjects(
			*UE::VerseCodeModel::FCompiledProgram::Get(*Program).GetSourceProject());
		TestTrue(TEXT("The compiled project holds packages, modules and files"), CompiledObjects.Num() > 0);
		TestEqual(TEXT("The compiled project shares no package, module, file or digest with the editor's project"),
			CountSharedObjects(CompiledObjects, EditorObjects), 0);
		AddInfo(FString::Printf(TEXT("%d object(s) in the editor's project, %d in the project compiled."), EditorObjects.Num(), CompiledObjects.Num()));
	}

	{
		// The check above can fail: a shallow copy, which a compile must not be over, shares.
		const TSharedRef<ISolIdeSourceProject> ShallowCopy = EditorProject->MakeShallowCopy();
		TestTrue(TEXT("A shallow copy of the editor's project is seen to share with it"),
			CountSharedObjects(GatherProjectObjects(*ShallowCopy->GetProject()), EditorObjects) > 0);
	}

	// Builds off the game thread, compiles beside them, and programs freed off the game thread while the next compile
	// loads its project: a shared object would have its count changed from two threads.
	Program.Reset();
	Compiler.Reset();
	const int32 NumRounds = 4;
	for (int32 Round = 0; Round < NumRounds; ++Round)
	{
		TOptional<FVerseCodeModelBuildInputs> RunningInputs = HostCodeModel.Source().DescribeInputsWithOverrides(Round % 2 == 0 ? WithOverride : WithoutOverride);
		if (!TestTrue(TEXT("The inputs are described for a round"), RunningInputs.IsSet()))
		{
			return false;
		}

		const TSharedRef<FVerseCodeModelCompiler> RunningCompiler = FVerseCodeModelCompiler::MakeLocal(MoveTemp(RunningInputs.GetValue()));
		TSharedPtr<IVerseCodeModelProgram> RunningProgram;
		RunningCompiler->CompileAsync(
			[&RunningProgram](TSharedPtr<IVerseCodeModelProgram> CompiledProgram)
			{
				RunningProgram = MoveTemp(CompiledProgram);
			});

		const FCompiledVariant Beside = CompileVariant(HostCodeModel, WithoutOverride, /*bShareProjectSource*/ true);
		TestTrue(TEXT("A variant compiled beside a running one compiles"), Beside.bSucceeded);

		RunningCompiler->WaitForCompile();
		TestTrue(TEXT("The compile that was running compiled"), RunningProgram.IsValid() && RunningProgram->Succeeded());
	}

	UE::VerseCodeModel::WaitForProgramDisposals();

	const TMap<const uLang::CSharedMix*, uint32> EditorObjectsAfter = GatherProjectObjects(EditorSourceProject);
	int32 NumChanged = EditorObjectsAfter.Num() == EditorObjects.Num() ? 0 : 1;
	for (const TPair<const uLang::CSharedMix*, uint32>& Object : EditorObjects)
	{
		const uint32* CountAfter = EditorObjectsAfter.Find(Object.Key);
		NumChanged += (CountAfter == nullptr || *CountAfter != Object.Value) ? 1 : 0;
	}
	TestEqual(TEXT("No object of the editor's project was added, removed or had its reference count changed by the compiles"), NumChanged, 0);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The project source the editor's compiler takes from its Verse build, which spares each local compile
// the assembly: where each package has its source, as plain values. A compile over it, which loads the
// .vproject, gives what a compile over a project assembled for it gives, package for package.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelProjectSourceFromEditorBuildTest, "System.VerseCodeModel.ProjectSource.TakenFromEditorBuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelProjectSourceFromEditorBuildTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelProjectSourceTestsPrivate;

	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr || CodeModelSubsystem->GetCodeModel().GetState() != EVerseCodeModelState::Available)
	{
		AddInfo(TEXT("The editor has no Verse program; the project source is not checked."));
		return true;
	}

	const TSharedPtr<ISolIdeSourceProject>& EditorProject = ISolarisLoadCompilerModule::Get().GetSourceProject();
	if (!EditorProject.IsValid())
	{
		AddInfo(TEXT("The editor's Verse build left no source project; the project source is not checked."));
		return true;
	}

	const FVerseCodeModel& HostCodeModel = CodeModelSubsystem->GetCodeModel();
	const TMap<FString, uLang::EPackageRole> EditorRoles = GatherPackageRoles(*EditorProject->GetProject());
	const TMap<const uLang::CSharedMix*, uint32> EditorObjects = GatherProjectObjects(*EditorProject->GetProject());

	const TSharedRef<FVerseCodeModelProjectSource> Taken = UE::VerseCodeModel::FProjectSourceAccess::MakeFromEditorBuild(*EditorProject);
	FVerseCodeModelProjectSource::FState& TakenState = UE::VerseCodeModel::FProjectSourceAccess::GetState(*Taken);
	if (!TestTrue(TEXT("A project source taken from the editor's build knows where its packages have their source"), TakenState.PackageSources.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("It has a source for a package of the editor's project at least"), TakenState.PackageSources->Num() > 0 && TakenState.PackageSources->Num() <= EditorRoles.Num());
	TestTrue(TEXT("Taking it left the roles of the editor's project as they were"), GatherPackageRoles(*EditorProject->GetProject()).OrderIndependentCompareEqual(EditorRoles));
	TestTrue(TEXT("And the reference counts of its objects"), GatherProjectObjects(*EditorProject->GetProject()).OrderIndependentCompareEqual(EditorObjects));

	// For comparison, a project source with no package sources, over which each compile assembles its project.
	const TSharedRef<FVerseCodeModelProjectSource> Assembled = UE::VerseCodeModel::FProjectSourceAccess::Make();
	const TConstArrayView<FVerseCodeModelSourceOverride> WithoutOverride;
	const FCompiledOver OverAssembled = CompileOver(HostCodeModel, WithoutOverride, Assembled);
	const FCompiledOver OverTaken = CompileOver(HostCodeModel, WithoutOverride, Taken);
	TestEqual(TEXT("The compile over the taken project source loaded the .vproject"), OverTaken.Route, FString(TEXT("verse-project")));
	TestEqual(TEXT("The compile over the other assembled its project on the game thread"), OverAssembled.Route, FString(TEXT("game-thread-fallback")));

	// A package that is source when assembled must be source when taken: left external, a compile would read its
	// digest in place of its source. The reverse is a package assembled as external from what an earlier build
	// left, whose source the taken project compiles.
	int32 NumOnlyInOne = OverTaken.Roles.Num() == OverAssembled.Roles.Num() ? 0 : 1;
	int32 NumLeftExternal = 0;
	int32 NumSourceOnlyWhenTaken = 0;
	for (const TPair<FString, uLang::EPackageRole>& TakenRole : OverTaken.Roles)
	{
		const uLang::EPackageRole* AssembledRole = OverAssembled.Roles.Find(TakenRole.Key);
		if (AssembledRole == nullptr)
		{
			++NumOnlyInOne;
			AddInfo(FString::Printf(TEXT("Only in the project loaded from the .vproject: %s"), *TakenRole.Key));
			continue;
		}

		if (TakenRole.Value == uLang::EPackageRole::External && *AssembledRole == uLang::EPackageRole::Source)
		{
			++NumLeftExternal;
			AddInfo(FString::Printf(TEXT("External when loaded, source when assembled: %s"), *TakenRole.Key));
		}
		NumSourceOnlyWhenTaken += (TakenRole.Value == uLang::EPackageRole::Source && *AssembledRole == uLang::EPackageRole::External) ? 1 : 0;
	}
	TestEqual(TEXT("The loaded project and an assembled one have the same packages"), NumOnlyInOne, 0);
	TestEqual(TEXT("No package that is source when assembled is external when loaded"), NumLeftExternal, 0);
	AddInfo(FString::Printf(TEXT("%d package(s), %d with a source taken, %d source when loaded and external when assembled."),
		OverTaken.Roles.Num(), TakenState.PackageSources->Num(), NumSourceOnlyWhenTaken));

	const auto TestSameProgram = [this](const TCHAR* Label, const FCompiledOver& First, const FCompiledOver& Second)
	{
		AddInfo(FString::Printf(TEXT("%s, over an assembled project: %s."), Label, *DescribeCompiledOver(First)));
		AddInfo(FString::Printf(TEXT("%s, over the .vproject: %s."), Label, *DescribeCompiledOver(Second)));
		TestTrue(FString::Printf(TEXT("%s: both compiles succeed"), Label), First.bSucceeded && Second.bSucceeded);
		TestEqual(FString::Printf(TEXT("%s: both report as many diagnostics"), Label), Second.DiagnosticNum, First.DiagnosticNum);
		TestTrue(FString::Printf(TEXT("%s: both declare classes"), Label), First.ClassPaths.Num() > 0);
		TestEqual(FString::Printf(TEXT("%s: no class is declared over the assembled project alone"), Label), First.ClassPaths.Difference(Second.ClassPaths).Num(), 0);
		TestEqual(FString::Printf(TEXT("%s: no class is declared over the .vproject alone"), Label), Second.ClassPaths.Difference(First.ClassPaths).Num(), 0);
		TestEqual(FString::Printf(TEXT("%s: both compiled the same files, with the same text"), Label),
			SummarizeSourceDifferences(First.Packages, Second.Packages), FString());
	};
	TestSameProgram(TEXT("Without typed text"), OverAssembled, OverTaken);

	const FString FilePath = FindEditableSourceFile(HostCodeModel);
	FString FileText;
	if (FilePath.IsEmpty() || !FFileHelper::LoadFileToString(FileText, *FilePath))
	{
		AddInfo(TEXT("The editor's program has no class in a file to edit; typed text is not compiled."));
		return true;
	}

	const FVerseCodeModelSourceOverride Override{ FilePath, FileText + FString::Printf(TEXT("\n%s := class {}\n"), AddedClassName) };
	const TConstArrayView<FVerseCodeModelSourceOverride> WithOverride = MakeArrayView(&Override, 1);
	const FCompiledOver TypedOverAssembled = CompileOver(HostCodeModel, WithOverride, Assembled);
	const FCompiledOver TypedOverTaken = CompileOver(HostCodeModel, WithOverride, Taken);
	TestSameProgram(TEXT("With typed text"), TypedOverAssembled, TypedOverTaken);
	TestTrue(TEXT("The compile over the .vproject declares the class the typed text adds"), TypedOverTaken.bHasAddedClass);
	TestTrue(TEXT("As the compile over the assembled project does"), TypedOverAssembled.bHasAddedClass);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// One unit, one thread at a time: an asynchronous compile over the project source makes its toolchain
// and semantic program on the thread that builds, not on the game thread, and its program is freed off
// the game thread as well.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelProjectSourceUnitOffGameThreadTest, "System.VerseCodeModel.ProjectSource.UnitMadeAndFreedOffGameThread", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelProjectSourceUnitOffGameThreadTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelProjectSourceTestsPrivate;

	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr || CodeModelSubsystem->GetCodeModel().GetState() != EVerseCodeModelState::Available)
	{
		AddInfo(TEXT("The editor has no Verse program to vary; where a unit lives is not checked."));
		return true;
	}

	TOptional<FVerseCodeModelBuildInputs> Inputs = CodeModelSubsystem->GetCodeModel().Source().DescribeInputsWithOverrides(TConstArrayView<FVerseCodeModelSourceOverride>());
	if (!TestTrue(TEXT("The editor's compiler describes its inputs, with a project source"), Inputs.IsSet() && Inputs->ProjectSource.IsValid()))
	{
		return false;
	}

	TSharedPtr<FVerseCodeModelCompiler> Compiler = FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs.GetValue()));
	TSharedPtr<IVerseCodeModelProgram> Program;
	bool bCompleted = false;
	Compiler->CompileAsync(
		[&Program, &bCompleted](TSharedPtr<IVerseCodeModelProgram> Compiled)
		{
			Program = MoveTemp(Compiled);
			bCompleted = true;
		});

	// Completions are delivered as game thread tasks, which the test has to run itself: it is holding the game thread.
	const double Deadline = FPlatformTime::Seconds() + 300.0;
	while (!bCompleted && FPlatformTime::Seconds() < Deadline)
	{
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		FPlatformProcess::Sleep(0.001f);
	}
	if (!TestTrue(TEXT("The compile completes and compiles"), bCompleted && Program.IsValid() && Program->Succeeded()))
	{
		return false;
	}

	const UE::VerseCodeModel::FCompiledProgram& Compiled = UE::VerseCodeModel::FCompiledProgram::Get(*Program);
	const uint32 BuildThreadId = Compiled.GetBuildRun().ThreadId;
	TestTrue(TEXT("The build ran off the game thread"), BuildThreadId != 0 && BuildThreadId != GGameThreadId);
	TestEqual(TEXT("The toolchain and the semantic program were made by the thread that built them"),
		static_cast<const UE::VerseCodeModel::FLocalBuild&>(Compiled.GetBuild()).GetCreatingThreadId(), BuildThreadId);

	Program.Reset();
	Compiler.Reset();
	UE::VerseCodeModel::WaitForProgramDisposals();
	const uint32 FreeThreadId = UE::VerseCodeModel::FLocalBuild::GetLastFreeThreadId();
	TestTrue(TEXT("The unit was freed off the game thread"), FreeThreadId != 0 && FreeThreadId != GGameThreadId);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
