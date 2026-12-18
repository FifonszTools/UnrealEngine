// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/VerseCodeModelLocalCompiler.h"

#include "Async/Async.h"
#include "Compiler/VerseCodeModelCompiledProgram.h"
#include "Compiler/VerseCodeModelLocalBuild.h"
#include "Compiler/VerseCodeModelNamedNativePackages.h"
#include "Compiler/VerseCodeModelProgramMaps.h"
#include "Compiler/VerseCodeModelProjectSourceState.h"
#include "Compiler/VerseCodeModelVerseProject.h"
#include "CoreGlobals.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/Thread.h"
#include "ISolarisIde.h"
#include "ISolarisModule.h"
#include "IVerseNativeModule.h"
#include "Logging/LogVerbosity.h"
#include "Math/IntPoint.h"
#include "Misc/App.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SolBuildDiagnostic.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "ULangUEUtils.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VersePackagePaths.h"
#include "VerseVM/VVMVerseNativeTypeDesc.h"

#include "uLang/CompilerPasses/CompilerTypes.h"
#include "uLang/CompilerPasses/VerseDialect.h"
#include "uLang/Diagnostics/Diagnostics.h"
#include "uLang/Diagnostics/Glitch.h"
#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/SourceProject/SourceDataProject.h"
#include "uLang/SourceProject/SourceFileProject.h"
#include "uLang/SourceProject/SourceProject.h"
#include "uLang/SourceProject/UploadedAtFNVersion.h"
#include "uLang/SourceProject/VerseScope.h"
#include "uLang/Toolchain/Toolchain.h"

DEFINE_LOG_CATEGORY(LogVerseCodeModelCompileTiming);

namespace UE::VerseCodeModel
{

namespace Private
{
	/**
	 * A snippet whose text a save replaces in the compiled program, as a Solaris save does for its data sources, while
	 * the program's tree stays the one parsed from the old text until the next compile.
	 */
	class FSavableSourceSnippet : public uLang::ISourceSnippet
	{
	public:
		FSavableSourceSnippet(uLang::CUTF8String&& InPath, uLang::CUTF8String&& InText)
			: Path(MoveTemp(InPath))
			, Text(MoveTemp(InText))
		{
		}

		void ReplaceText(uLang::CUTF8String&& InText)
		{
			Text = MoveTemp(InText);
			bTextReplaced = true;
		}

		//~ Begin uLang::ISourceSnippet interface
		virtual uLang::CUTF8String GetPath() const override { return Path; }
		virtual void SetPath(const uLang::CUTF8String& InPath) override { Path = InPath; }
		virtual bool IsInMemoryOnly() const override { return true; }
		virtual uLang::TOptional<uLang::CUTF8String> GetText() const override { return Text; }
		virtual uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> GetVst() const override { return Vst; }
		virtual void SetVst(Verse::Vst::TNodeRef<Verse::Vst::Snippet> Snippet) override { Vst = Snippet; }
		virtual bool IsSnippetValid(Verse::Vst::Snippet& Snippet) const override { return !bTextReplaced && Snippet.GetSnippetPath() == Path; }
		//~ End uLang::ISourceSnippet interface

	private:
		uLang::CUTF8String Path;
		uLang::CUTF8String Text;
		uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Vst;
		bool bTextReplaced = false;
	};

	/** A file of a project package, and the module that holds it. */
	struct FProjectFile
	{
		uLang::CSourceModule* Owner = nullptr;

		uLang::TSPtr<uLang::ISourceSnippet> Snippet;
	};

	/** The project's file at Path: Owner is null when no package of the project holds one. */
	static FProjectFile FindProjectFile(uLang::CSourceProject& Project, const uLang::CUTF8String& Path)
	{
		FProjectFile Found;
		for (uLang::CSourceProject::SPackage& Entry : Project._Packages)
		{
			if (!Entry._Package.IsValid())
			{
				continue;
			}

			Entry._Package->_RootModule->VisitAll(
				[&Path, &Found](uLang::CSourceModule& Module) -> bool
				{
					for (const uLang::TSRef<uLang::ISourceSnippet>& Snippet : Module._SourceSnippets)
					{
						if (Snippet->GetPath() == Path)
						{
							Found.Owner = &Module;
							Found.Snippet = Snippet;
							return false;
						}
					}
					return true;
				});

			if (Found.Owner != nullptr)
			{
				break;
			}
		}

		return Found;
	}

	/** The snippet AddSnippets compiled for Path: only the package it adds them to holds FSavableSourceSnippets. */
	static FSavableSourceSnippet* FindCompiledSnippet(uLang::CSourceProject& Project, const uLang::CUTF8String& Path)
	{
		FSavableSourceSnippet* Found = nullptr;
		for (uLang::CSourceProject::SPackage& Entry : Project._Packages)
		{
			if (!Entry._Package.IsValid() || Entry._Package->GetName() != ISolIdeDataSource::DefaultDataSourceName)
			{
				continue;
			}

			Entry._Package->_RootModule->VisitAll(
				[&Path, &Found](uLang::CSourceModule& Module) -> bool
				{
					for (const uLang::TSRef<uLang::ISourceSnippet>& Snippet : Module._SourceSnippets)
					{
						if (Snippet->GetPath() == Path)
						{
							Found = static_cast<FSavableSourceSnippet*>(Snippet.Get());
							return false;
						}
					}
					return true;
				});
		}

		return Found;
	}

	/**
	 * Puts a snippet with Text where the project holds the file at Path, in the same module so the file's place
	 * in the Verse path tree is unchanged. False when no package of the project holds that file.
	 */
	static bool ReplaceProjectFileText(uLang::CSourceProject& Project, const uLang::CUTF8String& Path, const FString& Text)
	{
		const FProjectFile File = FindProjectFile(Project, Path);
		if (File.Owner == nullptr)
		{
			return false;
		}

		File.Owner->RemoveSnippet(File.Snippet.AsRef(), /*bRecursive*/ false);
		File.Owner->AddSnippet(uLang::TSRef<uLang::CSourceDataSnippet>::New(
			uLang::CUTF8String(Path),
			FULangConversionUtils::FStringToULangStr(Text)));
		return true;
	}

