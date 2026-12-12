// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// VerseTestIncremental: a persistent console host for the Verse compiler front end.

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/AvailableQueries.h"
#include "Compiler/BuildQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/FilterQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/GlitchRecord.h"
#include "Compiler/IdentifierQueries.h"
#include "Compiler/LegacyBuild.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ParseQueries.h"
#include "Compiler/ProjectQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/FileQueries.h"
#include "QueryEngine/QueryArguments.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"
#include "QueryEngine/QueryRegistry.h"
#include "QueryEngine/QuerySessionImpl.h"
#include "QueryFileSystemImpl.h"
#include "TestScript/LegacyVerseTestScriptCmd.h"
#include "TestScript/TestScriptQueries.h"
#include "TestScript/TestScriptResult.h"

#include "AutoRTFM/Defines.h"
#include "Containers/Array.h"
#include "Containers/StringConv.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformOutputDevices.h"
#include "HAL/UnrealMemory.h"
#include "Logging/LogMacros.h"
#include "Misc/CString.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/OutputDeviceStdOut.h"
#include "Misc/Paths.h"
#include "Misc/StringBuilder.h"
#include "Misc/ScopeExit.h"
#include "Modules/Boilerplate/ModuleBoilerplate.h"
#include "Modules/ModuleManager.h"

#include "uLang/Common/Common.h"
#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/Common/Text/UTF8String.h"
#include "uLang/HostServices/CmdLineUtils.h"
#include "uLang/HostServices/CoreHelpers.h" // for DefaultAssertHandler()
#include "Compiler/Legacy/HostServices/FileSystem.h"
#include "Compiler/Legacy/Parser/ParserPass.h"
#include "Compiler/Legacy/SemanticAnalyzer/SemanticAnalyzerPass.h"
#include "Compiler/Legacy/Semantics/Expression.h"
#include "Compiler/Legacy/Semantics/SemanticProgram.h"
#include "Compiler/Legacy/SourceProject/PackageRole.h"
#include "Compiler/Legacy/SourceProject/SourceFileProject.h"
#include "Compiler/Legacy/SourceProject/SourceProject.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"
#include "Compiler/Legacy/Toolchain/CommandLine.h"
#include "Compiler/Legacy/Toolchain/ProgramBuildManager.h"

#include <stdio.h>

DEFINE_LOG_CATEGORY_STATIC(LogVerseTestIncremental, Display, All);

// One `build` command: the result it got, and what the session did to get it. Not part of any query's output.
struct FBuildCommand
{
	FBuildRecord Record;
	FFileSystemCounters FileSystem;
	FQueryCounters Queries;
};

// Reflected for Ness so that it can be held in a typed slot.
struct FReadRecord
{
	bool bRead = false;
	int32 NumBytes = 0;
	FIoHash ContentHash;
	FIoHash ContentIdentity;
};
NESS_REFLECT_STRUCT(, FReadRecord, void, bRead, NumBytes, ContentHash, ContentIdentity);

// What `sema` prints of a type
struct FTypeText
{
	uLang::CUTF8String Text;
};
NESS_REFLECT_STRUCT(, FTypeText, void, Text);

static bool ReadLine(FString& OutLine)
{
	TArray<ANSICHAR> Bytes;
	ANSICHAR Chunk[256];
	while (::fgets(Chunk, static_cast<int>(sizeof(Chunk)), stdin) != nullptr)
	{
		const int32 ChunkLength = FCStringAnsi::Strlen(Chunk);
		Bytes.Append(Chunk, ChunkLength);
		if (ChunkLength > 0 && Chunk[ChunkLength - 1] == '\n')
		{
			break;
		}
	}
	if (Bytes.IsEmpty())
	{
		return false;
	}

	const FUTF8ToTCHAR Converted(Bytes.GetData(), Bytes.Num());
	OutLine = FString(FStringView(Converted.Get(), Converted.Length()));
	OutLine.TrimEndInline();
	return true;
}

static FString ToFString(const uLang::CUTF8StringView& Text)
{
	const FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Text.Data()), Text.ByteLen());
	return FString(FStringView(Converted.Get(), Converted.Length()));
}

static uLang::CUTF8String ToUtf8String(const FString& Text)
{
	const FTCHARToUTF8 Converted(*Text);
	return uLang::CUTF8String(uLang::CUTF8StringView(reinterpret_cast<const char*>(Converted.Get()), static_cast<size_t>(Converted.Length())));
}

class FSession
{
public:
	explicit FSession(VerseLegacy::EVerseDialect Dialect)
		: FileSystem(uLang::TSRef<FQueryFileSystem>::New(uLang::TSRef<VerseLegacy::CFileSystem>::New()))
		, QuerySession(*FileSystem)
		, BuildHost{FileSystem, MakeBuildManager(), nullptr, Dialect}
	{
		check(GCurrentBuildHost == nullptr);
		GCurrentBuildHost = &BuildHost;
		FindSearchDirectories();
	}

	bool Execute(const FString& CommandText)
	{
		const FString Line = CommandText.TrimStartAndEnd();
		if (Line.IsEmpty())
		{
			return true;
		}

		int32 CommandLength = 0;
		while (CommandLength < Line.Len() && !FChar::IsWhitespace(Line[CommandLength]))
		{
			++CommandLength;
		}
		const FString Command = Line.Left(CommandLength);
		const FString Arguments = Line.Mid(CommandLength).TrimStartAndEnd();

		if (Command == TEXT("exit") || Command == TEXT("quit"))
		{
			return false;
		}
		else if (Command == TEXT("help") || Command == TEXT("?"))
		{
			PrintHelp();
		}
		else if (Command == TEXT("open"))
		{
			Open(Arguments.TrimQuotes());
		}
		else if (Command == TEXT("build"))
		{
			int32 Count = 1;
			if (!Arguments.IsEmpty())
			{
				Count = FCString::Atoi(*Arguments);
				if (Count < 1)
				{
					UE_LOGF(LogVerseTestIncremental, Display, "Usage: build [count], where count is 1 or more.");
					return true;
				}
			}
			for (int32 Iteration = 0; Iteration < Count; ++Iteration)
			{
				Build();
			}
		}
		else if (Command == TEXT("desugar"))
		{
			Desugar();
		}
		else if (Command == TEXT("sema"))
		{
			Sema(Arguments.TrimQuotes());
		}
		else if (Command == TEXT("semacompare"))
		{
			SemaCompare(Arguments.TrimQuotes());
		}
		else if (Command == TEXT("legacybuild"))
		{
			BuildLegacy();
		}
		else if (Command == TEXT("legacyast"))
		{
			PrintLegacyAst(Arguments.TrimQuotes());
		}
		else if (Command == TEXT("read"))
		{
			Read(Arguments.TrimQuotes());
		}
		else if (Command == TEXT("overlay"))
		{
			Overlay(Arguments.TrimQuotes());
		}
		else if (Command == TEXT("test"))
		{
			if (Arguments == TEXT("-parse") || Arguments.StartsWith(TEXT("-parse ")))
			{
				Test(Arguments.Mid(6).TrimStartAndEnd().TrimQuotes(), /*bParseOnly =*/true);
			}
			else
			{
				Test(Arguments.TrimQuotes(), /*bParseOnly =*/false);
			}
		}
		else if (Command == TEXT("testcompare"))
		{
			FString ResultsPath;
			bool bSema = false;
			bool bIdentifiers = false;
			FString Path = Arguments;
			while (Path.StartsWith(TEXT("-sema")) || Path.StartsWith(TEXT("-idents")) || Path.StartsWith(TEXT("-results=")))
			{
				int32 OptionEnd = 0;
				while (OptionEnd < Path.Len() && !FChar::IsWhitespace(Path[OptionEnd]))
				{
					++OptionEnd;
				}
				if (Path.StartsWith(TEXT("-results=")))
				{
					ResultsPath = Path.Mid(9, OptionEnd - 9);
				}
				else if (Path.StartsWith(TEXT("-idents")))
				{
					bIdentifiers = true;
				}
				else
				{
					bSema = true;
				}
				Path = Path.Mid(OptionEnd).TrimStartAndEnd();
			}
			TestCompare(Path.TrimQuotes(), ResultsPath, bSema || bIdentifiers, bIdentifiers);
		}
		else if (Command == TEXT("files"))
		{
			PrintFiles();
		}
		else if (Command == TEXT("stats"))
		{
			PrintStats();
		}
		else if (Command == TEXT("queries"))
		{
			PrintQueriesByName();
		}
		else
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Unknown command `%ls`. Type `help` for the list of commands.", *Command);
		}
		return true;
	}

	bool Open(const FString& PathArgument)
	{
		FString Path = PathArgument;
		while (Path.EndsWith(TEXT("/")) || Path.EndsWith(TEXT("\\")))
		{
			Path.LeftChopInline(1);
		}

		if (Path.IsEmpty())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Usage: open <project>");
			PrintOpenHelp();
			return false;
		}

		// VerseLegacy::CSourceFileProject assumes an absolute path.
		TArray<FString> Candidates;
		const auto AddCandidatesFor = [&Candidates](const FString& FullPath)
		{
			if (FullPath.EndsWith(ProjectFileExtension))
			{
				Candidates.AddUnique(FullPath);
			}
			else
			{
				Candidates.AddUnique(FullPath + ProjectFileExtension);
				Candidates.AddUnique(FullPath / FPaths::GetCleanFilename(FullPath) + ProjectFileExtension);
			}
		};

		for (const FString& FullPath : GetSearchPaths(Path))
		{
			AddCandidatesFor(FullPath);
		}

		for (const FString& Candidate : Candidates)
		{
			if (FPaths::FileExists(Candidate))
			{
				ProjectFilePath = uLang::FilePathUtils::NormalizePath(ToUtf8String(Candidate));
				BuildHost.LastProject.Reset();
				LegacyBuild.Reset();
				FileSystem->ClearOverlay();
				UE_LOGF(LogVerseTestIncremental, Display, "Opened %s", ProjectFilePath.AsCString());
				return true;
			}
		}

		UE_LOGF(LogVerseTestIncremental, Display, "Could not find a project for `%ls`. Looked for:", *Path);
		for (const FString& Candidate : Candidates)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "  %ls", *Candidate);
		}
		PrintOpenHelp();
		return false;
	}

	void PrintOpenHelp() const
	{
		const auto DirectoryOrNotFound = [](const FString& Directory) -> const TCHAR*
		{
			return Directory.IsEmpty() ? TEXT("(not found)") : *Directory;
		};
		UE_LOGF(LogVerseTestIncremental, Display, "A relative path is looked for in, in order:");
		UE_LOGF(LogVerseTestIncremental, Display, "  1. Test projects:    %ls", DirectoryOrNotFound(TestProjectsDirectory));
		UE_LOGF(LogVerseTestIncremental, Display, "  2. Workspace root:   %ls", DirectoryOrNotFound(RootDirectory));
		UE_LOGF(LogVerseTestIncremental, Display, "  3. Launch directory: %ls", DirectoryOrNotFound(LaunchDirectory));

		if (TestProjectsDirectory.IsEmpty())
		{
			return;
		}
		UE_LOGF(LogVerseTestIncremental, Display, "Test projects:");
		IFileManager::Get().IterateDirectory(*TestProjectsDirectory, [](const TCHAR* FilenameOrDirectory, bool bIsDirectory)
		{
			if (bIsDirectory)
			{
				const FString Name = FPaths::GetCleanFilename(FilenameOrDirectory);
				if (FPaths::FileExists(FString(FilenameOrDirectory) / Name + ProjectFileExtension))
				{
					UE_LOGF(LogVerseTestIncremental, Display, "  %ls", *Name);
				}
			}
			return true; // continue iteration
		});
	}

	bool HasProject() const { return ProjectFilePath.IsFilled(); }

	bool HasFailure() const
	{
		if (bDesugarFailed || bTestFailed || bLegacyBuildFailed)
		{
			return true;
		}
		for (const FBuildCommand& Build : Builds)
		{
			if (!Build.Record.bSucceeded)
			{
				return true;
			}
		}
		return false;
	}