	/**
	 * The folders from the one holding the snippet at RootSnippetPath down to the one holding FilePath, each a module of
	 * the snippets' package; false when FilePath is not a .verse file under that folder.
	 */
	static bool GetModuleStepsBelow(const FString& RootSnippetPath, const FString& FilePath, TArray<FString>& OutSteps)
	{
		OutSteps.Reset();

		FString RootFolder = FPaths::GetPath(FPaths::ConvertRelativePathToFull(RootSnippetPath));
		FPaths::NormalizeDirectoryName(RootFolder);
		FString FileFolder = FPaths::GetPath(FPaths::ConvertRelativePathToFull(FilePath));
		FPaths::NormalizeDirectoryName(FileFolder);

		if (!FPaths::GetExtension(FilePath).Equals(TEXT("verse"), ESearchCase::IgnoreCase))
		{
			return false;
		}

		if (FileFolder.Equals(RootFolder, ESearchCase::IgnoreCase))
		{
			return true;
		}

		if (!FileFolder.StartsWith(RootFolder + TEXT("/"), ESearchCase::IgnoreCase))
		{
			return false;
		}

		FileFolder.RightChopInline(RootFolder.Len() + 1);
		FileFolder.ParseIntoArray(OutSteps, TEXT("/"));
		return true;
	}

	/** Case-sensitive, unlike FString's ==: the compile names its snippets byte for byte, so two paths that differ only by case are two snippets. */
	static bool IsSamePath(const FString& Path, const FString& OtherPath)
	{
		return Path.Equals(OtherPath, ESearchCase::CaseSensitive);
	}

	static const FVerseCodeModelSourceOverride* FindOverride(const FVerseCodeModelBuildInputs& Inputs, const FString& Path)
	{
		return Inputs.Overrides.FindByPredicate(
			[&Path](const FVerseCodeModelSourceOverride& Override)
			{
				return IsSamePath(Override.Path, Path);
			});
	}

	static int32 ReadConsoleInt(const TCHAR* Name, int32 Default)
	{
		const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
		return Variable != nullptr ? Variable->GetInt() : Default;
	}

	static bool ReadConsoleBool(const TCHAR* Name)
	{
		const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
		return Variable != nullptr && Variable->GetBool();
	}

	/** What FSolarisIde::BuildAll hands the compiler for a build that only analyzes: the same versions and console switches. */
	static uLang::SBuildParams MakeBuildParams()
	{
		uLang::SBuildParams Params;
		Params._UploadedAtFNVersion = static_cast<uint32_t>(ReadConsoleInt(TEXT("Verse.UploadedAtFNVersion"), static_cast<int32>(VerseFN::UploadedAtFNVersion::Latest)));
		Params._CurrentFNVersion = static_cast<uint32_t>(ReadConsoleInt(TEXT("Verse.CurrentFNVersion"), static_cast<int32>(VerseFN::UploadedAtFNVersion::Latest)));
		Params._LinkType = uLang::SBuildParams::ELinkParam::Skip;
		Params._bSemanticAnalysisOnly = true;
		Params._bGenerateDigests = false;
		Params._bGenerateCode = false;
		Params._bQualifyIdentifiers = ReadConsoleBool(TEXT("Verse.AutoQualifyBeforeCompile"));
		Params._bPrintQualifiedCode = ReadConsoleBool(TEXT("Verse.LogAutoQualifiedCode"));
		return Params;
	}

	/** Solaris's conversion of a glitch, which it does not export. The asset locus is left out: the model reads none. */
	static FSolDiagnostic ToSolDiagnostic(const uLang::SGlitch& Glitch)
	{
		const uLang::SDiagnosticInfo& GlitchInfo = Glitch._Result.GetInfo();

		FSolDiagnostic Diagnostic;
		Diagnostic.Info.ReferenceCode = GlitchInfo.ReferenceCode;
		switch (GlitchInfo.Severity)
		{
		case uLang::EDiagnosticSeverity::Warning:
			Diagnostic.Info.Severity = ELogVerbosity::Warning;
			break;
		case uLang::EDiagnosticSeverity::Error:
			Diagnostic.Info.Severity = ELogVerbosity::Error;
			break;
		default:
			Diagnostic.Info.Severity = ELogVerbosity::Display;
			break;
		}
		Diagnostic.Info.Message = FULangConversionUtils::ULangStrToFString(Glitch._Result._Message);
		Diagnostic.Location.FilePath = FULangConversionUtils::ULangStrToFString(Glitch._Locus._SnippetPath);
		Diagnostic.Location.RowSpan = FIntPoint(Glitch._Locus._Range.BeginRow() + 1, Glitch._Locus._Range.EndRow() + 1);
		Diagnostic.Location.ColSpan = FIntPoint(Glitch._Locus._Range.BeginColumn() + 1, Glitch._Locus._Range.EndColumn() + 1);
		return Diagnostic;
	}

	/**
	 * The package the snippets compile in, as a Solaris dev environment sets one up for its data sources: at VersePath
	 * and dependent on every package the project already holds.
	 */
	static void AddSnippets(uLang::CSourceProject& SourceProject, const FVerseCodeModelBuildInputs& Inputs, const uLang::CUTF8String& VersePath)
	{
		if (Inputs.Snippets.IsEmpty())
		{
			return;
		}

		const uLang::CSourceProject::SPackage& Package = SourceProject.FindOrAddPackage(ISolIdeDataSource::DefaultDataSourceName, VersePath);
		Package._Package->SetVerseScope(static_cast<uLang::EVerseScope>(Inputs.VerseScope));
		if (Package._Package->GetSettings()._DependencyPackages.IsEmpty())
		{
			uLang::TArray<uLang::CUTF8String> DependencyPackageNames;
			DependencyPackageNames.Reserve(SourceProject._Packages.Num());
			for (const uLang::CSourceProject::SPackage& DependencyPackage : SourceProject._Packages)
			{
				if (&DependencyPackage != &Package)
				{
					DependencyPackageNames.Add(DependencyPackage._Package->GetName());
				}
			}
			Package._Package->SetDependencyPackages(MoveTemp(DependencyPackageNames));
		}

		for (const FVerseCodeModelSourceSnippet& Snippet : Inputs.Snippets)
		{
			const FVerseCodeModelSourceOverride* Override = FindOverride(Inputs, Snippet.Path);
			uLang::CSourceModule* Module = &*Package._Package->_RootModule;
			for (const FString& Step : Snippet.ModuleSteps)
			{
				const uLang::CUTF8String StepName = FULangConversionUtils::FStringToULangStr(Step);
				uLang::TOptional<uLang::TSRef<uLang::CSourceModule>> Submodule = Module->FindSubmodule(StepName);
				if (!Submodule.IsSet())
				{
					Submodule = uLang::TSRef<uLang::CSourceModule>::New(StepName);
					Module->_Submodules.Add(*Submodule);
				}
				Module = &**Submodule;
			}

			Module->AddSnippet(uLang::TSRef<FSavableSourceSnippet>::New(
				FULangConversionUtils::FStringToULangStr(Snippet.Path),
				FULangConversionUtils::FStringToULangStr(Override != nullptr ? Override->Text : Snippet.Text)));
		}
	}

	/** The native packages a compile of Inputs is rooted at: all of them, or in NamedNativePackagesWithSnippets mode those it names. */
	static TArray<const FVniPackageDesc*> GetRootNativePackages(const FVerseCodeModelBuildInputs& Inputs)
	{
		TArray<const FVniPackageDesc*> Packages = IVerseNativeModule::Get().GetAllVniPackages();
		if (Inputs.PackageMode != EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets)
		{
			return Packages;
		}

		TArray<FString> NamedVersePaths = Inputs.NativeVersePaths;
		for (const FVerseCodeModelSourceSnippet& Snippet : Inputs.Snippets)
		{
			const FVerseCodeModelSourceOverride* Override = FindOverride(Inputs, Snippet.Path);
			GatherNamedVersePaths(Override != nullptr ? Override->Text : Snippet.Text, NamedVersePaths);
		}

		const int32 NumPackages = Packages.Num();
		Packages.RemoveAll(
			[&NamedVersePaths](const FVniPackageDesc* Package)
			{
				const TCHAR* VersePath = Package->VersePath != nullptr ? Package->VersePath : TEXT("");
				const bool bNamed = IsNativePackageNamed(VersePath, NamedVersePaths);
				UE_LOGF(LogVerseCodeModel, VeryVerbose, "  Native package %ls/%ls at '%ls': %ls.",
					Package->Name.MountPointName, Package->Name.CppModuleName, VersePath, bNamed ? TEXT("named") : TEXT("left out"));
				return !bNamed;
			});

		UE_LOGF(LogVerseCodeModel, Verbose, "Local Verse compile rooted at %d of %d native package(s), for %d named Verse path(s).",
			Packages.Num(), NumPackages, NamedVersePaths.Num());
		return Packages;
	}

	static bool HasBPVersePackage(const uLang::CSourceProject& Project)
	{
		for (const uLang::CSourceProject::SPackage& Entry : Project._Packages)
		{
			if (Entry._Package.IsValid() && Entry._Package->GetSettings()._Dialect == uLang::EVerseDialect::BPVerse)
			{
				return true;
			}
		}
		return false;
	}

	/** A compile between its two halves: what the game thread assembled for the build, which can then run on any thread. */
	struct FPreparedCompile
	{
		/** Holds the build, and the result once there is one. */
		TSharedPtr<FCompiledProgram> Program;

		/** The unit the build runs in, which Program owns. */
		FLocalBuild* Build = nullptr;

		/** Set when the build loads its project from the .vproject: the file's full path. */
		FString VerseProjectFilePath;

		/** With VerseProjectFilePath: where the packages the file gives as digests have their source. Immutable, shared. */
		TSharedPtr<const FPackageSources> PackageSources;

		/**
		 * The inputs as they were when the compile began, for a build that loads its project: the build reads their plain
		 * values, and a fallback compiles them again.
		 */
		FVerseCodeModelBuildInputs Inputs;

		/** What loading the project led to. Written by the thread that builds, read once it is joined. */
		enum class ELoadOutcome : uint8
		{
			/** Nothing to load, or loaded and built. */
			None,

			/** Not built: the compile goes to the fallback, for LoadMessage. */
			Fallback,

			/** Not built: an override names no file of the loaded project, LoadMessage. */
			NotAFile,
		};

		ELoadOutcome LoadOutcome = ELoadOutcome::None;

		FString LoadMessage;

		/** What loading the project reported, which joins the build's glitches. Written by the thread that builds. */
		TArray<FSolDiagnostic> LoadDiagnostics;

		/** What assembling the project reported; the build's own glitches join it once the build is over. */
		TSharedRef<TArray<FSolDiagnostic>> SolDiagnostics = MakeShared<TArray<FSolDiagnostic>>();

		uLang::SBuildParams BuildParams;

		/** FPlatformTime::Seconds as the compile was asked for, and as PrepareCompile began. */
		double RequestSeconds = 0.0;

		double StartSeconds = 0.0;

		int32 NumSnippets = 0;

		int32 NumOverrides = 0;

		bool bHasProjectSource = false;

		/** False when assembling the inputs settled the result, which Program already holds. */
		bool bNeedsBuild = false;

		/**
		 * False when a package compiles as BPVerse: its names resolve through Solaris's definition provider, which serves
		 * one build at a time and finds and loads UObjects as it does. False as well when the process runs without threads,
		 * where a thread's function is never called.
		 */
		bool bCanBuildOffGameThread = false;
	};

	/** Where the editor's Verse build writes the .vproject of the project, which it rewrites after each build. */
	static FString GetVerseProjectFilePath()
	{
		return FPaths::ConvertRelativePathToFull(FVersePackagePaths::GetDefaultVerseProjectFilePath(FApp::GetProjectName()));
	}