private:
	static constexpr const TCHAR* ProjectFileExtension = TEXT(".vproject");

	void FindSearchDirectories()
	{
		const FString CachedLaunchDirectory = FPaths::LaunchDir();
		LaunchDirectory = CachedLaunchDirectory.IsEmpty() ? FString() : FPaths::ConvertRelativePathToFull(CachedLaunchDirectory); // also normalizes the slashes
		RootDirectory = FPaths::ConvertRelativePathToFull(FPaths::RootDir());

		const FString Candidate = FPaths::ConvertRelativePathToFull(FPaths::EngineDir()) / TEXT("Source/Programs/VerseTestIncremental/TestProjects");
		if (FPaths::DirectoryExists(Candidate))
		{
			TestProjectsDirectory = Candidate;
		}
	}

	static uLang::TSRef<VerseLegacy::CProgramBuildManager> MakeBuildManager()
	{
		// Front end only: a parser and a semantic analyzer, and no assembler.
		const VerseLegacy::SBuildManagerParams Params = {
			._ToolchainOverrides{
				.Parser = uLang::TSPtr<VerseLegacy::IParserPass>(uLang::TSPtr<VerseLegacy::CParserPass>::New()),
				.SemanticAnalyzer = uLang::TSPtr<VerseLegacy::ISemanticAnalyzerPass>(uLang::TSPtr<VerseLegacy::CSemanticAnalyzerPass>::New())}};
		return uLang::TSRef<VerseLegacy::CProgramBuildManager>::New(Params);
	}

	// Starts a build. Hashes every file and directory an earlier build asked the hash of,
	// so that only the hash queries of those that changed run again.
	void BeginQuerySession()
	{
		TArray<FIoHash> Changed;
		for (const FExternalQuery& Query : QuerySession.GetExternalQueries())
		{
			// Looked up here: no query is registered before the first BeginSession, and then there is none to check
			const FIoHash FileHashQueryIdentity = QuerySession.FindQueryRegistration(&FileHashQuery).BaseIdentity;
			const FIoHash DirectoryHashQueryIdentity = QuerySession.FindQueryRegistration(&DirectoryHashQuery).BaseIdentity;

			FIoHash NewHash;
			if (Query.BaseIdentity == FileHashQueryIdentity)
			{
				TQueryArguments<uLang::CUTF8String> Arguments;
				const bool bLoaded = LoadNessBlob(Query.Arguments, Arguments);
				check(bLoaded);
				NewHash = HashFile(QuerySession.GetFileSystem(), Arguments.Values.Get<0>());
			}
			else if (Query.BaseIdentity == DirectoryHashQueryIdentity)
			{
				TQueryArguments<uLang::CUTF8String, bool> Arguments;
				const bool bLoaded = LoadNessBlob(Query.Arguments, Arguments);
				check(bLoaded);
				NewHash = HashDirectory(QuerySession.GetFileSystem(), Arguments.Values.Get<0>(), Arguments.Values.Get<1>());
			}
			else
			{
				// Not one this host can check, so it runs again.
				Changed.Add(Query.Identity);
				continue;
			}

			TQueryHandle<FIoHash> Output;
			Output.Identity = Query.OutputIdentity;
			if (NewHash != *Output.Get())
			{
				Changed.Add(Query.Identity);
			}
		}

		QuerySession.BeginSession(Changed);
	}

	void Build()
	{
		if (ProjectFilePath.IsEmpty())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "No project is open. Use `open <project>` first.");
			return;
		}

		UE_LOGF(LogVerseTestIncremental, Display, "Build %d", Builds.Num() + 1);

		const FQueryCounters QueriesBefore = StartCountingQueries();
		const FFileSystemCounters FileSystemBefore = FileSystem->GetCounters();
		BeginQuerySession();
		const TQueryHandle<FBuildRecord> Handle = QuerySession.RequestQuery(&BuildQuery, ProjectFilePath);
		QuerySession.Execute(Handle);

		FBuildCommand Build;
		Build.Record = *Handle.Get();
		Build.FileSystem = FileSystem->GetCounters() - FileSystemBefore;
		Build.Queries = QuerySession.GetQueryCounters() - QueriesBefore;
		Builds.Add(Build);

		PrintBuild(Build.Record);
		PrintFileSystemCounters(Build.FileSystem);
		PrintQueryCounters(Build.Queries);
		UE_LOGF(LogVerseTestIncremental, Display, "  Content hash %ls", *LexToString(Handle.GetContentHash()));
		UE_LOGF(LogVerseTestIncremental, Display, "  Handle identity %ls", *LexToString(Handle.Identity));
	}

	void Desugar()
	{
		if (ProjectFilePath.IsEmpty())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "No project is open. Use `open <project>` first.");
			return;
		}

		const FQueryCounters QueriesBefore = StartCountingQueries();
		const FFileSystemCounters FileSystemBefore = FileSystem->GetCounters();
		BeginQuerySession();
		const TQueryHandle<FBuildRecord> Handle = QuerySession.RequestQuery(&FSession::DesugarReportQuery, ProjectFilePath);
		QuerySession.Execute(Handle);

		const FBuildRecord& Record = *Handle.Get();
		bDesugarFailed |= !Record.bSucceeded;

		PrintBuild(Record);
		PrintFileSystemCounters(FileSystem->GetCounters() - FileSystemBefore);
		PrintQueryCounters(QuerySession.GetQueryCounters() - QueriesBefore);
		UE_LOGF(LogVerseTestIncremental, Display, "  Content hash %ls", *LexToString(Handle.GetContentHash()));
		UE_LOGF(LogVerseTestIncremental, Display, "  Handle identity %ls", *LexToString(Handle.Identity));

		// The same request the report query made, so nothing runs. After the counters, which it would add to.
		const TQueryHandle<FDesugaredProject> ProjectHandle = QuerySession.RequestQuery(&DesugarProjectQuery, ProjectFilePath);
		QuerySession.Execute(ProjectHandle);
		PrintDesugaredProject(*ProjectHandle.Get(), MakeBuildSettings().UploadedAtFNVersion);
	}

	// Semantic analysis through the queries, of one package: what each snippet declares, the type of each data definition
	// and what its names resolve to, and the members of each module.
	void Sema(const FString& PackageName)
	{
		if (ProjectFilePath.IsEmpty())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "No project is open. Use `open <project>` first.");
			return;
		}

		SemaFacts.Reset();
		SemaIdentifiers.Reset();
		TypedDataDefinitions.Reset();
		SemaModulePaths.Reset();
		SemaPartsPaths.Reset();

		const FQueryCounters QueriesBefore = StartCountingQueries();
		const FFileSystemCounters FileSystemBefore = FileSystem->GetCounters();
		BeginQuerySession();
		const TQueryHandle<FDesugaredProject> ProjectHandle = QuerySession.RequestQuery(&DesugarProjectQuery, ProjectFilePath);

		TArray<TQueryHandle<FDesugaredPackage>> Packages;
		for (const TQueryHandle<FCompilationUnit>& Unit : ProjectHandle.Get()->CompilationUnits)
		{
			for (const FCompilationUnitPackage& UnitPackage : Unit.Get()->Packages)
			{
				Packages.Add(UnitPackage.Package);
			}
		}

		const uLang::CUTF8String Name = ToUtf8String(PackageName);
		const TQueryHandle<FDesugaredPackage>* Package = Packages.FindByPredicate([&Name](const TQueryHandle<FDesugaredPackage>& Candidate) { return Name == GetPackageName(Candidate); });
		if (Package == nullptr)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Usage: sema <package>, where package is one of:");
			for (const TQueryHandle<FDesugaredPackage>& Candidate : Packages)
			{
				UE_LOGF(LogVerseTestIncremental, Display, "  %s", GetPackageName(Candidate));
			}
			return;
		}

		PrintModuleDeclarations(ProjectHandle, *Package, Package->Get()->Settings.Get()->Settings._VersePath, Package->Get()->RootModule);
		PrintBuiltInModules(ProjectHandle, *Package);
		PrintFileSystemCounters(FileSystem->GetCounters() - FileSystemBefore);
		PrintQueryCounters(QuerySession.GetQueryCounters() - QueriesBefore);
	}

	// The attributes of a built-in definition, in order, as the Legacy side of `semacompare` has them: "intrinsic, @available{4200}"
	static uLang::CUTF8String ListBuiltInAttributes(const TArray<FBuiltInAttribute>& Attributes)
	{
		uLang::CUTF8StringBuilder Text;
		for (const FBuiltInAttribute& Attribute : Attributes)
		{
			Text.Append(Text.IsFilled() ? ", " : "");
			Text.Append(Attribute.Type == VerseInc::SAttribute::EType::Attribute ? "@" : "");
			if (Attribute.Arguments.Num() == 0)
			{
				Text.Append(Attribute.Class.Get()->Name);
			}
			else
			{
				// The one archetype a built-in definition has is of `available`
				Text.AppendFormat("%s{%lld}", Attribute.Class.Get()->Name.AsCString(), static_cast<long long>(Attribute.Arguments[0].Value));
			}
		}
		return Text.MoveToString();
	}

	// The two facts of one built-in function, as the Legacy side of `semacompare` has them (ListBuiltInFacts)
	static void ListBuiltInFunctionFacts(const FBuiltInDefinition& Function, TArray<uLang::CUTF8String>& OutFacts)
	{
		const FFunctionType& FunctionType = *Function.Signature.FunctionType.Get();

		uLang::CUTF8StringBuilder Text;
		Text.Append("signature ");
		Text.Append(TypeText(Function.Signature.FunctionType));

		// AsCode leaves out the names of the parameters, the negative type of a reference and the type of a type variable
		const auto AsCodeWithReference = [](const TQueryHandle<FType>& Type)
		{
			const FReferenceType* Reference = GetNormalType(Type).Get()->As<FReferenceType>();
			return Reference == nullptr ? TypeText(Type)
				: uLang::CUTF8String("ref(%s, %s)", TypeText(Reference->NegativeValueType).AsCString(), TypeText(Reference->PositiveValueType).AsCString());
		};
		const char* Separator = "  params ";
		for (const TQueryHandle<FBuiltInDefinition>& ParamHandle : Function.Signature.Params)
		{
			const FBuiltInDefinition& Param = *ParamHandle.Get();
			Text.AppendFormat("%s%s:%s", Separator, Param.Name.AsCString(), AsCodeWithReference(Param.Type).AsCString());
			Separator = ", ";
		}
		if (GetNormalType(FunctionType.ReturnType).Get()->IsA<FReferenceType>())
		{
			Text.AppendFormat("  returns %s", AsCodeWithReference(FunctionType.ReturnType).AsCString());
		}
		Separator = "  where ";
		for (const TQueryHandle<FTypeVariableType>& VariableHandle : FunctionType.TypeVariables)
		{
			const FTypeVariableType& Variable = *VariableHandle.Get();
			Text.AppendFormat("%s%s:%s", Separator, Variable.Name.AsCString(), TypeText(Variable.PositiveType).AsCString());
			if (Variable.NegativeType != Variable.PositiveType)
			{
				Text.AppendFormat(" negative %s", TypeText(Variable.NegativeType).AsCString());
			}
			Separator = ", ";
		}
		Text.Append(FunctionType.bImplicitlySpecialized ? "  implicitly specialized" : "");

		Text.AppendFormat("  access %s", ToString(Function.DefinitionAccess));
		if (Function.Attributes.Num() > 0)
		{
			Text.AppendFormat("  attributes %s", ListBuiltInAttributes(Function.Attributes).AsCString());
		}
		if (Function.ExtensionFieldAccessorKind == EExtensionFieldAccessorKind::ExtensionMethod)
		{
			Text.Append("  extension method");
		}
		else if (Function.ExtensionFieldAccessorKind == EExtensionFieldAccessorKind::ExtensionDataMember)
		{
			Text.Append("  extension data member");
		}
		OutFacts.Add(Text.MoveToString());

		uLang::CUTF8StringBuilder Structure;
		Structure.Append("signature structure ");
		Structure.Append(DumpType(Function.Signature.FunctionType));
		for (const TQueryHandle<FBuiltInDefinition>& ParamHandle : Function.Signature.Params)
		{
			const FBuiltInDefinition& Param = *ParamHandle.Get();
			Structure.AppendFormat("  param %s:", Param.Name.AsCString());
			Structure.Append(DumpType(Param.Type));
		}
		OutFacts.Add(Structure.MoveToString());
	}

	// The scope of a snippet of the package's part of the module at Path
	TQueryHandle<FScope> RequestSnippetScope(const TQueryHandle<FDesugaredProject>& ProjectHandle, const TQueryHandle<FDesugaredPackage>& PackageHandle, const uLang::CUTF8String& Path, const TQueryHandle<FDesugaredSnippet>& SnippetHandle)
	{
		return QuerySession.RequestQuery(&ScopeQuery, MakeSnippetScopeKey(ProjectHandle, PackageHandle, Path, SnippetHandle));
	}

	// The lines of a built-in definition under its name, and the facts `semacompare` has the Legacy compiler's side of
	void PrintBuiltInMember(const FModuleMember& Member)
	{
		const FBuiltInDefinition& BuiltIn = *Member.BuiltIn.Get();
		// As the Legacy side of `semacompare` has it: "function x3"
		const uLang::CUTF8String KindAndCount = BuiltIn.NumDefinitions > 1 ? uLang::CUTF8String("%s x%d", ToString(BuiltIn.Kind), BuiltIn.NumDefinitions) : uLang::CUTF8String(ToString(BuiltIn.Kind));
		UE_LOGF(LogVerseTestIncremental, Display, "      %ls  member %s  built-in %s", *LexToString(Member.BuiltIn.GetContentHash()).Left(8), GetQualifiedName(BuiltIn).AsCString(), KindAndCount.AsCString());
		if (!BuiltIn.AliasType.IsNullOrEmpty())
		{
			const TQueryHandle<FType> TypeHandle = BuiltIn.AliasType;
			UE_LOGF(LogVerseTestIncremental, Display, "        %ls  type %s", *LexToString(TypeHandle.GetContentHash()).Left(8), TypeText(TypeHandle).AsCString());
		}

		// The facts `semacompare` has the Legacy compiler's side of
		FSemaFact Place;
		Place.Path = BuiltIn.ModulePath;
		const uLang::CUTF8String QualifiedName = GetQualifiedName(BuiltIn);
		AddSemaFact(Place, uLang::CUTF8String("built-in %s  %s", QualifiedName.AsCString(), KindAndCount.AsCString()));
		if (!BuiltIn.AliasType.IsNullOrEmpty())
		{
			AddSemaFact(Place, uLang::CUTF8String("built-in %s  type %s", QualifiedName.AsCString(), TypeText(BuiltIn.AliasType).AsCString()));
			AddSemaFact(Place, uLang::CUTF8String("built-in %s  type structure %s", QualifiedName.AsCString(), DumpType(BuiltIn.AliasType).AsCString()));
		}

		// What else the entry has, each line as the Legacy side writes it
		TArray<uLang::CUTF8String> Details;
		if (BuiltIn.Kind != EDefinitionKind::Function)
		{
			Details.Add(uLang::CUTF8String("access %s", ToString(BuiltIn.DefinitionAccess)));
		}
		if (BuiltIn.Attributes.Num() > 0)
		{
			Details.Add(uLang::CUTF8String("attributes %s", ListBuiltInAttributes(BuiltIn.Attributes).AsCString()));
		}
		if (!BuiltIn.Type.IsNullOrEmpty())
		{
			Details.Add(uLang::CUTF8String("type %s", TypeText(BuiltIn.Type).AsCString()));
			Details.Add(uLang::CUTF8String("type structure %s  negative %s", DumpType(BuiltIn.Type).AsCString(), DumpType(BuiltIn.NegativeType).AsCString()));
		}
		if (!BuiltIn.Super.IsNullOrEmpty())
		{
			Details.Add(uLang::CUTF8String("super %s", BuiltIn.Super.Get()->Name.AsCString()));
		}
		for (const TQueryHandle<FBuiltInDefinition>& DataMemberHandle : BuiltIn.Members)
		{
			const FBuiltInDefinition& DataMember = *DataMemberHandle.Get();
			Details.Add(uLang::CUTF8String("member %s:%s%s", DataMember.Name.AsCString(), TypeText(DataMember.Type).AsCString(), DataMember.bHasDefault ? "  has default" : ""));
			Details.Add(uLang::CUTF8String("member %s  type structure %s  negative %s", DataMember.Name.AsCString(), DumpType(DataMember.Type).AsCString(), DumpType(DataMember.NegativeType).AsCString()));
		}
		for (const TQueryHandle<FBuiltInDefinition>& FunctionHandle : BuiltIn.Functions)
		{
			ListBuiltInFunctionFacts(*FunctionHandle.Get(), Details);
		}
		for (const uLang::CUTF8String& Detail : Details)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "        %s", Detail.AsCString());
			AddSemaFact(Place, uLang::CUTF8String("built-in %s  %s", QualifiedName.AsCString(), Detail.AsCString()));
		}
	}

	// The parts of a module, once for each module, in their order: the package of each, and of the part of a `module{..}`
	// definition where the macro is. As the Legacy side of `semacompare` has it (ListModulePartsFacts).
	void PrintModuleParts(const TQueryHandle<FModuleParts>& PartsHandle, const char* Indent)
	{
		const FModuleParts& Parts = *PartsHandle.Get();
		if (SemaPartsPaths.Contains(Parts.Path))
		{
			return;
		}
		SemaPartsPaths.Add(Parts.Path);

		uLang::CUTF8StringBuilder Text;
		Text.Append("module parts: ");
		for (const FModulePart& Part : Parts.Parts)
		{
			if (&Part != &Parts.Parts[0])
			{
				Text.Append(", ");
			}

			// The built-in part is of the Legacy compiler's own package
			Text.Append(Part.Package.Identity.IsZero() ? "$BuiltIn" : GetPackageName(Part.Package));
			if (!Part.Definition.Identity.IsZero())
			{
				const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*Part.Definition.Get()->Node.Get());
				if (const VerseLegacy::Verse::Vst::Node* VstNode = Definition.Value()->GetMappedVstNode().Get())
				{
					Text.AppendFormat(" module{}@%s:%d:%d", GetSnippetFileName(VstNode->GetSnippetPath()).AsCString(), VstNode->Whence().BeginRow() + 1, VstNode->Whence().BeginColumn() + 1);
				}
			}
		}

		FSemaFact Place;
		Place.Path = Parts.Path;
		UE_LOGF(LogVerseTestIncremental, Display, "%s%ls  %s", Indent, *LexToString(PartsHandle.GetContentHash()).Left(8), Text.AsCString());
		AddSemaFact(Place, Text.MoveToString());

		// Who can access the module, through the definition a lookup gives of it. Copied: a request can run queries.
		const TQueryHandle<FDesugaredProject> ProjectHandle = Parts.Project;
		const uLang::CUTF8String Path = Parts.Path;
		const TQueryHandle<FDefinitionAccessLevel> AccessHandle = QuerySession.RequestQuery(&DefinitionAccessLevelQuery, ProjectHandle, QuerySession.RequestQuery(&ModuleDefinitionQuery, ProjectHandle, Path));
		const uLang::CUTF8String AccessText = uLang::CUTF8String("module %s", GetAccessLevelText(*AccessHandle.Get()).AsCString());
		UE_LOGF(LogVerseTestIncremental, Display, "%s%ls  %s", Indent, *LexToString(AccessHandle.GetContentHash()).Left(8), AccessText.AsCString());
		AddSemaFact(Place, AccessText);
	}

	// The package's snippets of the module at Path, then the members of the whole module, then the same for its submodules
	void PrintModuleDeclarations(const TQueryHandle<FDesugaredProject>& ProjectHandle, const TQueryHandle<FDesugaredPackage>& PackageHandle, const uLang::CUTF8String& Path, const TQueryHandle<FDesugaredModule>& ModuleHandle)
	{
		// Each name through its own query, as a lookup reads it. The names are copied: a request can run queries.
		TArray<uLang::CUTF8String> Names;
		const TQueryHandle<FModuleParts> PartsHandle = QuerySession.RequestQuery(&ModulePartsQuery, ProjectHandle, Path);
		const bool bHasPart = PartsHandle.Get()->Parts.ContainsByPredicate([&PackageHandle, &ModuleHandle](const FModulePart& Part) { return Part.Package == PackageHandle && Part.Module == ModuleHandle; });
		if (!bHasPart && !HasCompatConstraintRoot(*PackageHandle.Get()))
		{
			// A directory that is an error (AnalyzeFileModule): nothing in it is analyzed
			UE_LOGF(LogVerseTestIncremental, Display, "  module %s: the directory of package %s gives it no part", Path.AsCString(), GetPackageName(PackageHandle));
			return;
		}
		if (HasCompatConstraintRoot(*PackageHandle.Get()))
		{
			// Not the program's module at the path, whose names are not this one's
			UE_LOGF(LogVerseTestIncremental, Display, "  module %s under a compat constraint root: not handled", Path.AsCString());
		}
		else
		{
			const TQueryHandle<FModuleMembers> MembersHandle = QuerySession.RequestQuery(&ModuleMembersQuery, PartsHandle);
			UE_LOGF(LogVerseTestIncremental, Display, "  %ls  module %s, %d parts", *LexToString(MembersHandle.GetContentHash()).Left(8), Path.AsCString(), PartsHandle.Get()->Parts.Num());
			PrintModuleParts(PartsHandle, "    ");
			for (const FModuleMember& Member : MembersHandle.Get()->Members)
			{
				Names.Add(Member.Name);
			}
			SemaModulePaths.Add(Path);
		}

		const FDesugaredModule* Module = ModuleHandle.Get();
		for (const TQueryHandle<FDesugaredSnippet>& SnippetHandle : Module->Snippets)
		{
			PrintSnippetDeclarations(ProjectHandle, SnippetHandle, RequestSnippetScope(ProjectHandle, PackageHandle, Path, SnippetHandle));
		}

		for (const uLang::CUTF8String& Name : Names)
		{
			const TQueryHandle<FModuleMember> MemberHandle = QuerySession.RequestQuery(&ModuleMemberQuery, PartsHandle, Name);
			const FModuleMember& Member = *MemberHandle.Get();
			UE_LOGF(LogVerseTestIncremental, Display, "    %ls  name %s", *LexToString(MemberHandle.GetContentHash()).Left(8), Member.Name.AsCString());

			for (const TQueryHandle<FDefinition>& DeclarationHandle : Member.Declarations)
			{
				const FDefinition& Declaration = *DeclarationHandle.Get();
				UE_LOGF(LogVerseTestIncremental, Display, "      member %s  %s", GetQualifiedName(Declaration).AsCString(), ToString(Declaration.Kind));
			}
			if (Member.bSubmodule)
			{
				UE_LOGF(LogVerseTestIncremental, Display, "      member (%s:)%s  submodule", Path.AsCString(), Member.Name.AsCString());
			}
			if (!Member.BuiltIn.IsNullOrEmpty())
			{
				PrintBuiltInMember(Member);
			}
		}

		for (const TQueryHandle<FDesugaredModule>& Submodule : Module->Submodules)
		{
			PrintModuleDeclarations(ProjectHandle, PackageHandle, uLang::CUTF8String("%s/%s", Path.AsCString(), Submodule.Get()->Name.AsCString()), Submodule);
		}
	}

	// The built-in definitions of each module the package has a part of and no directory of: the part of a `module{..}`
	// definition. With those under a directory's names, they are of every module the package has a part of, as the Legacy
	// side lists them (ListBuiltInFacts).
	void PrintBuiltInModules(const TQueryHandle<FDesugaredProject>& ProjectHandle, const TQueryHandle<FDesugaredPackage>& PackageHandle)
	{
		const FBuiltInModule BuiltInModule = MakeBuiltInModule();
		for (const uLang::CUTF8String& Path : {BuiltInModule.Path, BuiltInModule.NativePath})
		{
			const TQueryHandle<FModuleParts> PartsHandle = QuerySession.RequestQuery(&ModulePartsQuery, ProjectHandle, Path);
			const bool bHasPart = PartsHandle.Get()->Parts.ContainsByPredicate([&PackageHandle](const FModulePart& Part) { return Part.Package == PackageHandle; });
			if (!bHasPart || SemaModulePaths.Contains(Path))
			{
				continue;
			}

			// The names are copied: a request can run queries
			TArray<uLang::CUTF8String> Names;
			const TQueryHandle<FModuleMembers> MembersHandle = QuerySession.RequestQuery(&ModuleMembersQuery, PartsHandle);
			UE_LOGF(LogVerseTestIncremental, Display, "  %ls  module %s, %d parts: its built-in definitions", *LexToString(MembersHandle.GetContentHash()).Left(8), Path.AsCString(), PartsHandle.Get()->Parts.Num());
			for (const FModuleMember& Member : MembersHandle.Get()->Members)
			{
				if (!Member.BuiltIn.IsNullOrEmpty())
				{
					Names.Add(Member.Name);
				}
			}
			for (const uLang::CUTF8String& Name : Names)
			{
				const TQueryHandle<FModuleMember> MemberHandle = QuerySession.RequestQuery(&ModuleMemberQuery, PartsHandle, Name);
				UE_LOGF(LogVerseTestIncremental, Display, "    %ls  name %s", *LexToString(MemberHandle.GetContentHash()).Left(8), Name.AsCString());
				PrintBuiltInMember(*MemberHandle.Get());
			}
		}
	}

	// The plain identifiers of a data definition that analysis looks up from its scope: its attributes and its type
	static void GetLookedUpNames(const VerseInc::CExpressionBase& Member, TArray<uLang::CUTF8String>& OutNames)
	{
		const auto AddIdentifier = [&OutNames](const VerseInc::CExpressionBase* Expression)
		{
			if (Expression != nullptr && Expression->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Expression);
				if (!Identifier.Context() && !Identifier.Qualifier())
				{
					OutNames.AddUnique(uLang::CUTF8String(Identifier._Symbol.GetText()));
				}
			}
		};
		const auto AddAttributes = [&AddIdentifier](const VerseInc::CExpressionBase* Expression)
		{
			if (Expression != nullptr)
			{
				for (const VerseInc::SAttribute& Attribute : Expression->_Attributes)
				{
					AddIdentifier(Attribute._Expression.Get());
				}
			}
		};

		if (Member.GetNodeType() != VerseInc::EAstNodeType::Definition)
		{
			return;
		}
		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Member);

		AddAttributes(&Definition);
		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		AddAttributes(Element);
		if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var)
		{
			AddAttributes(static_cast<const VerseInc::CExprVar&>(*Element).Operand().Get());
		}
		AddIdentifier(Definition.ValueDomain().Get());
	}

	// A data definition `sema` printed the type of
	struct FTypedDataDefinition
	{
		FSemaFact Place;
		uLang::CUTF8String QualifiedName;
		TQueryHandle<FType> PositiveType;
		TQueryHandle<FType> NegativeType;
	};
	TArray<FTypedDataDefinition> TypedDataDefinitions;

	// For each typed data definition, the first one in fact order whose type has the same handle
	void AddTypeIdentityFacts()
	{
		TypedDataDefinitions.StableSort([](const FTypedDataDefinition& A, const FTypedDataDefinition& B)
		{
			if (A.Place.Path != B.Place.Path)
			{
				return A.Place.Path < B.Place.Path;
			}
			if (A.Place.Row != B.Place.Row)
			{
				return A.Place.Row < B.Place.Row;
			}
			return A.Place.Column < B.Place.Column;
		});

		for (const FTypedDataDefinition& Typed : TypedDataDefinitions)
		{
			const FTypedDataDefinition* FirstPositive = TypedDataDefinitions.FindByPredicate([&Typed](const FTypedDataDefinition& Other) { return Other.PositiveType == Typed.PositiveType; });
			const FTypedDataDefinition* FirstNegative = TypedDataDefinitions.FindByPredicate([&Typed](const FTypedDataDefinition& Other) { return Other.NegativeType == Typed.NegativeType; });
			AddSemaFact(Typed.Place, uLang::CUTF8String("type identity %s  negative %s", FirstPositive->QualifiedName.AsCString(), FirstNegative->QualifiedName.AsCString()));
		}
	}

	void AddSemaFact(const FSemaFact& Place, const uLang::CUTF8String& Text)
	{
		FSemaFact& Fact = SemaFacts.Add_GetRef(Place);
		Fact.Text = Text;
	}

	static bool IsFactBefore(const FSemaFact& A, const FSemaFact& B)
	{
		if (A.Path != B.Path)
		{
			return A.Path < B.Path;
		}
		if (A.Row != B.Row)
		{
			return A.Row < B.Row;
		}
		if (A.Column != B.Column)
		{
			return A.Column < B.Column;
		}
		return A.Text < B.Text;
	}

	// A line of the identifier dump, of either side
	struct FPlacedIdentifier
	{
		uLang::CUTF8String Path;
		FIdentifierLine Line;
	};

	// How the identifier lines of the two sides compare
	struct FIdentifierTotals
	{
		int32 NumSame = 0;
		int32 NumDifferent = 0;
		int32 NumLegacyOnly = 0;
		int32 NumQueriesOnly = 0;

		// The lines the queries do not handle, by reason
		int32 NumNotHandled = 0;
		TArray<TPair<uLang::CUTF8String, int32>> NotHandled;

		void AddNotHandled(const uLang::CUTF8String& Reason)
		{
			++NumNotHandled;
			TPair<uLang::CUTF8String, int32>* Count = NotHandled.FindByPredicate([&Reason](const TPair<uLang::CUTF8String, int32>& Other) { return Other.Key == Reason; });
			if (Count == nullptr)
			{
				Count = &NotHandled.Emplace_GetRef(Reason, 0);
			}
			++Count->Value;
		}

		// "12 same, 0 different, 3 not handled (qualifier 1, super type 2), 0 legacy only, 0 queries only"
		uLang::CUTF8String ToText() const
		{
			TArray<TPair<uLang::CUTF8String, int32>> Reasons = NotHandled;
			Reasons.Sort([](const TPair<uLang::CUTF8String, int32>& A, const TPair<uLang::CUTF8String, int32>& B) { return A.Key < B.Key; });

			uLang::CUTF8StringBuilder Text;
			Text.AppendFormat("%d same, %d different, %d not handled", NumSame, NumDifferent, NumNotHandled);
			const char* Separator = " (";
			for (const TPair<uLang::CUTF8String, int32>& Reason : Reasons)
			{
				Text.AppendFormat("%s%s %d", Separator, Reason.Key.AsCString(), Reason.Value);
				Separator = ", ";
			}
			Text.Append(Reasons.IsEmpty() ? "" : ")");
			Text.AppendFormat(", %d legacy only, %d queries only", NumLegacyOnly, NumQueriesOnly);
			return Text.MoveToString();
		}
	};

	static bool IsIdentifierBefore(const FPlacedIdentifier& A, const FPlacedIdentifier& B)
	{
		if (A.Path != B.Path)
		{
			return A.Path < B.Path;
		}
		if (A.Line.Row != B.Line.Row)
		{
			return A.Line.Row < B.Line.Row;
		}
		return A.Line.Column < B.Line.Column;
	}

	// The identifier lines of the two sides joined by where they are, each given to Print with what it is: `same`, `different`,
	// `not handled`, `legacy only` or `queries only`, and with what it resolves to on each side, empty of a side with no line.
	static void CompareIdentifiers(TArray<FPlacedIdentifier>& Legacy, TArray<FPlacedIdentifier>& Queries, bool bLegacyHasErrors, FIdentifierTotals& Totals,
		TFunctionRef<void(const char* Outcome, const FPlacedIdentifier& Identifier, const uLang::CUTF8String& LegacyResolution, const uLang::CUTF8String& QueriesResolution)> Print)
	{
		Legacy.StableSort(&IsIdentifierBefore);
		Queries.StableSort(&IsIdentifierBefore);

		int32 LegacyIndex = 0;
		int32 QueriesIndex = 0;
		while (LegacyIndex < Legacy.Num() || QueriesIndex < Queries.Num())
		{
			const bool bHasLegacy = LegacyIndex < Legacy.Num();
			const bool bHasQueries = QueriesIndex < Queries.Num();
			if (bHasLegacy && (!bHasQueries || IsIdentifierBefore(Legacy[LegacyIndex], Queries[QueriesIndex])))
			{
				++Totals.NumLegacyOnly;
				Print("legacy only", Legacy[LegacyIndex], Legacy[LegacyIndex].Line.Resolution, uLang::CUTF8String());
				++LegacyIndex;
				continue;
			}
			if (bHasQueries && (!bHasLegacy || IsIdentifierBefore(Queries[QueriesIndex], Legacy[LegacyIndex])))
			{
				const FIdentifierLine& QueriesLine = Queries[QueriesIndex].Line;
				if (QueriesLine.bMayBeNoUse)
				{
					// A word that is no use of a name to the legacy compiler, which the queries do not know: not handled
					Totals.AddNotHandled(GetNotHandledReason(QueriesLine));
					Print("not handled", Queries[QueriesIndex], uLang::CUTF8String(), GetResolutionText(QueriesLine));
				}
				else
				{
					++Totals.NumQueriesOnly;
					Print("queries only", Queries[QueriesIndex], uLang::CUTF8String(), GetResolutionText(QueriesLine));
				}
				++QueriesIndex;
				continue;
			}

			const FIdentifierLine& LegacyLine = Legacy[LegacyIndex].Line;
			const FIdentifierLine& QueriesLine = Queries[QueriesIndex].Line;
			const uLang::CUTF8String Reason = GetNotHandledReason(QueriesLine);
			const char* Outcome = "different";
			if (LegacyLine.Text != QueriesLine.Text)
			{
				++Totals.NumDifferent;
			}
			else if (Reason.IsFilled())
			{
				Totals.AddNotHandled(Reason);
				Outcome = "not handled";
			}
			else if (IsSameResolution(QueriesLine, LegacyLine.Resolution, bLegacyHasErrors))
			{
				++Totals.NumSame;
				Outcome = "same";
			}
			else
			{
				++Totals.NumDifferent;
			}
			Print(Outcome, Legacy[LegacyIndex], LegacyLine.Resolution, GetResolutionText(QueriesLine));
			++LegacyIndex;
			++QueriesIndex;
		}
	}

	// "ident int -> type alias (/Verse.org/Verse:)int", with what the queries have where that is something else
	static uLang::CUTF8String DescribeIdentifier(const FPlacedIdentifier& Identifier, const uLang::CUTF8String& LegacyResolution, const uLang::CUTF8String& QueriesResolution)
	{
		if (LegacyResolution.IsEmpty() || LegacyResolution == QueriesResolution)
		{
			return uLang::CUTF8String("ident %s -> %s", Identifier.Line.Text.AsCString(), QueriesResolution.AsCString());
		}
		if (QueriesResolution.IsEmpty())
		{
			return uLang::CUTF8String("ident %s -> %s", Identifier.Line.Text.AsCString(), LegacyResolution.AsCString());
		}
		return uLang::CUTF8String("ident %s -> %s  queries: %s", Identifier.Line.Text.AsCString(), LegacyResolution.AsCString(), QueriesResolution.AsCString());
	}

	// `sema` of one package, then each fact of its data definitions and of the built-in definitions of its modules
	// next to the Legacy compiler's of the last `legacybuild`, then each line of its identifier dump next to Legacy's
	void SemaCompare(const FString& PackageName)
	{
		if (!LegacyBuild.HasProgram())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Nothing has been built by the Legacy compiler yet. Use `legacybuild` first.");
			return;
		}

		TArray<FSemaFact> LegacyFacts;
		if (!LegacyBuild.ListFacts(ToUtf8String(PackageName), LegacyFacts))
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Usage: semacompare <package>, where package is one of:");
			for (const uLang::CUTF8String& Name : LegacyBuild.GetPackageNames())
			{
				UE_LOGF(LogVerseTestIncremental, Display, "  %s", Name.AsCString());
			}
			return;
		}

		Sema(PackageName);
		AddTypeIdentityFacts();

		UE_LOGF(LogVerseTestIncremental, Display, "  Data definitions and built-in definitions, compared with the Legacy compiler:");
		if (FileSystem->HasOverlay())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "  An overlay is set, which the Legacy compiler does not see: the two sides are not of the same source.");
		}

		LegacyFacts.Sort(&IsFactBefore);
		SemaFacts.Sort(&IsFactBefore);

		const uLang::CUTF8String* Path = nullptr;
		const auto PrintFact = [&Path](const char* Side, const FSemaFact& Fact)
		{
			if (Path == nullptr || *Path != Fact.Path)
			{
				Path = &Fact.Path;
				UE_LOGF(LogVerseTestIncremental, Display, "    %s", Fact.Path.AsCString());
			}
			UE_LOGF(LogVerseTestIncremental, Display, "      %-12s  %d:%d  %s", Side, Fact.Row, Fact.Column, Fact.Text.AsCString());
		};

		int32 NumSame = 0;
		int32 NumQueriesOnly = 0;
		int32 LegacyIndex = 0;
		int32 SemaIndex = 0;
		while (LegacyIndex < LegacyFacts.Num() || SemaIndex < SemaFacts.Num())
		{
			const bool bHasLegacy = LegacyIndex < LegacyFacts.Num();
			const bool bHasQueries = SemaIndex < SemaFacts.Num();
			if (bHasLegacy && (!bHasQueries || IsFactBefore(LegacyFacts[LegacyIndex], SemaFacts[SemaIndex])))
			{
				PrintFact("legacy only", LegacyFacts[LegacyIndex]);
				++LegacyIndex;
			}
			else if (bHasQueries && (!bHasLegacy || IsFactBefore(SemaFacts[SemaIndex], LegacyFacts[LegacyIndex])))
			{
				PrintFact("queries only", SemaFacts[SemaIndex]);
				++NumQueriesOnly;
				++SemaIndex;
			}
			else
			{
				PrintFact("same", LegacyFacts[LegacyIndex]);
				++NumSame;
				++LegacyIndex;
				++SemaIndex;
			}
		}

		// The identifier dump, which is tallied apart from the other facts
		TArray<FLegacySnippetIdentifiers> LegacySnippets;
		LegacyBuild.ListIdentifiers(ToUtf8String(PackageName), LegacySnippets);
		TArray<FPlacedIdentifier> LegacyIdentifiers;
		for (const FLegacySnippetIdentifiers& Snippet : LegacySnippets)
		{
			for (const FIdentifierLine& Line : Snippet.Lines)
			{
				LegacyIdentifiers.Add(FPlacedIdentifier{Snippet.Path, Line});
			}
		}

		UE_LOGF(LogVerseTestIncremental, Display, "  Identifiers, compared with the Legacy compiler:");
		Path = nullptr;
		FIdentifierTotals Identifiers;
		CompareIdentifiers(LegacyIdentifiers, SemaIdentifiers, LegacyBuild.HasErrors(), Identifiers,
			[&Path](const char* Outcome, const FPlacedIdentifier& Identifier, const uLang::CUTF8String& LegacyResolution, const uLang::CUTF8String& QueriesResolution)
		{
			if (Path == nullptr || *Path != Identifier.Path)
			{
				Path = &Identifier.Path;
				UE_LOGF(LogVerseTestIncremental, Display, "    %s", Identifier.Path.AsCString());
			}
			UE_LOGF(LogVerseTestIncremental, Display, "      %-12s  %d:%d  %s", Outcome, Identifier.Line.Row, Identifier.Line.Column, DescribeIdentifier(Identifier, LegacyResolution, QueriesResolution).AsCString());
		});

		UE_LOGF(LogVerseTestIncremental, Display, "  %d of %d Legacy facts are the same, %d are only from the queries", NumSame, LegacyFacts.Num(), NumQueriesOnly);
		UE_LOGF(LogVerseTestIncremental, Display, "  idents: %s", Identifiers.ToText().AsCString());
	}

	// What the definition is, as a line of a lookup shows it
	static uLang::CUTF8String DescribeDefinition(const TQueryHandle<FDefinition>& Handle)
	{
		const FDefinition& Definition = *Handle.Get();
		if (IsBuiltIn(Definition))
		{
			return uLang::CUTF8String("%s  built-in %s", GetQualifiedName(Definition).AsCString(), ToString(Definition.BuiltIn.Get()->Kind));
		}
		if (IsModule(Definition))
		{
			return uLang::CUTF8String("module %s", Definition.Module.Get()->Path.AsCString());
		}
		return uLang::CUTF8String("%s  %s", GetQualifiedName(Definition).AsCString(), ToString(Definition.Kind));
	}

	// One line per definition the name has from the scope, each with the content hash of the lookup
	void PrintLookup(const TQueryHandle<FScope>& ScopeHandle, const uLang::CUTF8String& Name)
	{
		const EIdentifierLookupKind LookupKind = GetScopeLookupKind(ScopeHandle);
		if (LookupKind != EIdentifierLookupKind::Scope)
		{
			// As LookupName
			UE_LOGF(LogVerseTestIncremental, Display, "      lookup %s: not handled: %s", Name.AsCString(), ToString(GetNotHandled(LookupKind)));
			return;
		}

		// For the scope's package, as a use in the scope
		const TQueryHandle<FResolvedDefinitions> LookupHandle = QuerySession.RequestQuery(&ResolveDefinitionQuery, ScopeHandle, Name, FQualifier(), ScopeHandle.Get()->Package);
		const FString Hash = LexToString(LookupHandle.GetContentHash()).Left(8);

		// Copied: a request can run queries
		const TArray<TQueryHandle<FDefinition>> Definitions = LookupHandle.Get()->Definitions;
		if (Definitions.IsEmpty())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "      %ls  lookup %s: nothing", *Hash, Name.AsCString());
		}
		for (const TQueryHandle<FDefinition>& Definition : Definitions)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "      %ls  lookup %s: %s", *Hash, Name.AsCString(), DescribeDefinition(Definition).AsCString());
		}
	}

	// One line for the definition the name means from the scope, with the content hash of the resolve
	void PrintResolved(const TQueryHandle<FScope>& ScopeHandle, const uLang::CUTF8String& Name)
	{
		const EIdentifierLookupKind LookupKind = GetScopeLookupKind(ScopeHandle);
		if (LookupKind != EIdentifierLookupKind::Scope)
		{
			// As LookupName
			UE_LOGF(LogVerseTestIncremental, Display, "      resolve %s: not handled: %s", Name.AsCString(), ToString(GetNotHandled(LookupKind)));
			return;
		}

		const TQueryHandle<FResolvedIdentifier> ResolvedHandle = QuerySession.RequestQuery(&ResolveIdentifierQuery, ScopeHandle, Name, FQualifier());
		const FString Hash = LexToString(ResolvedHandle.GetContentHash()).Left(8);

		// Copied: a request can run queries
		const FResolvedIdentifier Resolved = *ResolvedHandle.Get();
		if (Resolved.Kind == EResolvedKind::AccessNotHandled)
		{
			// As LookupName
			UE_LOGF(LogVerseTestIncremental, Display, "      %ls  resolve %s: not handled: %s", *Hash, Name.AsCString(), ToString(GetNotHandled(EIdentifierLookupKind::Access)));
		}
		else if (Resolved.Kind != EResolvedKind::Definition)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "      %ls  resolve %s: %s", *Hash, Name.AsCString(), ToString(Resolved.Kind));
		}
		else
		{
			UE_LOGF(LogVerseTestIncremental, Display, "      %ls  resolve %s: %s", *Hash, Name.AsCString(), DescribeDefinition(Resolved.Definition).AsCString());
		}
	}

	// One line for the type of a data definition, with the content hash of the query, then one for its value domain
	void PrintDataDefinitionType(const TQueryHandle<FDesugaredProject>& ProjectHandle, const TQueryHandle<FDefinition>& DeclarationHandle, const FSemaFact& Place)
	{
		const TQueryHandle<FDataDefinitionType> TypeHandle = QuerySession.RequestQuery(&DataDefinitionTypeQuery, ProjectHandle, DeclarationHandle);
		const FString Hash = LexToString(TypeHandle.GetContentHash()).Left(8);

		// Copied: a request can run queries
		const FDataDefinitionType Type = *TypeHandle.Get();
		const uLang::CUTF8String Text = Type.Kind != EDataDefinitionTypeKind::HasType
			? uLang::CUTF8String("type: not handled")
			: uLang::CUTF8String("type %s  negative %s", TypeText(Type.PositiveType).AsCString(), TypeText(Type.NegativeType).AsCString());
		UE_LOGF(LogVerseTestIncremental, Display, "      %ls  %s", *Hash, Text.AsCString());
		AddSemaFact(Place, Text);

		if (Type.Kind == EDataDefinitionTypeKind::HasType)
		{
			AddSemaFact(Place, uLang::CUTF8String("type structure %s  negative %s", DumpType(Type.PositiveType).AsCString(), DumpType(Type.NegativeType).AsCString()));

			FTypedDataDefinition& Typed = TypedDataDefinitions.AddDefaulted_GetRef();
			Typed.Place = Place;
			Typed.QualifiedName = GetQualifiedName(*DeclarationHandle.Get());
			Typed.PositiveType = Type.PositiveType;
			Typed.NegativeType = Type.NegativeType;
		}

		if (!Type.ValueDomain.IsNullOrEmpty())
		{
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*DeclarationHandle.Get()->Node.Get());
			PrintTypeExpression(Type.ValueDomain, *Definition.ValueDomain().Get(), Place);
		}
	}

	// One line for the signature of a function, with the content hash of the query, then one per parameter
	void PrintFunctionSignature(const TQueryHandle<FDesugaredProject>& ProjectHandle, const TQueryHandle<FDefinition>& DeclarationHandle, const FSemaFact& Place)
	{
		const TQueryHandle<FFunctionSignature> SignatureHandle = QuerySession.RequestQuery(&FunctionSignatureQuery, ProjectHandle, DeclarationHandle);
		const FString Hash = LexToString(SignatureHandle.GetContentHash()).Left(8);

		// Copied: a request can run queries
		const FFunctionSignature Signature = *SignatureHandle.Get();
		if (Signature.Kind != EFunctionSignatureKind::HasSignature)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "      %ls  signature: not handled", *Hash);
			AddSemaFact(Place, "signature: not handled");
			return;
		}

		const uLang::CUTF8String Text("signature %s  negative %s", TypeText(Signature.PositiveType).AsCString(), TypeText(Signature.NegativeType).AsCString());
		UE_LOGF(LogVerseTestIncremental, Display, "      %ls  %s", *Hash, Text.AsCString());
		AddSemaFact(Place, Text);
		AddSemaFact(Place, uLang::CUTF8String("signature structure %s  negative %s", DumpType(Signature.PositiveType).AsCString(), DumpType(Signature.NegativeType).AsCString()));

		for (const FFunctionParam& Param : Signature.Params)
		{
			uLang::CUTF8StringBuilder ParamText;
			ParamText.AppendFormat("param %s  type structure %s  negative %s", Param.Name.AsCString(), DumpType(Param.PositiveType).AsCString(), DumpType(Param.NegativeType).AsCString());
			ParamText.Append(Param.bNamed ? "  named" : "");
			// As the legacy side: the default is the value of the parameter's definition
			const VerseInc::CExpressionBase* ParamNode = Param.Node.Get();
			ParamText.Append(ParamNode != nullptr && static_cast<const VerseInc::CExprDefinition&>(*ParamNode).Value() ? "  has default" : "");
			if (!Param.ImplicitParam.IsNullOrEmpty())
			{
				ParamText.AppendFormat("  type variable %s", Param.ImplicitParam.Get()->Name.AsCString());
			}
			AddSemaFact(Place, ParamText.MoveToString());
		}

		if (Signature.ExtensionFieldAccessorKind == EExtensionFieldAccessorKind::ExtensionMethod)
		{
			AddSemaFact(Place, "extension method");
		}
		if (Signature.bParametricTypeScope)
		{
			AddSemaFact(Place, "parametric type");
		}
	}

	// One line for each name a class, struct or interface has or inherits: what a lookup from the class's scope finds of it
	// for the class's own package, in order, as CClass::FindDefinitions
	void PrintClassDefinitions(const TQueryHandle<FDesugaredProject>& ProjectHandle, const TQueryHandle<FDefinition>& DeclarationHandle, const FSemaFact& Place)
	{
		// The names of its members and of those of each class it inherits from, through the super types of every version
		TArray<uLang::CUTF8String> Names;
		TArray<TQueryHandle<FDefinition>> Classes;
		Classes.Add(DeclarationHandle);
		for (int32 ClassIndex = 0; ClassIndex < Classes.Num(); ++ClassIndex)
		{
			// Copied: a request can run queries
			const TQueryHandle<FDefinition> Class = Classes[ClassIndex];
			const FTypeMembers TypeMembers = *QuerySession.RequestQuery(&TypeMembersQuery, Class).Get();
			for (const FTypeMember& Member : TypeMembers.Members)
			{
				if (Member.Definition.Get()->Scope.Get()->Kind == EScopeKind::Class)
				{
					Names.AddUnique(Member.Name);
				}
			}

			const FSuperTypes SuperTypes = *QuerySession.RequestQuery(&SuperTypesQuery, ProjectHandle, Class).Get();
			if (SuperTypes.Kind == ESuperTypesKind::Analyzed)
			{
				if (!SuperTypes.SuperClass.Definition.Identity.IsZero())
				{
					Classes.AddUnique(SuperTypes.SuperClass.Definition);
				}
				for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
				{
					Classes.AddUnique(SuperInterface.Definition);
				}
			}
		}
		if (Names.IsEmpty())
		{
			return;
		}

		const TQueryHandle<FScope> ClassScope = QuerySession.RequestQuery(&ScopeQuery, MakeClassScopeKey(DeclarationHandle));
		const TQueryHandle<FDesugaredPackage> Package = ClassScope.Get()->Package;
		for (const uLang::CUTF8String& Name : Names)
		{
			// As GetNameLookupKind of a lookup from the class's scope
			const FClassDefinitions Every = *QuerySession.RequestQuery(&ClassDefinitionsQuery, ProjectHandle, DeclarationHandle, Name, MAX_uint64).Get();
			const EIdentifierLookupKind LookupKind = GetClassDefinitionsLookupKind(Every);
			if (LookupKind != EIdentifierLookupKind::Scope)
			{
				const uLang::CUTF8String Text("has %s: not handled: %s", Name.AsCString(), ToString(GetNotHandled(LookupKind)));

				// The log has what the walk comes to where it cannot say which of them the others hide
				uLang::CUTF8StringBuilder Walk;
				const char* Separator = ", of ";
				for (const FClassDefinition& Definition : Every.Definitions)
				{
					Walk.AppendFormat("%s%s", Separator, GetQualifiedName(*Definition.Definition.Get()).AsCString());
					Separator = ", ";
				}
				UE_LOGF(LogVerseTestIncremental, Display, "      %s%s", Text.AsCString(), Every.Kind == EClassDefinitionsKind::Override ? Walk.AsCString() : "");
				AddSemaFact(Place, Text);
				continue;
			}

			const TQueryHandle<FResolvedDefinitions> DefinitionsHandle = QuerySession.RequestQuery(&ScopeDefinitionsQuery, ClassScope, Name, FQualifier(), Package);

			// Copied: a request can run queries
			const TArray<TQueryHandle<FDefinition>> Definitions = DefinitionsHandle.Get()->Definitions;
			uLang::CUTF8StringBuilder Text;
			Text.AppendFormat("has %s  ", Name.AsCString());
			const char* Separator = "";
			for (const TQueryHandle<FDefinition>& Definition : Definitions)
			{
				Text.AppendFormat("%s%s", Separator, GetQualifiedName(*Definition.Get()).AsCString());
				Separator = ", ";
			}
			if (Definitions.IsEmpty())
			{
				Text.Append("nothing");
			}
			UE_LOGF(LogVerseTestIncremental, Display, "      %ls  %s", *LexToString(DefinitionsHandle.GetContentHash()).Left(8), Text.AsCString());
			AddSemaFact(Place, Text.MoveToString());
		}
	}

	// One line for the members of the scope of a class, struct, interface or enumeration, if it has any, one for the access
	// level of each, one for each name a class has or inherits, and one for the super types of a class or interface, each with
	// the content hash of its query
	void PrintTypeScope(const TQueryHandle<FDesugaredProject>& ProjectHandle, const TQueryHandle<FDefinition>& DeclarationHandle, const FSemaFact& Place)
	{
		const TQueryHandle<FTypeMembers> MembersHandle = QuerySession.RequestQuery(&TypeMembersQuery, DeclarationHandle);

		// Copied: a request can run queries
		const FTypeMembers TypeMembers = *MembersHandle.Get();
		if (TypeMembers.Members.Num() > 0)
		{
			uLang::CUTF8StringBuilder Members;
			if (TypeMembers.Members.ContainsByPredicate([](const FTypeMember& Member) { return Member.bNotHandled; }))
			{
				Members.Append("members: not handled");
			}
			else
			{
				const char* Separator = "members  ";
				for (const FTypeMember& Member : TypeMembers.Members)
				{
					Members.AppendFormat("%s%s %s", Separator, ToString(Member.Definition.Get()->Kind), Member.Name.AsCString());
					Separator = ", ";
				}
			}
			UE_LOGF(LogVerseTestIncremental, Display, "      %ls  %s", *LexToString(MembersHandle.GetContentHash()).Left(8), Members.AsCString());
			AddSemaFact(Place, Members.MoveToString());
		}

		// The access level of each member, where the member is written
		for (const FTypeMember& Member : TypeMembers.Members)
		{
			if (Member.bNotHandled)
			{
				continue;
			}

			FSemaFact MemberPlace;
			MemberPlace.Path = Place.Path;
			if (const VerseLegacy::Verse::Vst::Node* VstNode = Member.Definition.Get()->Node.Get()->GetMappedVstNode().Get())
			{
				MemberPlace.Row = VstNode->Whence().BeginRow() + 1;
				MemberPlace.Column = VstNode->Whence().BeginColumn() + 1;
			}
			const TQueryHandle<FDefinitionAccessLevel> AccessHandle = QuerySession.RequestQuery(&DefinitionAccessLevelQuery, ProjectHandle, Member.Definition);
			const uLang::CUTF8String Text("member %s  %s", Member.Name.AsCString(), GetAccessLevelText(*AccessHandle.Get()).AsCString());
			UE_LOGF(LogVerseTestIncremental, Display, "      %ls  %d:%d  %s", *LexToString(AccessHandle.GetContentHash()).Left(8), MemberPlace.Row, MemberPlace.Column, Text.AsCString());
			AddSemaFact(MemberPlace, Text);
		}

		PrintClassDefinitions(ProjectHandle, DeclarationHandle, Place);

		const TQueryHandle<FSuperTypes> SuperTypesHandle = QuerySession.RequestQuery(&SuperTypesQuery, ProjectHandle, DeclarationHandle);
		const FString Hash = LexToString(SuperTypesHandle.GetContentHash()).Left(8);

		// Copied: a request can run queries
		const FSuperTypes SuperTypes = *SuperTypesHandle.Get();
		if (SuperTypes.Kind == ESuperTypesKind::NoClass)
		{
			return;
		}

		uLang::CUTF8StringBuilder Text;
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			Text.Append("super: not handled");
		}
		else
		{
			Text.Append("super  class ");
			if (!SuperTypes.SuperClass.Definition.Identity.IsZero())
			{
				Text.AppendFormat("%s  negative %s", DumpType(SuperTypes.SuperClass.PositiveType).AsCString(), DumpType(SuperTypes.SuperClass.NegativeType).AsCString());
			}
			else
			{
				Text.Append("none");
			}
			for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
			{
				Text.AppendFormat("  interface %s  negative %s", DumpType(SuperInterface.PositiveType).AsCString(), DumpType(SuperInterface.NegativeType).AsCString());
			}
		}
		UE_LOGF(LogVerseTestIncremental, Display, "      %ls  %s", *Hash, Text.AsCString());
		AddSemaFact(Place, Text.MoveToString());
	}

	// One line per identifier of the member's dump, each with the content hash of the dump
	void PrintIdentifierDump(const TQueryHandle<FDesugaredProject>& ProjectHandle, const TQueryHandle<FDefinition>& DeclarationHandle, const uLang::CUTF8String& SnippetPath)
	{
		const TQueryHandle<FIdentifierDump> DumpHandle = QuerySession.RequestQuery(&IdentifierDumpQuery, ProjectHandle, DeclarationHandle);
		const FString Hash = LexToString(DumpHandle.GetContentHash()).Left(8);
		for (const FIdentifierLine& Line : DumpHandle.Get()->Lines)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "      %ls  %d:%d  ident %s -> %s", *Hash, Line.Row, Line.Column, Line.Text.AsCString(), GetResolutionText(Line).AsCString());
			SemaIdentifiers.Add(FPlacedIdentifier{SnippetPath, Line});
		}
	}

	// "access public", "access internal  default": as the Legacy side of `semacompare` has it (GetAccessFactText)
	static uLang::CUTF8String GetAccessLevelText(const FDefinitionAccessLevel& Access)
	{
		return Access.Kind != EDefinitionAccessLevelKind::HasLevel
			? uLang::CUTF8String("access: not handled")
			: uLang::CUTF8String("access %s%s", ToString(Access.Level), Access.bStated ? "" : "  default");
	}

	// One line for the access level of a definition, with the content hash of the query
	void PrintDefinitionAccessLevel(const TQueryHandle<FDesugaredProject>& ProjectHandle, const TQueryHandle<FDefinition>& DeclarationHandle, const FSemaFact& Place)
	{
		const TQueryHandle<FDefinitionAccessLevel> AccessHandle = QuerySession.RequestQuery(&DefinitionAccessLevelQuery, ProjectHandle, DeclarationHandle);
		const FString Hash = LexToString(AccessHandle.GetContentHash()).Left(8);

		const uLang::CUTF8String Text = GetAccessLevelText(*AccessHandle.Get());
		UE_LOGF(LogVerseTestIncremental, Display, "      %ls  %s", *Hash, Text.AsCString());
		AddSemaFact(Place, Text);
	}

	// One line for the number literal a data definition is initialized with, with the content hash of the query
	void PrintDataDefinitionValue(const TQueryHandle<FDefinition>& DeclarationHandle, const FSemaFact& Definition)
	{
		// The literal is under its `-`, if it has any
		const VerseInc::CExpressionBase* Value = static_cast<const VerseInc::CExprDefinition&>(*DeclarationHandle.Get()->Node.Get()).Value().Get();
		while (Value != nullptr && Value->GetNodeType() == VerseInc::EAstNodeType::Invoke_UnaryArithmetic)
		{
			Value = static_cast<const VerseInc::CExprUnaryArithmetic&>(*Value).Operand().Get();
		}

		// TODO: every other value
		if (Value == nullptr || Value->GetNodeType() != VerseInc::EAstNodeType::Literal_Number)
		{
			return;
		}

		FSemaFact Place;
		Place.Path = Definition.Path;
		if (const VerseLegacy::Verse::Vst::Node* VstNode = Value->GetMappedVstNode().Get())
		{
			Place.Row = VstNode->Whence().BeginRow() + 1;
			Place.Column = VstNode->Whence().BeginColumn() + 1;
		}

		const TQueryHandle<FDataDefinitionValue> ValueHandle = QuerySession.RequestQuery(&DataDefinitionValueQuery, DeclarationHandle);
		const FString Hash = LexToString(ValueHandle.GetContentHash()).Left(8);

		// Copied: a request can run queries
		const FDataDefinitionValue Result = *ValueHandle.Get();
		uLang::CUTF8String Text("number: not handled");
		if (Result.Kind == EDataDefinitionValueKind::NumberLiteral)
		{
			const uLang::CUTF8String Type = TypeText(Result.Type);
			Text = Result.bFloat
				? uLang::CUTF8String("number %.17g  type %s", Result.FloatValue, Type.AsCString())
				: uLang::CUTF8String("number %lld  type %s", static_cast<long long>(Result.IntValue), Type.AsCString());
		}
		else if (Result.Kind == EDataDefinitionValueKind::Error)
		{
			Text = "value: error";
		}
		UE_LOGF(LogVerseTestIncremental, Display, "      %ls  %d:%d  %s", *Hash, Place.Row, Place.Column, Text.AsCString());
		AddSemaFact(Place, Text);
	}

	// One line for the type an expression in type position denotes, with the content hash of the type expression
	void PrintTypeExpression(const TQueryHandle<FTypeExpression>& TypeHandle, const VerseInc::CExpressionBase& Expression, const FSemaFact& Definition)
	{
		FSemaFact Place;
		Place.Path = Definition.Path;
		if (const VerseLegacy::Verse::Vst::Node* VstNode = Expression.GetMappedVstNode().Get())
		{
			Place.Row = VstNode->Whence().BeginRow() + 1;
			Place.Column = VstNode->Whence().BeginColumn() + 1;
		}

		const FString Hash = LexToString(TypeHandle.GetContentHash()).Left(8);

		// Copied: a request can run queries
		const FTypeExpression TypeExpression = *TypeHandle.Get();
		if (TypeExpression.Kind != ETypeExpressionKind::IsType)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "        %ls  %d:%d  value domain: not handled", *Hash, Place.Row, Place.Column);
			AddSemaFact(Place, "value domain: not handled");
			return;
		}

		// The alias, as the legacy Ast has it
		uLang::CUTF8String Alias;
		if (!TypeExpression.Definition.Identity.IsZero())
		{
			if (const FAliasType* AliasType = TypeExpression.PositiveType.Get()->As<FAliasType>())
			{
				Alias = uLang::CUTF8String("  alias %s", GetQualifiedName(AliasType->Definition).AsCString());
			}
		}
		const uLang::CUTF8String Text("value domain: %s  negative %s%s",
			TypeText(TypeExpression.PositiveType).AsCString(), TypeText(TypeExpression.NegativeType).AsCString(), Alias.AsCString());
		UE_LOGF(LogVerseTestIncremental, Display, "        %ls  %d:%d  %s", *Hash, Place.Row, Place.Column, Text.AsCString());
		AddSemaFact(Place, Text);
	}

	// One line per glitch of the snippet, each with the content hash of the snippet's glitches
	void PrintSnippetGlitches(const TQueryHandle<FDesugaredSnippet>& SnippetHandle, const TQueryHandle<FScope>& ScopeHandle)
	{
		const TQueryHandle<FSnippetGlitches> GlitchesHandle = QuerySession.RequestQuery(&SnippetGlitchesQuery, SnippetHandle, TLazyQueryHandle<FScope>(ScopeHandle));
		const FString Hash = LexToString(GlitchesHandle.GetContentHash()).Left(8);
		for (const FGlitchRecord& Glitch : GlitchesHandle.Get()->Glitches)
		{
			const FSemaFact Fact = MakeGlitchFact(Glitch);
			UE_LOGF(LogVerseTestIncremental, Display, "    %ls  %d:%d  %s", *Hash, Fact.Row, Fact.Column, Fact.Text.AsCString());
			SemaFacts.Add(Fact);
		}
	}

	// One line for the snippet, then one per top-level member: where it is, what it declares, and its name.
	// Under a data definition, its type and the type its value domain denotes, its access level, the number it is initialized with, then what each name of its attributes and type is found to be from the snippet's scope.
	// Then the snippet's glitches.
	// Each line starts with the content hash of what it shows, to see what an edit changes.
	void PrintSnippetDeclarations(const TQueryHandle<FDesugaredProject>& ProjectHandle, const TQueryHandle<FDesugaredSnippet>& SnippetHandle, const TQueryHandle<FScope>& ScopeHandle)
	{
		const uLang::CUTF8String SnippetPath = SnippetHandle.Get()->Path;
		if (!SnippetHandle.Get()->bDesugared)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "  A snippet with errors, which has no Ast");
			PrintSnippetGlitches(SnippetHandle, ScopeHandle);
			return;
		}

		const TQueryHandle<FSnippetDeclarations> DeclarationsHandle = QuerySession.RequestQuery(&SnippetDeclarationsQuery, SnippetHandle, TLazyQueryHandle<FScope>(ScopeHandle));
		UE_LOGF(LogVerseTestIncremental, Display, "  %ls  %s", *LexToString(DeclarationsHandle.GetContentHash()).Left(8), SnippetPath.AsCString());

		PrintDeclarations(ProjectHandle, DeclarationsHandle, SnippetPath);

		PrintSnippetGlitches(SnippetHandle, ScopeHandle);
	}

	// Each declaration as PrintSnippetDeclarations says, and after a `module{..}` definition the module it gives a part and the
	// members of its body, in the same way
	void PrintDeclarations(const TQueryHandle<FDesugaredProject>& ProjectHandle, const TQueryHandle<FSnippetDeclarations>& DeclarationsHandle, const uLang::CUTF8String& SnippetPath)
	{
		for (const TQueryHandle<FDefinition>& DeclarationHandle : DeclarationsHandle.Get()->Declarations)
		{
			const FDefinition& Declaration = *DeclarationHandle.Get();
			const TQueryHandle<FScope> ScopeHandle = Declaration.Scope;

			int32 Row = 0;
			int32 Column = 0;
			if (const VerseLegacy::Verse::Vst::Node* VstNode = Declaration.Node.Get()->GetMappedVstNode().Get())
			{
				Row = VstNode->Whence().BeginRow() + 1;
				Column = VstNode->Whence().BeginColumn() + 1;
			}
			UE_LOGF(LogVerseTestIncremental, Display, "    %ls  %d:%d  %s%s%s  %s", *LexToString(DeclarationHandle.GetContentHash()).Left(8), Row, Column,
				Declaration.bVar ? "var " : "", Declaration.bLive ? "live " : "", ToString(Declaration.Kind), Declaration.Name.AsCString());

			if (Declaration.Kind == EDeclarationKind::Data)
			{
				// Copied: a request can run queries
				TArray<uLang::CUTF8String> Names;
				GetLookedUpNames(*Declaration.Node.Get(), Names);

				// The facts `semacompare` has the Legacy compiler's side of
				FSemaFact Place;
				Place.Path = SnippetPath;
				Place.Row = Row;
				Place.Column = Column;
				AddSemaFact(Place, uLang::CUTF8String("%s%s%s  %s", Declaration.bVar ? "var " : "", Declaration.bLive ? "live " : "", ToString(Declaration.Kind), Declaration.Name.AsCString()));
				AddSemaFact(Place, uLang::CUTF8String("qualified %s", GetQualifiedName(Declaration).AsCString()));

				PrintDataDefinitionType(ProjectHandle, DeclarationHandle, Place);
				PrintDefinitionAccessLevel(ProjectHandle, DeclarationHandle, Place);
				PrintDataDefinitionValue(DeclarationHandle, Place);
				for (const uLang::CUTF8String& Name : Names)
				{
					PrintLookup(ScopeHandle, Name);
					PrintResolved(ScopeHandle, Name);
				}
			}
			else if (Declaration.Kind == EDeclarationKind::Function)
			{
				FSemaFact Place;
				Place.Path = SnippetPath;
				Place.Row = Row;
				Place.Column = Column;
				AddSemaFact(Place, uLang::CUTF8String("function  %s", Declaration.Name.AsCString()));
				AddSemaFact(Place, uLang::CUTF8String("qualified %s", GetQualifiedName(Declaration).AsCString()));

				PrintFunctionSignature(ProjectHandle, DeclarationHandle, Place);
				PrintDefinitionAccessLevel(ProjectHandle, DeclarationHandle, Place);

				// The class of a parametric type
				PrintTypeScope(ProjectHandle, DeclarationHandle, Place);
			}
			else if (Declaration.Kind == EDeclarationKind::TypeDefinition || Declaration.Kind == EDeclarationKind::TypeUnlessDefined || Declaration.Kind == EDeclarationKind::TypeIfGenerators
				|| Declaration.Kind == EDeclarationKind::TypeAlias || Declaration.Kind == EDeclarationKind::Import)
			{
				// A class, struct or interface, an enumeration, a scoped level, a type alias or a module alias
				FSemaFact Place;
				Place.Path = SnippetPath;
				Place.Row = Row;
				Place.Column = Column;
				PrintDefinitionAccessLevel(ProjectHandle, DeclarationHandle, Place);
				if (Declaration.Kind == EDeclarationKind::TypeDefinition)
				{
					PrintTypeScope(ProjectHandle, DeclarationHandle, Place);
				}
			}

			PrintIdentifierDump(ProjectHandle, DeclarationHandle, SnippetPath);

			if (Declaration.Kind == EDeclarationKind::Module)
			{
				// As GetDefinedModule: the module of the name in the module the definition is written in
				const uLang::CUTF8String ModulePath = GetSubmodulePath(GetModule(Declaration).Get()->Path, Declaration.Name);
				const TQueryHandle<FModuleParts> PartsHandle = QuerySession.RequestQuery(&ModulePartsQuery, ProjectHandle, ModulePath);
				if (PartsHandle.Get()->Parts.ContainsByPredicate([&DeclarationHandle](const FModulePart& Part) { return Part.Definition == DeclarationHandle; }))
				{
					const TQueryHandle<FModuleMembers> MembersHandle = QuerySession.RequestQuery(&ModuleMembersQuery, PartsHandle);
					UE_LOGF(LogVerseTestIncremental, Display, "      %ls  a part of module %s, %d parts", *LexToString(MembersHandle.GetContentHash()).Left(8), ModulePath.AsCString(), PartsHandle.Get()->Parts.Num());
					PrintModuleParts(PartsHandle, "        ");
				}
				else
				{
					UE_LOGF(LogVerseTestIncremental, Display, "      no part of module %s", ModulePath.AsCString());
				}
				PrintDeclarations(ProjectHandle, QuerySession.RequestQuery(&ModuleBodyDeclarationsQuery, DeclarationHandle), SnippetPath);
			}
		}
	}

	static const char* GetPackageName(const TQueryHandle<FDesugaredPackage>& PackageHandle)
	{
		return PackageHandle.Get()->Settings.Get()->Name.AsCString();
	}

	static void CountModule(const TQueryHandle<FDesugaredModule>& ModuleHandle, int32& NumModules, int32& NumSnippets)
	{
		const FDesugaredModule* Module = ModuleHandle.Get();
		++NumModules;
		NumSnippets += Module->Snippets.Num();
		for (const TQueryHandle<FDesugaredModule>& Submodule : Module->Submodules)
		{
			CountModule(Submodule, NumModules, NumSnippets);
		}
	}

	// One line per module under the handle, indented by its depth
	static void PrintModule(const TQueryHandle<FDesugaredModule>& ModuleHandle, int32 Depth)
	{
		const FDesugaredModule* Module = ModuleHandle.Get();

		int32 NumAsts = 0;
		for (const TQueryHandle<FDesugaredSnippet>& SnippetHandle : Module->Snippets)
		{
			NumAsts += SnippetHandle.Get()->bDesugared ? 1 : 0;
		}

		TAnsiStringBuilder<256> Line;
		for (int32 Index = 0; Index < Depth; ++Index)
		{
			Line << "  ";
		}
		Line << (Module->Name.IsEmpty() ? "<root>" : Module->Name.AsCString());
		if (Module->bLegacyPublic)
		{
			Line << " (has a .vmodule file)";
		}
		UE_LOGF(LogVerseTestIncremental, Display, "        %s: %d source files, %d desugared, %d submodules", Line.ToString(), Module->Snippets.Num(), NumAsts, Module->Submodules.Num());

		for (const TQueryHandle<FDesugaredModule>& Submodule : Module->Submodules)
		{
			PrintModule(Submodule, Depth + 1);
		}
	}

	// The digest a package is compiled from, or null. The requests are those DesugarProjectQuery made, so nothing runs.
	const uLang::CUTF8String* FindCompiledDigest(const TQueryHandle<FPackageSettings>& Settings, uint32 UploadedAtFNVersion)
	{
		const TQueryHandle<FProjectLayout> LayoutHandle = QuerySession.RequestQuery(&ProjectLayoutQuery, ProjectFilePath);
		QuerySession.Execute(LayoutHandle);
		for (const FProjectPackage& Package : LayoutHandle.Get()->Packages)
		{
			if (Package.Settings == Settings)
			{
				const TQueryHandle<FPackageModules> ModulesHandle = QuerySession.RequestQuery(&PackageModulesQuery, Package.Settings, Package.Files, UploadedAtFNVersion);
				QuerySession.Execute(ModulesHandle);
				const FPackageModules* Modules = ModulesHandle.Get();
				return IsCompiledFromDigest(*Settings.Get(), *Modules) ? &Modules->DigestPath : nullptr;
			}
		}
		return nullptr;
	}

	// The compilation units in order, the packages of each with what they depend on, and the modules of each package
	void PrintDesugaredProject(const FDesugaredProject& Project, uint32 UploadedAtFNVersion)
	{
		UE_LOGF(LogVerseTestIncremental, Display, "  Project `%s`: %d compilation units", Project.Name.AsCString(), Project.CompilationUnits.Num());

		for (int32 UnitIndex = 0; UnitIndex < Project.CompilationUnits.Num(); ++UnitIndex)
		{
			const FCompilationUnit* Unit = Project.CompilationUnits[UnitIndex].Get();
			UE_LOGF(LogVerseTestIncremental, Display, "    Unit %d: %d packages", UnitIndex + 1, Unit->Packages.Num());

			for (const FCompilationUnitPackage& UnitPackage : Unit->Packages)
			{
				TAnsiStringBuilder<512> Dependencies;
				for (const TQueryHandle<FDesugaredPackage>& Dependency : UnitPackage.Dependencies)
				{
					Dependencies << (Dependencies.Len() > 0 ? ", " : "") << GetPackageName(Dependency);
				}

				const FDesugaredPackage* Package = UnitPackage.Package.Get();
				UE_LOGF(LogVerseTestIncremental, Display, "      %s: dialect %s, Verse version %u, uploaded at %u", GetPackageName(UnitPackage.Package),
					VerseLegacy::ToString(Package->Dialect.Get()->Dialect), Package->EffectiveVerseVersion, Package->UploadedAtFNVersion);
				UE_LOGF(LogVerseTestIncremental, Display, "        depends on: %s", Dependencies.Len() > 0 ? Dependencies.ToString() : "nothing");

				if (const uLang::CUTF8String* DigestPath = FindCompiledDigest(Package->Settings, UploadedAtFNVersion))
				{
					UE_LOGF(LogVerseTestIncremental, Display, "        compiled from its digest %s", DigestPath->AsCString());
				}
				else
				{
					int32 NumModules = 0;
					int32 NumSnippets = 0;
					CountModule(Package->RootModule, NumModules, NumSnippets);
					UE_LOGF(LogVerseTestIncremental, Display, "        %d modules, %d source files", NumModules, NumSnippets);
					PrintModule(Package->RootModule, 0);
				}
			}
		}
	}

	// Reports the glitches of the snippet, and counts it.
	static void ReportSnippet(const TQueryHandle<FDesugaredSnippet>& SnippetHandle, VerseLegacy::CDiagnostics& Diagnostics, int32& NumSnippets)
	{
		++NumSnippets;
		for (const FGlitchRecord& Glitch : SnippetHandle.Get()->Glitches)
		{
			Diagnostics.AppendGlitch(MakeGlitch(Glitch));
		}
	}

	// Reports the glitches of the snippets in the module and its submodules, and counts the snippets.
	static void ReportModule(const TQueryHandle<FDesugaredModule>& ModuleHandle, VerseLegacy::CDiagnostics& Diagnostics, int32& NumSnippets)
	{
		const FDesugaredModule* Module = ModuleHandle.Get();
		for (const TQueryHandle<FDesugaredSnippet>& SnippetHandle : Module->Snippets)
		{
			ReportSnippet(SnippetHandle, Diagnostics, NumSnippets);
		}

		for (const TQueryHandle<FDesugaredModule>& SubmoduleHandle : Module->Submodules)
		{
			ReportModule(SubmoduleHandle, Diagnostics, NumSnippets);
		}
	}

	// Desugars the open project through DesugarProjectQuery, and reports the glitches.
	// For the `desugar` command, until the build uses the desugar queries.
	static void DesugarReportQuery(IQueryContext& Context, TOutputHandle<FBuildRecord> OutHandle, uLang::CUTF8String ProjectPath)
	{
		FBuildRecord Record;
		const uLang::TSRef<VerseLegacy::CDiagnostics> Diagnostics = uLang::TSRef<VerseLegacy::CDiagnostics>::New();

		const FDesugaredProject* Project = Context.Execute(DesugarProjectQuery, ProjectPath).Get();
		for (const FGlitchRecord& Glitch : Project->Glitches)
		{
			Diagnostics->AppendGlitch(MakeGlitch(Glitch));
		}

		for (const TQueryHandle<FCompilationUnit>& UnitHandle : Project->CompilationUnits)
		{
			for (const FCompilationUnitPackage& Package : UnitHandle.Get()->Packages)
			{
				const FDesugaredPackage* Desugared = Package.Package.Get();
				++Record.NumPackages;

				for (const FGlitchRecord& Glitch : Desugared->Glitches)
				{
					Diagnostics->AppendGlitch(MakeGlitch(Glitch));
				}

				ReportModule(Desugared->RootModule, *Diagnostics, Record.NumSnippets);
			}
		}

		Record.NumErrors = Diagnostics->GetErrorNum();
		Record.NumWarnings = Diagnostics->GetWarningNum();
		Record.bSucceeded = Record.NumErrors == 0;
		for (const uLang::TSRef<VerseLegacy::SGlitch>& Glitch : Diagnostics->GetGlitches())
		{
			Record.Glitches.Add(MakeGlitchRecord(*Glitch));
		}

		OutHandle.Finalize(MoveTemp(Record));
	}

	TArray<FString> GetSearchPaths(const FString& Path) const
	{
		TArray<FString> SearchPaths;
		if (FPaths::IsRelative(Path))
		{
			for (const FString* BaseDirectory : {&TestProjectsDirectory, &RootDirectory, &LaunchDirectory})
			{
				if (!BaseDirectory->IsEmpty())
				{
					SearchPaths.AddUnique(FPaths::ConvertRelativePathToFull(*BaseDirectory, Path));
				}
			}
		}
		if (SearchPaths.IsEmpty())
		{
			SearchPaths.Add(FPaths::ConvertRelativePathToFull(Path));
		}
		return SearchPaths;
	}

	// The .versetest file or directory a test command names. False, after saying why, if the command cannot run.
	bool FindTests(const FString& Path, const TCHAR* Usage, uLang::CUTF8String& OutPath)
	{
		if (Path.IsEmpty())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Usage: %ls", Usage);
			return false;
		}
		if (!HasProject())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "No project is open. Open the one the tests compile against, such as `open VerseTestScript`.");
			return false;
		}

		const TArray<FString> SearchPaths = GetSearchPaths(Path);
		const FString* FoundPath = SearchPaths.FindByPredicate([](const FString& SearchPath) { return FPaths::FileExists(SearchPath) || FPaths::DirectoryExists(SearchPath); });
		if (FoundPath == nullptr)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Could not find `%ls`. Looked for:", *Path);
			for (const FString& SearchPath : SearchPaths)
			{
				UE_LOGF(LogVerseTestIncremental, Display, "  %ls", *SearchPath);
			}
			return false;
		}

		OutPath = uLang::FilePathUtils::NormalizePath(ToUtf8String(*FoundPath));
		return true;
	}

	// Runs .versetest files with the Legacy test runner, against the packages of the open project.
	void Test(const FString& Path, bool bParseOnly)
	{
		uLang::CUTF8String FullPath;
		if (FindTests(Path, TEXT("test [-parse] <file or directory>"), FullPath))
		{
			bTestFailed |= !VerseLegacy::RunTestScripts(ProjectFilePath, FullPath, /*bVerbose =*/false, bParseOnly, /*bIdentifiers =*/false, nullptr);
		}
	}

	static FString DescribeGlitches(const TArray<FGlitchRecord>& Glitches)
	{
		FString Text;
		for (const FGlitchRecord& Glitch : Glitches)
		{
			const uint16 Code = VerseLegacy::GetDiagnosticInfo(static_cast<VerseLegacy::EDiagnostic>(Glitch.Id)).ReferenceCode;
			Text += FString::Printf(TEXT(" %u at (%u,%u, %u,%u) \"%s\""), Code, Glitch.BeginRow + 1, Glitch.BeginColumn + 1, Glitch.EndRow + 1, Glitch.EndColumn + 1, *ToFString(Glitch.Message));
		}
		return Glitches.IsEmpty() ? FString(TEXT(" none")) : Text;
	}

	static bool IsSameGlitch(const FGlitchRecord& A, const FGlitchRecord& B)
	{
		return A.Id == B.Id && A.Message == B.Message && A.SnippetPath == B.SnippetPath
			&& A.BeginRow == B.BeginRow && A.BeginColumn == B.BeginColumn
			&& A.EndRow == B.EndRow && A.EndColumn == B.EndColumn;
	}

	// If bAnyOrder, each glitch of A is matched with one of B wherever it is.
	static bool SameGlitches(const TArray<FGlitchRecord>& A, const TArray<FGlitchRecord>& B, bool bAnyOrder = false)
	{
		if (A.Num() != B.Num())
		{
			return false;
		}
		if (!bAnyOrder)
		{
			for (int32 Index = 0; Index < A.Num(); ++Index)
			{
				if (!IsSameGlitch(A[Index], B[Index]))
				{
					return false;
				}
			}
			return true;
		}

		TArray<const FGlitchRecord*> Unmatched;
		for (const FGlitchRecord& Glitch : B)
		{
			Unmatched.Add(&Glitch);
		}
		for (const FGlitchRecord& Glitch : A)
		{
			const int32 Index = Unmatched.IndexOfByPredicate([&Glitch](const FGlitchRecord* Other) { return IsSameGlitch(Glitch, *Other); });
			if (Index == INDEX_NONE)
			{
				return false;
			}
			Unmatched.RemoveAtSwap(Index);
		}
		return true;
	}

	static bool IsParserAssert(const uLang::CUTF8String& Macro)
	{
		return Macro == "assert_valid_syntax" || Macro == "assert_syntax_error" || Macro == "assert_roundtrip";
	}

	// The assert_semantic_error asserts of a run
	struct FSemanticAssertCounts
	{
		// Run by the Legacy runner
		int32 NumLegacy = 0;

		// Of those, run by the queries
		int32 NumRun = 0;

		// Of those, passed by the queries with the glitches Legacy has, in any order
		int32 NumPassed = 0;
	};

	static void PrintAssertSide(const TCHAR* Side, const FTestAssertResult* Assert)
	{
		if (Assert == nullptr)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "    %ls not run", Side);
			return;
		}
		UE_LOGF(LogVerseTestIncremental, Display, "    %ls %ls, glitches:%ls", Side, Assert->bPassed ? TEXT("passed") : TEXT("failed"), *DescribeGlitches(Assert->Glitches));
		if (!Assert->Printed.IsEmpty())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "      printed `%s`", Assert->Printed.AsCString());
		}
	}

	// One line of a results file: an assert, whether each side ran it and passed, and whether the two agree.
	static void AppendAssertResult(FString* OutResults, const FTestAssertResult& Assert, const FTestAssertResult* LegacyAssert, const FTestAssertResult* QueryAssert, bool bSame)
	{
		if (OutResults == nullptr)
		{
			return;
		}
		const auto Describe = [](const FTestAssertResult* Side) { return Side == nullptr ? TEXT("-") : Side->bPassed ? TEXT("1") : TEXT("0"); };
		*OutResults += FString::Printf(TEXT("A\t%s\t%u\t%u\t%s\t%s\t%d\n"), *ToFString(Assert.Macro), Assert.Row + 1, Assert.Column + 1, Describe(LegacyAssert), Describe(QueryAssert), bSame ? 1 : 0);
	}

	// Prints where the two runs of one script differ in what the parser decides, and returns how many places that is.
	// OutResults, if given, gets a line for the script and one for each assert.
	// OutSemantic is given if Legacy ran the script through semantic analysis. It counts the assert_semantic_error asserts,
	// which are not differences. One the two sides differ on is printed if bPrintSemantic. The script's own glitches are
	// not compared: Legacy's are those of the whole build.
	static int32 CompareScript(const FTestScriptResult& Legacy, const FTestScriptResult& Queries, FString* OutResults, FSemanticAssertCounts* OutSemantic, bool bPrintSemantic)
	{
		int32 NumMismatches = 0;

		if (OutResults != nullptr)
		{
			*OutResults += FString::Printf(TEXT("F\t%s\n"), *ToFString(Legacy.Path));
		}

		if (OutSemantic == nullptr && !SameGlitches(Legacy.Glitches, Queries.Glitches))
		{
			++NumMismatches;
			UE_LOGF(LogVerseTestIncremental, Error, "  %s: the script's own glitches differ", Legacy.Path.AsCString());
			UE_LOGF(LogVerseTestIncremental, Display, "    Legacy: %ls", *DescribeGlitches(Legacy.Glitches));
			UE_LOGF(LogVerseTestIncremental, Display, "    Queries:%ls", *DescribeGlitches(Queries.Glitches));
		}

		const auto IsSameAssert = [](const FTestAssertResult& A, const FTestAssertResult& B)
		{
			return A.Row == B.Row && A.Column == B.Column && A.Macro == B.Macro;
		};
		const auto PrintMismatch = [&Legacy, &NumMismatches](const FTestAssertResult& Assert, const FTestAssertResult* LegacyAssert, const FTestAssertResult* QueryAssert)
		{
			++NumMismatches;
			UE_LOGF(LogVerseTestIncremental, Error, "  %s(%u,%u): %s differs", Legacy.Path.AsCString(), Assert.Row + 1, Assert.Column + 1, Assert.Macro.AsCString());
			PrintAssertSide(TEXT("Legacy: "), LegacyAssert);
			PrintAssertSide(TEXT("Queries:"), QueryAssert);
		};

		for (const FTestAssertResult& LegacyAssert : Legacy.Asserts)
		{
			const FTestAssertResult* QueryAssert = Queries.Asserts.FindByPredicate([&](const FTestAssertResult& Other) { return IsSameAssert(LegacyAssert, Other); });
			const bool bParser = IsParserAssert(LegacyAssert.Macro);
			const bool bSame = QueryAssert != nullptr
				&& LegacyAssert.bPassed == QueryAssert->bPassed
				&& LegacyAssert.Printed == QueryAssert->Printed
				&& SameGlitches(LegacyAssert.Glitches, QueryAssert->Glitches, /*bAnyOrder =*/!bParser);
			if (bParser)
			{
				if (!bSame)
				{
					PrintMismatch(LegacyAssert, &LegacyAssert, QueryAssert);
				}
			}
			else if (OutSemantic != nullptr && LegacyAssert.Macro == "assert_semantic_error")
			{
				++OutSemantic->NumLegacy;
				OutSemantic->NumRun += QueryAssert != nullptr ? 1 : 0;
				OutSemantic->NumPassed += bSame && QueryAssert->bPassed ? 1 : 0;
				if (bPrintSemantic && !(bSame && QueryAssert->bPassed))
				{
					UE_LOGF(LogVerseTestIncremental, Display, "  %s(%u,%u): %s", Legacy.Path.AsCString(), LegacyAssert.Row + 1, LegacyAssert.Column + 1, LegacyAssert.Macro.AsCString());
					PrintAssertSide(TEXT("Legacy: "), &LegacyAssert);
					PrintAssertSide(TEXT("Queries:"), QueryAssert);
				}
			}
			AppendAssertResult(OutResults, LegacyAssert, &LegacyAssert, QueryAssert, bSame);
		}
		for (const FTestAssertResult& QueryAssert : Queries.Asserts)
		{
			if (!Legacy.Asserts.ContainsByPredicate([&](const FTestAssertResult& Other) { return IsSameAssert(QueryAssert, Other); }))
			{
				PrintMismatch(QueryAssert, nullptr, &QueryAssert);
				AppendAssertResult(OutResults, QueryAssert, nullptr, &QueryAssert, /*bSame =*/false);
			}
		}
		return NumMismatches;
	}

	// The identifier dumps of the bodies of one script, compared. A body only Legacy has was not built by the queries.
	// Each line that is not the same is printed, or every line if bPrintAll. OutResults, if given, gets a line for each.
	static void CompareBodies(const FTestScriptResult& Legacy, const FTestScriptResult& Queries, FString* OutResults, FIdentifierTotals& Totals, int32& NumBodiesNotBuilt, bool bPrintAll)
	{
		const auto IsSameBody = [](const FTestBodyIdentifiers& A, const FTestBodyIdentifiers& B)
		{
			return A.Row == B.Row && A.Column == B.Column && A.Macro == B.Macro;
		};
		const auto CompareLines = [&Legacy, &Totals, OutResults, bPrintAll](const FTestBodyIdentifiers* LegacyBody, const FTestBodyIdentifiers* QueryBody)
		{
			TArray<FPlacedIdentifier> LegacyIdentifiers;
			TArray<FPlacedIdentifier> QueryIdentifiers;
			for (const FIdentifierLine& Line : LegacyBody != nullptr ? LegacyBody->Lines : TArray<FIdentifierLine>())
			{
				LegacyIdentifiers.Add(FPlacedIdentifier{Legacy.Path, Line});
			}
			for (const FIdentifierLine& Line : QueryBody != nullptr ? QueryBody->Lines : TArray<FIdentifierLine>())
			{
				QueryIdentifiers.Add(FPlacedIdentifier{Legacy.Path, Line});
			}
			CompareIdentifiers(LegacyIdentifiers, QueryIdentifiers, LegacyBody != nullptr && LegacyBody->bHasErrors, Totals,
				[&Legacy, OutResults, bPrintAll](const char* Outcome, const FPlacedIdentifier& Identifier, const uLang::CUTF8String& LegacyResolution, const uLang::CUTF8String& QueriesResolution)
			{
				if (bPrintAll || (FCStringAnsi::Strcmp(Outcome, "same") != 0 && FCStringAnsi::Strcmp(Outcome, "not handled") != 0))
				{
					UE_LOGF(LogVerseTestIncremental, Display, "  %s(%d,%d): %-12s  %s", Legacy.Path.AsCString(), Identifier.Line.Row, Identifier.Line.Column, Outcome,
						DescribeIdentifier(Identifier, LegacyResolution, QueriesResolution).AsCString());
				}
				if (OutResults != nullptr)
				{
					*OutResults += FString::Printf(TEXT("I\t%d\t%d\t%s\t%s\t%s\t%hs\n"), Identifier.Line.Row, Identifier.Line.Column,
						*ToFString(Identifier.Line.Text), *ToFString(LegacyResolution), *ToFString(QueriesResolution), Outcome);
				}
			});
		};

		for (const FTestBodyIdentifiers& LegacyBody : Legacy.Bodies)
		{
			const FTestBodyIdentifiers* QueryBody = Queries.Bodies.FindByPredicate([&](const FTestBodyIdentifiers& Other) { return IsSameBody(LegacyBody, Other); });
			if (QueryBody == nullptr)
			{
				++NumBodiesNotBuilt;
			}
			else
			{
				CompareLines(&LegacyBody, QueryBody);
			}
		}
		for (const FTestBodyIdentifiers& QueryBody : Queries.Bodies)
		{
			if (!Legacy.Bodies.ContainsByPredicate([&](const FTestBodyIdentifiers& Other) { return IsSameBody(QueryBody, Other); }))
			{
				CompareLines(nullptr, &QueryBody);
			}
		}
	}

	// Runs .versetest files with the Legacy test runner and through the queries, and reports each assert the parser
	// decides that the two do not agree on. If ResultsPath is not empty, what every assert did is written there.
	// If bSema, both also run semantic analysis, and the assert_semantic_error asserts are counted for each script.
	// For a single script each one that does not pass is printed.
	// If bIdentifiers, which needs bSema, both also dump the identifiers of the body of each assert_valid and
	// assert_semantic_error the queries can build, and the lines are compared.
	void TestCompare(const FString& Path, const FString& ResultsPath, bool bSema, bool bIdentifiers)
	{
		uLang::CUTF8String FullPath;
		if (!FindTests(Path, TEXT("testcompare [-sema] [-idents] [-results=<file>] <file or directory>"), FullPath))
		{
			return;
		}

		TArray<FTestScriptResult> LegacyResults;
		bTestFailed |= !VerseLegacy::RunTestScripts(ProjectFilePath, FullPath, /*bVerbose =*/false, /*bParseOnly =*/!bSema, bIdentifiers, &LegacyResults);

		const FQueryCounters QueriesBefore = StartCountingQueries();
		const FFileSystemCounters FileSystemBefore = FileSystem->GetCounters();
		BeginQuerySession();

		// The packages the asserts are analyzed against
		TLazyQueryHandle<FDesugaredProject> Environment;
		if (bSema)
		{
			Environment = QuerySession.RequestQuery(&DesugarProjectQuery, ProjectFilePath);
		}

		int32 NumAsserts = 0;
		int32 NumFailed = 0;
		int32 NumMismatches = 0;
		FSemanticAssertCounts Semantic;
		FIdentifierTotals Identifiers;
		int32 NumBodiesNotBuilt = 0;
		FString Results;
		for (const FTestScriptResult& Legacy : LegacyResults)
		{
			const TQueryHandle<FTestScriptResult> Handle = QuerySession.RequestQuery(&TestScriptQuery, Legacy.Path, Environment, bIdentifiers);
			QuerySession.Execute(Handle);
			const FTestScriptResult* Queries = Handle.Get();

			for (const FTestAssertResult& Assert : Queries->Asserts)
			{
				if (IsParserAssert(Assert.Macro))
				{
					++NumAsserts;
					NumFailed += Assert.bPassed ? 0 : 1;
				}
			}

			FSemanticAssertCounts ScriptSemantic;
			NumMismatches += CompareScript(Legacy, *Queries, ResultsPath.IsEmpty() ? nullptr : &Results, bSema ? &ScriptSemantic : nullptr, /*bPrintSemantic =*/LegacyResults.Num() == 1);
			if (ScriptSemantic.NumLegacy != 0)
			{
				UE_LOGF(LogVerseTestIncremental, Display, "  %s: %d of %d assert_semantic_error pass, %d not run by the queries",
					Legacy.Path.AsCString(), ScriptSemantic.NumPassed, ScriptSemantic.NumLegacy, ScriptSemantic.NumLegacy - ScriptSemantic.NumRun);
			}
			Semantic.NumLegacy += ScriptSemantic.NumLegacy;
			Semantic.NumRun += ScriptSemantic.NumRun;
			Semantic.NumPassed += ScriptSemantic.NumPassed;

			if (bIdentifiers)
			{
				CompareBodies(Legacy, *Queries, ResultsPath.IsEmpty() ? nullptr : &Results, Identifiers, NumBodiesNotBuilt, /*bPrintAll =*/LegacyResults.Num() == 1);
			}
		}

		if (!ResultsPath.IsEmpty())
		{
			if (FFileHelper::SaveStringToFile(Results, *ResultsPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				UE_LOGF(LogVerseTestIncremental, Display, "Results written to %ls", *ResultsPath);
			}
			else
			{
				UE_LOGF(LogVerseTestIncremental, Error, "Could not write the results to %ls", *ResultsPath);
				bTestFailed = true;
			}
		}

		UE_LOGF(LogVerseTestIncremental, Display, "Queries: %d asserts from %d files, %d failed.", NumAsserts, LegacyResults.Num(), NumFailed);
		PrintFileSystemCounters(FileSystem->GetCounters() - FileSystemBefore);
		PrintQueryCounters(QuerySession.GetQueryCounters() - QueriesBefore);
		UE_LOGF(LogVerseTestIncremental, Display, "%d differences between Legacy and the queries.", NumMismatches);
		if (bSema)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "assert_semantic_error: %d of %d pass through the queries with the glitches Legacy has, %d not run by the queries.",
				Semantic.NumPassed, Semantic.NumLegacy, Semantic.NumLegacy - Semantic.NumRun);
		}
		if (bIdentifiers)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "idents: %s, %d bodies not built", Identifiers.ToText().AsCString(), NumBodiesNotBuilt);
			bTestFailed |= Identifiers.NumDifferent != 0 || Identifiers.NumLegacyOnly != 0 || Identifiers.NumQueriesOnly != 0;
		}
		bTestFailed |= NumMismatches != 0 || NumFailed != 0 || Semantic.NumPassed != Semantic.NumLegacy;
	}

	void Overlay(const FString& Path)
	{
		if (Path.IsEmpty())
		{
			FileSystem->ClearOverlay();
			UE_LOGF(LogVerseTestIncremental, Display, "No overlay");
			return;
		}
		if (ProjectFilePath.IsEmpty())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "No project is open. Use `open <project>` first.");
			return;
		}

		const TArray<FString> SearchPaths = GetSearchPaths(Path);
		const FString* FoundPath = SearchPaths.FindByPredicate([](const FString& SearchPath) { return FPaths::DirectoryExists(SearchPath); });
		if (FoundPath == nullptr)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Could not find a directory for `%ls`. Looked for:", *Path);
			for (const FString& SearchPath : SearchPaths)
			{
				UE_LOGF(LogVerseTestIncremental, Display, "  %ls", *SearchPath);
			}
			return;
		}

		const uLang::CUTF8String BaseDirectory = uLang::FilePathUtils::GetDirectory(ProjectFilePath, /*bIncludeDirEndSlash =*/true);
		const uLang::CUTF8String OverlayDirectory = uLang::FilePathUtils::NormalizePath(ToUtf8String(*FoundPath / TEXT("")));
		FileSystem->SetOverlay(BaseDirectory, OverlayDirectory);
		UE_LOGF(LogVerseTestIncremental, Display, "Files under %s are read from %s when they exist there", BaseDirectory.AsCString(), OverlayDirectory.AsCString());
	}

	void Read(const FString& Path)
	{
		if (Path.IsEmpty())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Usage: read <path>");
			return;
		}

		// A missing file is still requested, so that the queries report it.
		const TArray<FString> SearchPaths = GetSearchPaths(Path);
		const FString* FoundPath = SearchPaths.FindByPredicate([](const FString& SearchPath) { return FPaths::FileExists(SearchPath); });
		const uLang::CUTF8String FullPath = uLang::FilePathUtils::NormalizePath(ToUtf8String(FoundPath != nullptr ? *FoundPath : SearchPaths[0]));

		const FQueryCounters QueriesBefore = StartCountingQueries();
		const FFileSystemCounters FileSystemBefore = FileSystem->GetCounters();
		BeginQuerySession();
		const TQueryHandle<FReadRecord> Handle = QuerySession.RequestQuery(&FSession::ReadQuery, FullPath);
		QuerySession.Execute(Handle);
		const FReadRecord* Record = Handle.Get();

		if (Record->bRead)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Read %d bytes from %s", Record->NumBytes, FullPath.AsCString());
		}
		else
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Could not read `%s`", FullPath.AsCString());
		}
		PrintFileSystemCounters(FileSystem->GetCounters() - FileSystemBefore);
		PrintQueryCounters(QuerySession.GetQueryCounters() - QueriesBefore);
		UE_LOGF(LogVerseTestIncremental, Display, "  Content hash %ls", *LexToString(Record->ContentHash));
		UE_LOGF(LogVerseTestIncremental, Display, "  File data identity %ls", *LexToString(Record->ContentIdentity));
		UE_LOGF(LogVerseTestIncremental, Display, "  Handle identity %ls", *LexToString(Handle.Identity));
	}

	// AsCode of Type, which may make the types it asks about
	static void TypeTextQuery(IQueryContext& Context, TOutputHandle<FTypeText> OutHandle, TQueryHandle<FType> Type)
	{
		OutHandle.Finalize(FTypeText{AsCode(Context, *Type.Get())});
	}

	static uLang::CUTF8String TypeText(const TQueryHandle<FType>& Type)
	{
		return GCurrentQuerySession->RequestQuery(&FSession::TypeTextQuery, Type).Get()->Text;
	}

	static void ReadQuery(IQueryContext& Context, TOutputHandle<FReadRecord> OutHandle, uLang::CUTF8String Path)
	{
		FReadRecord Record;

		const TQueryHandleUntyped Contents = Context.ReadFile(Path);
		Record.ContentHash = Contents.GetContentHash();
		Record.ContentIdentity = Contents.Identity;
		if (!Contents.IsEmpty())
		{
			Record.bRead = true;
			Record.NumBytes = static_cast<int32>(Contents.GetBytes().GetSize());
		}

		OutHandle.Finalize(MoveTemp(Record));
	}

	// 1 - initial version
	// 2 - desugars through DesugarModuleQuery, on the layout queries instead of the legacy source project
	// 3 - reads a package's settings from their own handle
	// 4 - desugars through DesugarPackageQuery, which desugars a digest too
	// 5 - was DesugarProjectQuery. Desugars through the query that now has that name.
	// 6 - passes the build's dialect on
	// 7 - takes no settings: DesugarProjectQuery reads them from BuildSettingsQuery
	static constexpr uint32 DesugarReportQueryVersion = 7;

	// 1 - initial version
	static constexpr uint32 ReadQueryVersion = 1;

	// 1 - initial version
	static constexpr uint32 TypeTextQueryVersion = 1;

	static void RegisterQueries(IQuerySession& Session)
	{
		Session.RegisterQuery(&FSession::DesugarReportQuery, "DesugarReportQuery")
			.AddVersion(DesugarReportQueryVersion);

		Session.RegisterQuery(&FSession::ReadQuery, "ReadQuery")
			.AddVersion(ReadQueryVersion);

		Session.RegisterQuery(&FSession::TypeTextQuery, "TypeTextQuery")
			.AddVersion(TypeTextQueryVersion);
	}
	static inline const FQueryRegistrar QueryRegistrar{&FSession::RegisterQueries};

	// The session's totals now. `queries` lists what is counted from here on.
	FQueryCounters StartCountingQueries()
	{
		QueriesByNameBefore = QuerySession.GetQueryCountersByName();
		return QuerySession.GetQueryCounters();
	}

	// The counters of the `Queries:` line of the last command that printed one, for each query that has any
	void PrintQueriesByName() const
	{
		TArray<FNamedQueryCounters> Queries;
		int32 BeforeIndex = 0;
		for (FNamedQueryCounters Query : QuerySession.GetQueryCountersByName())
		{
			// Both are in order of name, and a query that was counted before is counted now
			if (BeforeIndex < QueriesByNameBefore.Num() && FCStringAnsi::Strcmp(QueriesByNameBefore[BeforeIndex].Name, Query.Name) == 0)
			{
				Query.Counters = Query.Counters - QueriesByNameBefore[BeforeIndex].Counters;
				++BeforeIndex;
			}

			const FQueryCounters& Counters = Query.Counters;
			if (Counters.NumRun != 0 || Counters.NumRevalidated != 0 || Counters.NumReusedFinished != 0 || Counters.NumReusedInProgress != 0)
			{
				Queries.Add(Query);
			}
		}
		check(BeforeIndex == QueriesByNameBefore.Num());

		if (Queries.IsEmpty())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "The last command requested no query.");
			return;
		}

		// Most runs first, then most checks; those with the same of both stay in order of name
		Queries.StableSort([](const FNamedQueryCounters& A, const FNamedQueryCounters& B)
		{
			return A.Counters.NumRun != B.Counters.NumRun ? A.Counters.NumRun > B.Counters.NumRun : A.Counters.NumRevalidated > B.Counters.NumRevalidated;
		});

		UE_LOGF(LogVerseTestIncremental, Display, "     Run   Checked  Reused finished  Reused in progress  Query");
		for (const FNamedQueryCounters& Query : Queries)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "%8llu  %8llu  %15llu  %18llu  %hs",
				Query.Counters.NumRun, Query.Counters.NumRevalidated, Query.Counters.NumReusedFinished, Query.Counters.NumReusedInProgress, Query.Name);
		}
	}

	static void PrintQueryCounters(const FQueryCounters& Counters)
	{
		UE_LOGF(LogVerseTestIncremental, Display, "  Queries: %llu run, %llu reused after checking what they opened, %llu requests reused a finished result, %llu reused one in progress",
			Counters.NumRun, Counters.NumRevalidated, Counters.NumReusedFinished, Counters.NumReusedInProgress);
	}

	static void PrintBuild(const FBuildRecord& Record)
	{
		for (const FGlitchRecord& GlitchRecord : Record.Glitches)
		{
			const uLang::TSRef<VerseLegacy::SGlitch> Glitch = MakeGlitch(GlitchRecord);
			const uLang::CUTF8String Message = Glitch->AsFormattedString();
			if (Glitch->_Result.IsError())
			{
				UE_LOGF(LogVerseTestIncremental, Error, "  %s", Message.AsCString());
			}
			else
			{
				UE_LOGF(LogVerseTestIncremental, Warning, "  %s", Message.AsCString());
			}
		}

		UE_LOGF(LogVerseTestIncremental, Display, "  %s: %d error%s, %d warning%s",
			Record.bSucceeded ? "SUCCEEDED" : "FAILED",
			Record.NumErrors, Record.NumErrors == 1 ? "" : "s",
			Record.NumWarnings, Record.NumWarnings == 1 ? "" : "s");
		UE_LOGF(LogVerseTestIncremental, Display, "  Project: %d packages, %d source files", Record.NumPackages, Record.NumSnippets);
	}

	static void PrintFileSystemCounters(const FFileSystemCounters& Counters)
	{
		UE_LOGF(LogVerseTestIncremental, Display, "  File system: %llu file reads (%llu bytes), %llu directory scans, %llu existence checks",
			Counters.NumFileReads,
			Counters.NumBytesRead,
			Counters.NumDirectoryScans,
			Counters.NumExistenceChecks);
	}

	void PrintFiles() const
	{
		if (!BuildHost.LastProject)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Nothing has been built yet. Use `build` first.");
			return;
		}

		for (const VerseLegacy::CSourceProject::SPackage& Package : BuildHost.LastProject->_Packages)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "%s  (%s, %d source files)",
				Package._Package->GetName().AsCString(),
				Package._Package->GetSettings()._VersePath.AsCString(),
				Package._Package->GetNumSnippets());
			Package._Package->_RootModule->VisitAll([](const VerseLegacy::CSourceModule& Module)
			{
				for (const uLang::TSRef<VerseLegacy::ISourceSnippet>& Snippet : Module._SourceSnippets)
				{
					UE_LOGF(LogVerseTestIncremental, Display, "  %s", Snippet->GetPath().AsCString());
				}
				return true;
			});
		}
	}

	// Semantic analysis of the open project by the Legacy compiler copy, which reads it from disk
	void BuildLegacy()
	{
		if (ProjectFilePath.IsEmpty())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "No project is open. Use `open <project>` first.");
			return;
		}

		const FBuildRecord Record = LegacyBuild.Build(ProjectFilePath, MakeBuildSettings());
		bLegacyBuildFailed |= !Record.bSucceeded;
		PrintBuild(Record);
	}

	// Prints the Ast the Legacy analyzer left of one package of the last `legacybuild`
	void PrintLegacyAst(const FString& PackageName) const
	{
		if (!LegacyBuild.HasProgram())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Nothing has been built by the Legacy compiler yet. Use `legacybuild` first.");
			return;
		}

		uLang::CUTF8String Text;
		if (!LegacyBuild.PrintAst(ToUtf8String(PackageName), Text))
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Usage: legacyast <package>, where package is one of:");
			for (const uLang::CUTF8String& Name : LegacyBuild.GetPackageNames())
			{
				UE_LOGF(LogVerseTestIncremental, Display, "  %s", Name.AsCString());
			}
			return;
		}

		TArray<FString> Lines;
		ToFString(Text).ParseIntoArrayLines(Lines);
		for (const FString& Line : Lines)
		{
			UE_LOGF(LogVerseTestIncremental, Display, "%ls", *Line);
		}
	}

	void PrintStats() const
	{
		if (Builds.IsEmpty())
		{
			UE_LOGF(LogVerseTestIncremental, Display, "Nothing has been built yet. Use `build` first.");
			return;
		}

		UE_LOGF(LogVerseTestIncremental, Display, "Build  Result      Files     Reads       Bytes   Queries");
		for (int32 Index = 0; Index < Builds.Num(); ++Index)
		{
			const FBuildCommand& Build = Builds[Index];
			UE_LOGF(LogVerseTestIncremental, Display, "%5d  %-9s  %6d  %8llu  %10llu  %8llu",
				Index + 1,
				Build.Record.bSucceeded ? "succeeded" : "failed",
				Build.Record.NumSnippets,
				Build.FileSystem.NumFileReads,
				Build.FileSystem.NumBytesRead,
				Build.Queries.NumRun);
		}
	}

	static void PrintHelp()
	{
		UE_LOGF(LogVerseTestIncremental, Display, "Commands:");
		UE_LOGF(LogVerseTestIncremental, Display, "  open <project> Select the project to compile: a .vproject path, or the name of a test project.");
		UE_LOGF(LogVerseTestIncremental, Display, "                 With no argument, shows where it looks and lists the test projects.");
		UE_LOGF(LogVerseTestIncremental, Display, "  build [count]  Recreate the source project from disk and compile it, count times (default 1).");
		UE_LOGF(LogVerseTestIncremental, Display, "  desugar        Parse and desugar every source file through the queries, without compiling.");
		UE_LOGF(LogVerseTestIncremental, Display, "  sema <package> Analyze one package through the queries. Lists what each source file declares, the type of");
		UE_LOGF(LogVerseTestIncremental, Display, "                 each data definition, what its names resolve to, and the members of each module.");
		UE_LOGF(LogVerseTestIncremental, Display, "  legacybuild    Analyze the project with the Legacy compiler copy, which reads it from disk:");
		UE_LOGF(LogVerseTestIncremental, Display, "                 no query runs and the overlay is not seen. What the queries are compared with.");
		UE_LOGF(LogVerseTestIncremental, Display, "  legacyast <package>");
		UE_LOGF(LogVerseTestIncremental, Display, "                 Print the Ast the Legacy analyzer left of one package of the last `legacybuild`.");
		UE_LOGF(LogVerseTestIncremental, Display, "  semacompare <package>");
		UE_LOGF(LogVerseTestIncremental, Display, "                 `sema`, then each fact of the package's data definitions next to what the Legacy analyzer");
		UE_LOGF(LogVerseTestIncremental, Display, "                 found in the last `legacybuild`: same, legacy only, or queries only.");
		UE_LOGF(LogVerseTestIncremental, Display, "                 Then each line of the identifier dump next to Legacy's: same, different, not handled,");
		UE_LOGF(LogVerseTestIncremental, Display, "                 legacy only, or queries only, with a totals line of their own.");
		UE_LOGF(LogVerseTestIncremental, Display, "  read <path>    Read one file through the query based compiler.");
		UE_LOGF(LogVerseTestIncremental, Display, "  overlay [dir]  Read the project's files from dir where it has one at the same relative path.");
		UE_LOGF(LogVerseTestIncremental, Display, "                 With no argument, removes the overlay.");
		UE_LOGF(LogVerseTestIncremental, Display, "  test [-parse] <path>");
		UE_LOGF(LogVerseTestIncremental, Display, "                 Run a .versetest file, or every one under a directory, with the Legacy test runner.");
		UE_LOGF(LogVerseTestIncremental, Display, "                 Front end only. The tests compile against the packages of the open project.");
		UE_LOGF(LogVerseTestIncremental, Display, "                 With -parse, nothing is analyzed and only the asserts the parser alone decides are run.");
		UE_LOGF(LogVerseTestIncremental, Display, "  testcompare [-sema] [-idents] [-results=<file>] <path>");
		UE_LOGF(LogVerseTestIncremental, Display, "                 Run the same files as `test -parse`, with the Legacy test runner and through the queries,");
		UE_LOGF(LogVerseTestIncremental, Display, "                 and list each assert the two do not agree on.");
		UE_LOGF(LogVerseTestIncremental, Display, "                 With -sema, run them as `test` does, and also count the assert_semantic_error asserts that");
		UE_LOGF(LogVerseTestIncremental, Display, "                 pass through the queries with the glitches Legacy has. For one file, list those that do not.");
		UE_LOGF(LogVerseTestIncremental, Display, "                 With -idents, as -sema, and also compare the identifier dump of the body of each assert_valid");
		UE_LOGF(LogVerseTestIncremental, Display, "                 and assert_semantic_error the queries can build. For one file, list every line.");
		UE_LOGF(LogVerseTestIncremental, Display, "                 With -results, also write what every assert did to that file, for Scripts/TestMatrix.py.");
		UE_LOGF(LogVerseTestIncremental, Display, "  files          List the packages and source files of the last build.");
		UE_LOGF(LogVerseTestIncremental, Display, "  stats          Show one line per build so far: result and file reads.");
		UE_LOGF(LogVerseTestIncremental, Display, "  queries        Show one line per query: the counts of the last `Queries:` line, by query.");
		UE_LOGF(LogVerseTestIncremental, Display, "  help           Show this list.");
		UE_LOGF(LogVerseTestIncremental, Display, "  exit           End the session.");
	}

	uLang::TSRef<FQueryFileSystem> FileSystem;

	// Lives as long as the host, so results survive between commands.
	FQuerySession QuerySession;

	// What the session had counted when the last command that prints a `Queries:` line began
	TArray<FNamedQueryCounters> QueriesByNameBefore;

	// What BuildQuery reaches through GCurrentBuildHost
	FBuildHost BuildHost;

	// Where a relative path is looked for, in this order. Empty if not found.
	FString TestProjectsDirectory;
	FString RootDirectory;
	FString LaunchDirectory;

	// Absolute path of the open project file.
	uLang::CUTF8String ProjectFilePath;

	TArray<FBuildCommand> Builds;
	bool bDesugarFailed = false;
	bool bTestFailed = false;

	// The Legacy compiler copy's last analysis of the open project
	FLegacyBuild LegacyBuild;
	bool bLegacyBuildFailed = false;

	// What the last `sema` found of each data definition
	TArray<FSemaFact> SemaFacts;

	// The identifier dump of the last `sema`
	TArray<FPlacedIdentifier> SemaIdentifiers;

	// The modules whose names the last `sema` printed
	TArray<uLang::CUTF8String> SemaModulePaths;

	// The modules whose parts the last `sema` listed
	TArray<uLang::CUTF8String> SemaPartsPaths;
};