	static FPreparedCompile AssembleCompile(const FVerseCodeModelBuildInputs& Inputs, double RequestSeconds, ELocalProjectRoute Route, const FString& VerseProjectFilePathOverride)
	{
		FPreparedCompile Prepared;
		Prepared.RequestSeconds = RequestSeconds;
		Prepared.StartSeconds = FPlatformTime::Seconds();
		Prepared.NumSnippets = Inputs.Snippets.Num();
		Prepared.NumOverrides = Inputs.Overrides.Num();

		// The passes, the toolchain and the semantic program are made by the thread that runs the build (FLocalBuild::Build).
		// Until a project is set, the build has an empty one, under the name the build manager gave it.
		TUniquePtr<FLocalBuild> OwnedBuild = MakeUnique<FLocalBuild>(uLang::TSRef<uLang::CSourceProject>::New("ProgramBuildManager"));
		FLocalBuild& Build = *OwnedBuild;
		Prepared.Build = OwnedBuild.Get();

		const TSharedRef<TArray<FSolDiagnostic>> SolDiagnostics = Prepared.SolDiagnostics;
		const TSharedRef<ISolarisIdeDiagnostics> DiagnosticSink = MakeIdeDiagnostics(
			[SolDiagnostics](const FSolDiagnostic& Diagnostic)
			{
				SolDiagnostics->Add(Diagnostic);
			});

		const TSharedRef<FCompiledProgram> Program = MakeShared<FCompiledProgram>(MoveTemp(OwnedBuild), /*bSucceeded*/ false, TArray<FVerseCodeModelDiagnostic>());
		Prepared.Program = Program;
		const uLang::CUTF8String VersePath = FULangConversionUtils::FStringToULangStr(Inputs.VersePath);

		const bool bNativeProjectSource = Inputs.PackageMode == EVerseCodeModelPackageMode::NativePackagesOnly
			|| Inputs.PackageMode == EVerseCodeModelPackageMode::NativePackagesWithSnippets
			|| Inputs.PackageMode == EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets;
		if (Inputs.PackageMode == EVerseCodeModelPackageMode::NativePackagesOnly && (!Inputs.Snippets.IsEmpty() || !Inputs.Overrides.IsEmpty()))
		{
			UE_LOGF(LogVerseCodeModel, Log, "A compile of the native packages alone takes no source: %d snippet(s) and %d override(s) are not compiled.",
				Inputs.Snippets.Num(), Inputs.Overrides.Num());
			return Prepared;
		}

		ISolarisModule& Solaris = ISolarisModule::Get();

		// The native packages come as a project of their own rather than the project's source filtered down to them:
		// assembling the project's source reflects its assets, which runs every asset reflector, ours included, inside this compile.
		const ISolarisModule::EBuildMode BuildMode = Inputs.PackageMode == EVerseCodeModelPackageMode::CompileFromSource
			? ISolarisModule::EBuildMode::All
			: ISolarisModule::EBuildMode::Incremental;
		FCompiledProgram::FCompileTiming& Timing = Program->AccessCompileTiming();
		bool bBuildsOnGameThread = Route == ELocalProjectRoute::GameThread;
		if (!bNativeProjectSource && Route == ELocalProjectRoute::VerseProject && Inputs.ProjectSource.IsValid())
		{
			// Plain values only: the thread that builds loads the project, adds the snippets and applies the overrides.
			const FString VerseProjectFilePath = VerseProjectFilePathOverride.IsEmpty() ? GetVerseProjectFilePath() : VerseProjectFilePathOverride;
			if (BuildMode != ISolarisModule::EBuildMode::Incremental)
			{
				// As before the .vproject: a compile in another build mode assembles its own project.
				UE_LOGF(LogVerseCodeModel, Log, "The .vproject serves the incremental build mode only: this compile assembles its own project.");
			}
			else if (!FProjectSourceAccess::GetState(*Inputs.ProjectSource).PackageSources.IsValid())
			{
				UE_LOGF(LogVerseCodeModel, Log, "The project source was not taken from the editor's Verse build, which tells where the packages the .vproject gives as digests have their source: this compile assembles its project and builds on the game thread.");
				bBuildsOnGameThread = true;
			}
			else if (!IFileManager::Get().FileExists(*VerseProjectFilePath))
			{
				UE_LOGF(LogVerseCodeModel, Log, "No .vproject at '%ls', which the editor writes at its first Verse build: this compile assembles its project and builds on the game thread.", *VerseProjectFilePath);
				bBuildsOnGameThread = true;
			}
			else
			{
				Timing.Route = TEXT("verse-project");
				Prepared.VerseProjectFilePath = VerseProjectFilePath;
				Prepared.PackageSources = FProjectSourceAccess::GetState(*Inputs.ProjectSource).PackageSources;
				Prepared.Inputs = Inputs;
				Prepared.BuildParams = MakeBuildParams();
				Prepared.bHasProjectSource = true;
				// A package that compiles as BPVerse is only found once the project is loaded, and sends the compile to the fallback.
				Prepared.bCanBuildOffGameThread = FPlatformProcess::SupportsMultithreading();
				Prepared.bNeedsBuild = true;
				Program->SetCanFreeOffGameThread(FPlatformProcess::SupportsMultithreading());
				return Prepared;
			}
		}

		TArray<const FVniPackageDesc*> RootNativePackages = bNativeProjectSource ? GetRootNativePackages(Inputs) : TArray<const FVniPackageDesc*>();
		const TOptional<TSharedRef<ISolIdeSourceProject>> ProjectSource = bNativeProjectSource
			? Solaris.CreateVniProjectSource(FApp::GetProjectName(), RootNativePackages, DiagnosticSink)
			: Solaris.CreateProjectSource(FApp::GetProjectName(), BuildMode, DiagnosticSink);

		Timing.Route = bNativeProjectSource ? TEXT("native-packages")
			: bBuildsOnGameThread && ProjectSource.IsSet() ? TEXT("game-thread-fallback")
			: ProjectSource.IsSet() ? TEXT("assembled-project")
			: TEXT("snippets-only");
		if (ProjectSource.IsSet())
		{
			if (bNativeProjectSource)
			{
				// Marked external, so that the digest the engine made of each package as it loaded is parsed in place of its
				// source, which a module need not ship.
				Solaris.IncrementalizeProjectSource(*ProjectSource, uLang::SBuildParams(), ISolarisModule::EBuildMode::Incremental);
			}
			Build.SetSourceProject((*ProjectSource)->GetProject());
		}
		else if (bNativeProjectSource)
		{
			UE_LOGF(LogVerseCodeModel, Log, "No Verse project source: the native packages cannot be compiled.");
			Program->SetResult(false, ToDiagnostics(*SolDiagnostics));
			return Prepared;
		}
		else
		{
			UE_LOGF(LogVerseCodeModel, Log, "No Verse project source for a local compile: only its snippets are compiled.");
		}

		AddSnippets(*Build.GetSourceProject(), Inputs, VersePath);

		for (const FVerseCodeModelSourceOverride& Override : Inputs.Overrides)
		{
			const bool bIsSnippet = Inputs.Snippets.ContainsByPredicate(
				[&Override](const FVerseCodeModelSourceSnippet& Snippet)
				{
					return IsSamePath(Snippet.Path, Override.Path);
				});
			const uLang::CUTF8String OverridePath = FULangConversionUtils::FStringToULangStr(Override.Path);
			const bool bReplaced = bIsSnippet || ReplaceProjectFileText(*Build.GetSourceProject(), OverridePath, Override.Text);
			if (!bReplaced)
			{
				UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not a file of the Verse project; no text can be compiled in its place.", *Override.Path);
				Program->SetResult(false, ToDiagnostics(*SolDiagnostics));
				return Prepared;
			}
		}

		Prepared.BuildParams = MakeBuildParams();
		Prepared.bHasProjectSource = ProjectSource.IsSet();
		Prepared.bCanBuildOffGameThread = !bBuildsOnGameThread && FPlatformProcess::SupportsMultithreading() && !HasBPVersePackage(*Build.GetSourceProject());
		Prepared.bNeedsBuild = true;
		return Prepared;
	}

	/** The game thread's half of a compile: what the build needs, assembled from Inputs. RequestSeconds is when the compile was asked for. */
	static FPreparedCompile PrepareCompile(const FVerseCodeModelBuildInputs& Inputs, double RequestSeconds, ELocalProjectRoute Route, const FString& VerseProjectFilePathOverride)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FLocalCompiler::PrepareCompile);

		FPreparedCompile Prepared = AssembleCompile(Inputs, RequestSeconds, Route, VerseProjectFilePathOverride);
		if (!Prepared.bNeedsBuild)
		{
			Prepared.Build->MakeUnbuiltProgram();
		}
		FCompiledProgram::FCompileTiming& Timing = Prepared.Program->AccessCompileTiming();
		Timing.PrepareSeconds = FPlatformTime::Seconds() - Prepared.StartSeconds;
		UE_LOGF(LogVerseCodeModelCompileTiming, Log, "Prepare (part of figure 1): %.4f s, route %ls, thread %u.",
			Timing.PrepareSeconds, Timing.Route, FPlatformTLS::GetCurrentThreadId());
		return Prepared;
	}

	/**
	 * Has the project compile Text in place of the file at Path: a file on disk keeps its snippet, which reads Text from then
	 * on, as the language server does with an open document; any other file is replaced as ReplaceProjectFileText does.
	 * False when no package of the project holds that file.
	 */
	static bool SetProjectFileText(uLang::CSourceProject& Project, const FString& Path, const FString& Text)
	{
		// Asked of the packages on disk only, which are the only ones whose modules and files are of the file classes.
		const uLang::CUTF8String NormalizedPath = uLang::FilePathUtils::NormalizePath(FULangConversionUtils::FStringToULangStr(Path));
		for (const uLang::CSourceProject::SPackage& Entry : Project._Packages)
		{
			if (!Entry._Package.IsValid() || Entry._Package->GetOrigin() != uLang::CSourcePackage::EOrigin::FileSystem)
			{
				continue;
			}

			// By their normalized path, whatever its case, as a file package finds its files.
			const uLang::TOptional<uLang::TSRef<uLang::CSourceFileSnippet>> File = static_cast<const uLang::CSourceFilePackage&>(*Entry._Package).FindSnippetByFilePath(NormalizedPath);
			if (File.IsSet())
			{
				(*File)->SetModifiedText(FULangConversionUtils::FStringToULangStr(Text));
				return true;
			}
		}

		return ReplaceProjectFileText(Project, FULangConversionUtils::FStringToULangStr(Path), Text);
	}

	/**
	 * The project of a compile that loads it, made by the thread that builds, in the unit the build runs in: the .vproject
	 * over a file system of the unit's own, the snippets' package and the overrides' text. False when the compile is not to
	 * be built, for the reason LoadOutcome gives.
	 */
	static bool LoadVerseProject(FPreparedCompile& Prepared)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FLocalCompiler::LoadVerseProject);

		const uLang::TSRef<uLang::CDiagnostics> LoadDiagnostics = uLang::TSRef<uLang::CDiagnostics>::New();
		const uLang::TSRef<uLang::CSourceFileProject> Project = LoadVerseProject(Prepared.VerseProjectFilePath, *Prepared.PackageSources, LoadDiagnostics);

		if (LoadDiagnostics->HasErrors())
		{
			FString FirstError;
			for (const uLang::TSRef<uLang::SGlitch>& Glitch : LoadDiagnostics->GetGlitches())
			{
				if (Glitch->_Result.IsError())
				{
					FirstError = FULangConversionUtils::ULangStrToFString(Glitch->_Result._Message);
					break;
				}
			}
			Prepared.LoadOutcome = FPreparedCompile::ELoadOutcome::Fallback;
			Prepared.LoadMessage = FString::Printf(TEXT("The .vproject '%s' loads with errors, the first: %s"), *Prepared.VerseProjectFilePath, *FirstError);
			return false;
		}

		if (HasBPVersePackage(*Project))
		{
			Prepared.LoadOutcome = FPreparedCompile::ELoadOutcome::Fallback;
			Prepared.LoadMessage = TEXT("A package of the .vproject compiles as BPVerse, which builds on the game thread only");
			return false;
		}

		for (const uLang::TSRef<uLang::SGlitch>& Glitch : LoadDiagnostics->GetGlitches())
		{
			Prepared.LoadDiagnostics.Add(ToSolDiagnostic(*Glitch));
		}

		Prepared.Build->SetSourceProject(Project, /*bOwnsSourceProject*/ true);
		const FVerseCodeModelBuildInputs& Inputs = Prepared.Inputs;
		AddSnippets(*Project, Inputs, FULangConversionUtils::FStringToULangStr(Inputs.VersePath));

		for (const FVerseCodeModelSourceOverride& Override : Inputs.Overrides)
		{
			const bool bIsSnippet = Inputs.Snippets.ContainsByPredicate(
				[&Override](const FVerseCodeModelSourceSnippet& Snippet)
				{
					return IsSamePath(Snippet.Path, Override.Path);
				});
			if (bIsSnippet)
			{
				continue;
			}

			if (!SetProjectFileText(*Project, Override.Path, Override.Text))
			{
				Prepared.LoadOutcome = FPreparedCompile::ELoadOutcome::NotAFile;
				Prepared.LoadMessage = FString::Printf(TEXT("'%s' is not a file of the Verse project; no text can be compiled in its place."), *Override.Path);
				return false;
			}
		}

		return true;
	}

	/** The half of a compile that runs on any thread: it reads and writes nothing but what PrepareCompile assembled for it. */
	static uLang::SBuildResults RunBuild(FPreparedCompile& Prepared)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FLocalCompiler::RunBuild);
		FCompiledProgram::FBuildRun BuildRun;
		BuildRun.ThreadId = FPlatformTLS::GetCurrentThreadId();
		BuildRun.StartSeconds = FPlatformTime::Seconds();
		UE_LOGF(LogVerseCodeModel, VeryVerbose, "Local Verse build begins on thread %u.", BuildRun.ThreadId);

		FCompiledProgram::FCompileTiming& Timing = Prepared.Program->AccessCompileTiming();
		if (!Prepared.VerseProjectFilePath.IsEmpty())
		{
			const bool bLoaded = LoadVerseProject(Prepared);
			Timing.ProjectReadySeconds = FPlatformTime::Seconds() - BuildRun.StartSeconds;
			Timing.ProjectReadyThreadId = BuildRun.ThreadId;
			UE_LOGF(LogVerseCodeModelCompileTiming, Log, "Figure 2 (project ready): %.4f s, route %ls, thread %u (game thread %u).",
				Timing.ProjectReadySeconds, Timing.Route, Timing.ProjectReadyThreadId, GGameThreadId);
			if (!bLoaded)
			{
				// A compile that is answered without a build: its program is read, so it gets an empty one, made here.
				if (Prepared.LoadOutcome == FPreparedCompile::ELoadOutcome::NotAFile)
				{
					Prepared.Build->MakeUnbuiltProgram();
				}
				BuildRun.EndSeconds = FPlatformTime::Seconds();
				Prepared.Program->SetBuildRun(BuildRun);
				return uLang::SBuildResults();
			}
		}

		const double BuildStartSeconds = FPlatformTime::Seconds();
		uLang::SBuildResults BuildResults = Prepared.Build->Build(Prepared.BuildParams);
		Timing.BuildSeconds = FPlatformTime::Seconds() - BuildStartSeconds;

		// Off the game thread only: there the sweep is free to the game thread, which a program that no reader ever reads
		// would otherwise pay for. A failed build is swept too, as a reader reads what it left.
		if (!IsInGameThread())
		{
			const double SweepStartSeconds = FPlatformTime::Seconds();
			TUniquePtr<FProgramMaps> Maps = MakeUnique<FProgramMaps>();
			BuildProgramMaps(Prepared.Build->GetSemanticProgram(), *Maps);
			Timing.SweepSeconds = FPlatformTime::Seconds() - SweepStartSeconds;
			Prepared.Program->SetPrebuiltMaps(MoveTemp(Maps), Timing.SweepSeconds);
		}

		UE_LOGF(LogVerseCodeModelCompileTiming, Log, "Figure 3 (build): %.4f s, then %.4f s of sweep, route %ls, thread %u (game thread %u).",
			Timing.BuildSeconds, Timing.SweepSeconds, Timing.Route, BuildRun.ThreadId, GGameThreadId);

		BuildRun.EndSeconds = FPlatformTime::Seconds();
		Prepared.Program->SetBuildRun(BuildRun);
		UE_LOGF(LogVerseCodeModel, VeryVerbose, "Local Verse build ends on thread %u after %.3f s.", BuildRun.ThreadId, BuildRun.EndSeconds - BuildRun.StartSeconds);
		return BuildResults;
	}

	/**
	 * For a build that asked for the fallback: the same inputs compiled again on the game thread, over a project Solaris
	 * assembles. The unit of the first try goes with the compile it replaces. Game thread only.
	 */
	static uLang::SBuildResults RunFallbackIfAsked(FPreparedCompile& Prepared, const uLang::SBuildResults& BuildResults)
	{
		if (Prepared.LoadOutcome != FPreparedCompile::ELoadOutcome::Fallback)
		{
			return BuildResults;
		}

		check(IsInGameThread());
		UE_LOGF(LogVerseCodeModel, Log, "%ls: this compile assembles its project and builds on the game thread.", *Prepared.LoadMessage);
		const FVerseCodeModelBuildInputs Inputs = MoveTemp(Prepared.Inputs);
		const double RequestSeconds = Prepared.RequestSeconds;
		Prepared = PrepareCompile(Inputs, RequestSeconds, ELocalProjectRoute::GameThread, FString());
		return Prepared.bNeedsBuild ? RunBuild(Prepared) : uLang::SBuildResults();
	}

	static void PublishBuild(const FPreparedCompile& Prepared, const uLang::SBuildResults& BuildResults)
	{
		if (!Prepared.bNeedsBuild)
		{
			return;
		}

		if (Prepared.LoadOutcome == FPreparedCompile::ELoadOutcome::NotAFile)
		{
			UE_LOGF(LogVerseCodeModel, Log, "%ls", *Prepared.LoadMessage);
			Prepared.Program->SetResult(false, ToDiagnostics(*Prepared.SolDiagnostics));
			return;
		}

		Prepared.SolDiagnostics->Append(Prepared.LoadDiagnostics);
		const bool bSucceeded = !BuildResults.HasFailure() && BuildResults._CompilerResult != uLang::ECompilerResult::Compile_NoOp;

		for (const uLang::TSRef<uLang::SGlitch>& Glitch : Prepared.Build->GetBuildDiagnostics()->GetGlitches())
		{
			Prepared.SolDiagnostics->Add(ToSolDiagnostic(*Glitch));
		}
		Prepared.Program->SetResult(bSucceeded, ToDiagnostics(*Prepared.SolDiagnostics));

		UE_LOGF(LogVerseCodeModel, Verbose, "Local Verse compile %ls in %.3f s: %d package(s), %d snippet(s), %d override(s), %d diagnostic(s), project source %ls, built %ls the game thread.",
			bSucceeded ? TEXT("succeeded") : TEXT("failed"),
			FPlatformTime::Seconds() - Prepared.StartSeconds,
			Prepared.Build->GetSourceProject()->_Packages.Num(),
			Prepared.NumSnippets,
			Prepared.NumOverrides,
			Prepared.SolDiagnostics->Num(),
			Prepared.bHasProjectSource ? TEXT("set") : TEXT("missing"),
			Prepared.Program->GetBuildRun().ThreadId == GGameThreadId ? TEXT("on") : TEXT("off"));
	}

	/**
	 * Closes the timing of a compile whose publication began at PublishStartSeconds and is over. Figure 1 counts what ran on
	 * the game thread: the preparation, the publication and, for a build that ran there, the build and its sweep.
	 */
	static void FinishCompileTiming(FCompiledProgram& Program, double RequestSeconds, double PublishStartSeconds)
	{
		const double EndSeconds = FPlatformTime::Seconds();
		FCompiledProgram::FCompileTiming& Timing = Program.AccessCompileTiming();
		Timing.PublishSeconds = EndSeconds - PublishStartSeconds;
		Timing.TotalSeconds = EndSeconds - RequestSeconds;

		const bool bBuiltOnGameThread = Program.GetBuildRun().ThreadId == GGameThreadId;
		const double GameThreadSeconds = Timing.PrepareSeconds + Timing.PublishSeconds + (bBuiltOnGameThread ? Timing.BuildSeconds + Timing.SweepSeconds : 0.0);
		UE_LOGF(LogVerseCodeModelCompileTiming, Log, "Figure 1 (game thread): %.4f s (prepare %.4f s, publish %.4f s, build %ls), route %ls, thread %u.",
			GameThreadSeconds, Timing.PrepareSeconds, Timing.PublishSeconds, bBuiltOnGameThread ? TEXT("on the game thread") : TEXT("elsewhere"),
			Timing.Route, FPlatformTLS::GetCurrentThreadId());
		UE_LOGF(LogVerseCodeModelCompileTiming, Log, "Figure 4 (total): %.4f s, route %ls, thread %u.",
			Timing.TotalSeconds, Timing.Route, FPlatformTLS::GetCurrentThreadId());
	}
}