static void PrintUsage()
{
	UE_LOGF(LogVerseTestIncremental, Display, "Usage: VerseTestIncremental [project] [-run=\"command;command;...\"] [-dialect=BPVerse]");
	UE_LOGF(LogVerseTestIncremental, Display, "");
	UE_LOGF(LogVerseTestIncremental, Display, "With -dialect=BPVerse, every package is compiled as BPVerse.");
	UE_LOGF(LogVerseTestIncremental, Display, "With -run, the commands are executed in order and the program exits. Without it, commands are read from");
	UE_LOGF(LogVerseTestIncremental, Display, "standard input until `exit`.");
}

AUTORTFM_DISABLE int main(int ArgC, char* ArgV[])
{
	FPlatformMisc::CacheLaunchDir();

	FCommandLine::Set(*FCommandLine::BuildFromArgV(nullptr, ArgC, ArgV, nullptr));

	GPrintLogCategory = false;
	GPrintLogVerbosity = false;
	GError = FPlatformOutputDevices::GetError();

	FOutputDeviceStdOutput StdOutput;
	GLog->AddOutputDevice(&StdOutput);

	ON_SCOPE_EXIT
	{
		GLog->RemoveOutputDevice(&StdOutput);

		if (!IsEngineExitRequested())
		{
			RequestEngineExit(TEXT("VerseTestIncremental completed"));
		}
	};

	uLang::SSystemParams SystemParams = {ULANG_API_VERSION, &malloc, &realloc, &free, &uLang::DefaultAssertHandler, &uLang::DefaultLogMessage};
	uLang::Initialize(SystemParams);

	VerseLegacy::CommandLine::Init(ArgC, ArgV);

	bool bHasRunSwitch = false;
	FString Script;
	VerseLegacy::EVerseDialect Dialect = VerseLegacy::EVerseDialect::Standard;
	for (const uLang::CUTF8String& Switch : VerseLegacy::CommandLine::Get()._Switches)
	{
		uLang::CUTF8StringView Value;
		if (Switch == "help" || Switch == "?")
		{
			PrintUsage();
			return 0;
		}
		if (uLang::CmdLineUtils::ParseSwitchValue(Switch, "run", Value))
		{
			bHasRunSwitch = true;
			Script = ToFString(Value);
		}
		if (uLang::CmdLineUtils::ParseSwitchValue(Switch, "dialect", Value))
		{
			const uLang::TOptional<VerseLegacy::EVerseDialect> Parsed = VerseLegacy::ToVerseDialect(Value);
			if (!Parsed)
			{
				UE_LOGF(LogVerseTestIncremental, Display, "Unknown dialect `%ls`. Use Standard or BPVerse.", *ToFString(Value));
				return 1;
			}
			Dialect = *Parsed;
		}
	}

	BindRegisteredNessTypes();

	// The legacy compiler reads the console variable, and BuildSettingsQuery gives it to the queries. The host turns it on.
	IConsoleVariable& EnableUnions = GetEnableUnionsVariable();
	EnableUnions.Set(true);
	if (!EnableUnions.GetBool())
	{
		UE_LOGF(LogVerseTestIncremental, Display, "verse.EnableUnions is off. Only on is supported.");
		return 1;
	}

	FSession Session(Dialect);

	if (VerseLegacy::CommandLine::Get()._Tokens.Num() > 0)
	{
		if (!Session.Open(ToFString(VerseLegacy::CommandLine::Get()._Tokens[0])))
		{
			return 1;
		}
	}

	if (bHasRunSwitch)
	{
		// The exit code says whether every build and desugar succeeded.
		TArray<FString> Commands;
		Script.ParseIntoArray(Commands, TEXT(";"), /*InCullEmpty =*/true);
		for (const FString& Command : Commands)
		{
			const FString CommandText = Command.TrimStartAndEnd();
			if (CommandText.IsEmpty())
			{
				continue;
			}
			UE_LOGF(LogVerseTestIncremental, Display, "> %ls", *CommandText);
			if (!Session.Execute(CommandText))
			{
				break;
			}
		}
		return Session.HasFailure() ? 1 : 0;
	}

	UE_LOGF(LogVerseTestIncremental, Display, "VerseTestIncremental. Type `help` for the list of commands.");
	if (!Session.HasProject())
	{
		Session.PrintOpenHelp();
	}
	FString Line;
	while (ReadLine(Line))
	{
		if (!Session.Execute(Line))
		{
			break;
		}
	}
	return 0;
}

IMPLEMENT_MODULE(FDefaultModuleImpl, VerseTestIncremental)

// Routes operator new and delete to FMemory. Ness allocates with FMemory::Malloc and frees with delete.
REPLACEMENT_OPERATOR_NEW_AND_DELETE
TCHAR GInternalProjectName[64] = TEXT("VerseTestIncremental");
IMPLEMENT_FOREIGN_ENGINE_DIR()