struct FLocalCompiler::FInFlightCompile
{
	FInFlightCompile(Private::FPreparedCompile InPrepared, TArray<FCompileCompleted> InCompletions, uint64 InSerial)
		: Prepared(MoveTemp(InPrepared))
		, Completions(MoveTemp(InCompletions))
		, Serial(InSerial)
	{
	}

	Private::FPreparedCompile Prepared;

	TArray<FCompileCompleted> Completions;

	/** Written by the build thread, read by the game thread once that thread is joined. */
	uLang::SBuildResults BuildResults;

	uint64 Serial = 0;

	FThread Thread;
};

FLocalCompiler::FLocalCompiler(FVerseCodeModelBuildInputs InInputs, ELocalProjectRoute InProjectRoute, FString InVerseProjectFilePath)
	: Inputs(MoveTemp(InInputs))
	, ProjectRoute(InProjectRoute)
	, VerseProjectFilePath(MoveTemp(InVerseProjectFilePath))
{
}

FLocalCompiler::~FLocalCompiler()
{
	// The build thread holds a bare pointer to what is in flight.
	if (InFlight.IsValid())
	{
		InFlight->Thread.Join();
	}
}

TSharedPtr<IVerseCodeModelProgram> FLocalCompiler::Compile()
{
	check(IsInGameThread());

	TSharedPtr<FCompiledProgram> CompiledProgram;
	double RequestSeconds = 0.0;
	double PublishStartSeconds = 0.0;
	{
		// A request made from here on, by a completion of the build in flight or by a listener, must not start a build
		// beside this compile: it is queued, and answered by this compile, which reads the inputs after it.
		TGuardValue<bool> CompilingSynchronously(bIsCompilingSynchronously, true);

		// A build in flight read the inputs as they were when it began, so it is seen through before this one reads them.
		if (InFlight.IsValid())
		{
			FinishInFlightCompile();
		}

		RequestSeconds = FPlatformTime::Seconds();
		ProgramReleasingEvent.Broadcast();
		CompileStartedEvent.Broadcast();
		Program.Reset();

		Private::FPreparedCompile Prepared = Private::PrepareCompile(Inputs, RequestSeconds, ProjectRoute, VerseProjectFilePath);
		if (Prepared.bNeedsBuild)
		{
			const uLang::SBuildResults BuildResults = Private::RunFallbackIfAsked(Prepared, Private::RunBuild(Prepared));
			PublishStartSeconds = FPlatformTime::Seconds();
			Private::PublishBuild(Prepared, BuildResults);
		}
		else
		{
			PublishStartSeconds = FPlatformTime::Seconds();
		}
		CompiledProgram = Prepared.Program;
	}

	PublishProgram(CompiledProgram.ToSharedRef(), MoveTemp(QueuedCompletions));
	Private::FinishCompileTiming(*CompiledProgram, RequestSeconds, PublishStartSeconds);
	return CompiledProgram;
}

void FLocalCompiler::CompileAsync(FCompileCompleted OnCompleted)
{
	check(IsInGameThread());

	if (InFlight.IsValid() || bIsCompilingSynchronously)
	{
		// The compile that is running read the inputs before this request, or is about to: the request is answered by
		// a compile of its own once a build in flight is over, or by the synchronous compile that is under way.
		QueuedCompletions.Add(MoveTemp(OnCompleted));
		return;
	}

	TArray<FCompileCompleted> Completions;
	Completions.Add(MoveTemp(OnCompleted));
	StartAsyncCompile(MoveTemp(Completions));
}

void FLocalCompiler::StartAsyncCompile(TArray<FCompileCompleted> Completions)
{
	const double RequestSeconds = FPlatformTime::Seconds();
	ProgramReleasingEvent.Broadcast();
	CompileStartedEvent.Broadcast();
	Program.Reset();

	Private::FPreparedCompile Prepared = Private::PrepareCompile(Inputs, RequestSeconds, ProjectRoute, VerseProjectFilePath);
	if (!Prepared.bNeedsBuild || !Prepared.bCanBuildOffGameThread)
	{
		double PublishStartSeconds = FPlatformTime::Seconds();
		if (Prepared.bNeedsBuild)
		{
			const uLang::SBuildResults BuildResults = Private::RunFallbackIfAsked(Prepared, Private::RunBuild(Prepared));
			PublishStartSeconds = FPlatformTime::Seconds();
			Private::PublishBuild(Prepared, BuildResults);
		}
		const TSharedRef<FCompiledProgram> CompiledProgram = Prepared.Program.ToSharedRef();
		PublishProgram(CompiledProgram, MoveTemp(Completions));
		Private::FinishCompileTiming(*CompiledProgram, RequestSeconds, PublishStartSeconds);
		return;
	}

	const uint64 Serial = ++LastCompileSerial;
	InFlight = MakeUnique<FInFlightCompile>(MoveTemp(Prepared), MoveTemp(Completions), Serial);

	// Bare, as a shared reference would let the build thread be the one to release the build manager. The destructor and
	// FinishInFlightCompile both join the thread before letting go of what it points at.
	FInFlightCompile* const Build = InFlight.Get();
	Build->Thread = FThread(TEXT("VerseCodeModelCompile"),
		[Build, WeakCompiler = AsWeak(), Serial]
		{
			Build->BuildResults = Private::RunBuild(Build->Prepared);

			AsyncTask(ENamedThreads::GameThread,
				[WeakCompiler, Serial]
				{
					if (const TSharedPtr<FLocalCompiler> Compiler = WeakCompiler.Pin())
					{
						Compiler->HandleBuildThreadDone(Serial);
					}
				});
		});
}

void FLocalCompiler::WaitForCompile()
{
	check(IsInGameThread());

	// A completion may ask for another compile, which is waited for in its turn.
	while (InFlight.IsValid())
	{
		FinishInFlightCompileAndStartQueued();
	}
}

void FLocalCompiler::HandleBuildThreadDone(uint64 Serial)
{
	// A Compile or WaitForCompile called meanwhile has already seen this build through.
	if (InFlight.IsValid() && InFlight->Serial == Serial)
	{
		FinishInFlightCompileAndStartQueued();
	}
}

void FLocalCompiler::FinishInFlightCompileAndStartQueued()
{
	FinishInFlightCompile();

	if (!InFlight.IsValid() && !QueuedCompletions.IsEmpty())
	{
		StartAsyncCompile(MoveTemp(QueuedCompletions));
	}
}

void FLocalCompiler::FinishInFlightCompile()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FLocalCompiler::FinishInFlightCompile);
	check(IsInGameThread());

	const double PublishStartSeconds = FPlatformTime::Seconds();
	const TUniquePtr<FInFlightCompile> Finished = MoveTemp(InFlight);
	Finished->Thread.Join();

	Finished->BuildResults = Private::RunFallbackIfAsked(Finished->Prepared, Finished->BuildResults);
	Private::PublishBuild(Finished->Prepared, Finished->BuildResults);
	const TSharedRef<FCompiledProgram> CompiledProgram = Finished->Prepared.Program.ToSharedRef();
	PublishProgram(CompiledProgram, MoveTemp(Finished->Completions));
	Private::FinishCompileTiming(*CompiledProgram, Finished->Prepared.RequestSeconds, PublishStartSeconds);
}

void FLocalCompiler::PublishProgram(TSharedRef<FCompiledProgram> CompiledProgram, TArray<FCompileCompleted> Completions)
{
	Program = CompiledProgram;
	CompileFinishedEvent.Broadcast(CompiledProgram->Succeeded(), /*bCompiledAnything*/ true);

	for (const FCompileCompleted& Completion : Completions)
	{
		Completion(CompiledProgram);
	}
}

TWeakPtr<IVerseCodeModelProgram> FLocalCompiler::GetProgram() const
{
	return Program;
}

bool FLocalCompiler::DeleteSourceFile(const FString& Path)
{
	const FString FullPath = FPaths::ConvertRelativePathToFull(Path);
	const auto IsAtPath = [&Path, &FullPath](const FString& CandidatePath)
	{
		return Private::IsSamePath(CandidatePath, Path) || Private::IsSamePath(FPaths::ConvertRelativePathToFull(CandidatePath), FullPath);
	};

	const int32 SnippetNum = Inputs.Snippets.RemoveAll([&IsAtPath](const FVerseCodeModelSourceSnippet& Candidate) { return IsAtPath(Candidate.Path); });
	const int32 OverrideNum = Inputs.Overrides.RemoveAll([&IsAtPath](const FVerseCodeModelSourceOverride& Candidate) { return IsAtPath(Candidate.Path); });
	UE_CLOGF(SnippetNum + OverrideNum == 0, LogVerseCodeModel, Log, "'%ls' is no file this compiler reads.", *Path);
	return SnippetNum + OverrideNum > 0;
}
bool FLocalCompiler::SaveSourceText(const FString& Path, const FString& Text)
{
	// A snippet is also named by its full path, which is how the model hands out the file of a class declared in one.
	const FString FullPath = FPaths::ConvertRelativePathToFull(Path);
	if (FVerseCodeModelSourceSnippet* Snippet = Inputs.Snippets.FindByPredicate(
		[&Path, &FullPath](const FVerseCodeModelSourceSnippet& Candidate)
		{
			return Private::IsSamePath(Candidate.Path, Path) || Private::IsSamePath(FPaths::ConvertRelativePathToFull(Candidate.Path), FullPath);
		}))
	{
		// An override of the snippet would win over its text at the next compile, so the saved text replaces both.
		Snippet->Text = Text;
		const FString& SnippetPath = Snippet->Path;
		if (Program.IsValid())
		{
			if (Private::FSavableSourceSnippet* Compiled = Private::FindCompiledSnippet(*Program->GetSourceProject(), FULangConversionUtils::FStringToULangStr(SnippetPath)))
			{
				Compiled->ReplaceText(FULangConversionUtils::FStringToULangStr(Text));
			}
		}
		Inputs.Overrides.RemoveAll(
			[&SnippetPath](const FVerseCodeModelSourceOverride& Override)
			{
				return Private::IsSamePath(Override.Path, SnippetPath);
			});
		return true;
	}

	if (FVerseCodeModelSourceOverride* Override = Inputs.Overrides.FindByPredicate(
		[&Path](const FVerseCodeModelSourceOverride& Candidate)
		{
			return Private::IsSamePath(Candidate.Path, Path);
		}))
	{
		Override->Text = Text;
		return true;
	}

	// A new file under the folder of the snippets joins them, in the module its folders spell, as a file written to disk
	// does for Solaris.
	TArray<FString> ModuleSteps;
	if (!Inputs.Snippets.IsEmpty() && Private::GetModuleStepsBelow(Inputs.Snippets[0].Path, Path, ModuleSteps))
	{
		Inputs.Snippets.Add({ Path, Text, MoveTemp(ModuleSteps) });
		return true;
	}

	// Refused rather than kept as an override the next compile could not place, which would fail that whole compile.
	if (!Program.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "Nothing is compiled yet, so '%ls' cannot be checked against the Verse project; it is not saved.", *Path);
		return false;
	}

	if (Private::FindProjectFile(*Program->GetSourceProject(), FULangConversionUtils::FStringToULangStr(Path)).Owner == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is neither a snippet nor a file of the Verse project, and a local compiler cannot add files; it is not saved.", *Path);
		return false;
	}

	Inputs.Overrides.Add({ Path, Text });
	return true;
}

FVerseCodeModelBuildInputs FLocalCompiler::DescribeInputs() const
{
	return Inputs;
}

} // namespace UE::VerseCodeModel
