// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Included by LegacyVerseTestScriptCmd.cpp, inside namespace VerseLegacy, while VERSE_TEST_SCRIPT_RUNTIME is 0:
// what runs test scripts from this host.

// Ends a build after its snippets are parsed and filtered.
class CStopBeforeSemanticAnalysis : public IPreSemAnalysisInjection
{
public:
    virtual bool Ingest(const Verse::Vst::TNodeRef<Verse::Vst::Project>&, const SProgramContext&, const SBuildContext&) override
    {
        return true;
    }
};

// The packages AnalyzeAssertValidOrInvalid and ProcessTopLevelModules make of the body of an assert: the body's own, then
// one per `vpackage`. None of a project that is not an assert's.
static ::TArray<Verse::Vst::Package*> GetBodyPackages(Verse::Vst::Project& VstProject)
{
    ::TArray<Verse::Vst::Package*> Packages;
    for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : VstProject.AccessChildren())
    {
        if (!Child->IsA<Verse::Vst::Package>())
        {
            continue;
        }
        Verse::Vst::Package& Package = Child->As<Verse::Vst::Package>();
        if (!Packages.IsEmpty() || Package._Name == "InvalidPackage" || Package._Name == "ValidPackage")
        {
            Packages.Add(&Package);
        }
    }
    return Packages;
}

// The number of a snippet ProcessSnippetMacro or ProcessScriptMacro named: of `Snippet12` with the prefix `Snippet`, 12
static bool GetSnippetNumber(const CUTF8String& Path, const char* Prefix, int32& OutNumber)
{
    const int32 PrefixLength = FCStringAnsi::Strlen(Prefix);
    if (FCStringAnsi::Strncmp(Path.AsCString(), Prefix, PrefixLength) != 0 || Path.ByteLen() == PrefixLength)
    {
        return false;
    }
    for (int32 Index = PrefixLength; Index < Path.ByteLen(); ++Index)
    {
        if (!FChar::IsDigit(Path.AsCString()[Index]))
        {
            return false;
        }
    }
    OutNumber = FCStringAnsi::Atoi(Path.AsCString() + PrefixLength);
    return true;
}

// The `snippet` macro Snippet is made of states its name (`?Name:="Snippet1"`): the text of the macro before what is in it
// has the name as a string. One the runner numbered has no name there, or an empty one.
static bool IsNamedByMacro(const Verse::Vst::Snippet& Snippet)
{
    const CUTF8String* Source = GState.PathToSource.Find(GState.CurrentSourceFilePath);
    if (Source == nullptr || !Snippet.Whence().IsValid())
    {
        return false;
    }
    const STextPosition End = Snippet.GetChildCount() != 0 ? Snippet.GetChildren()[0]->Whence().GetBegin() : Snippet.Whence().GetEnd();
    const CUTF8StringView MacroHead = TextRangeToStringView(Source->ToStringView(), STextRange(Snippet.Whence().GetBegin(), End));
    return MacroHead.Contains(CUTF8String("\"%s\"", Snippet._Path.AsCString()));
}

static void ListNumberedSnippets(Verse::Vst::Node& PackageOrModule, const char* Prefix, ::TArray<::TPair<int32, Verse::Vst::Snippet*>>& OutSnippets)
{
    for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : PackageOrModule.AccessChildren())
    {
        int32 Number = 0;
        if (Child->IsA<Verse::Vst::Module>())
        {
            ListNumberedSnippets(*Child, Prefix, OutSnippets);
        }
        else if (Child->IsA<Verse::Vst::Snippet>() && GetSnippetNumber(Child->As<Verse::Vst::Snippet>()._Path, Prefix, Number)
                 && !IsNamedByMacro(Child->As<Verse::Vst::Snippet>()))
        {
            OutSnippets.Emplace(Number, &Child->As<Verse::Vst::Snippet>());
        }
    }
}

// Names the snippets of the body of an assert that have no name of their own by their order in the body, as the queries do:
// the runner counts those of the whole run, which a query of one body cannot know.
class CNameBodySnippets : public IPreSemAnalysisInjection
{
public:
    static void NameSnippets(Verse::Vst::Project& VstProject)
    {
        for (const char* Prefix : {"Snippet", "Script"})
        {
            ::TArray<::TPair<int32, Verse::Vst::Snippet*>> Snippets;
            for (Verse::Vst::Package* Package : GetBodyPackages(VstProject))
            {
                ListNumberedSnippets(*Package, Prefix, Snippets);
            }
            Snippets.Sort([](const ::TPair<int32, Verse::Vst::Snippet*>& A, const ::TPair<int32, Verse::Vst::Snippet*>& B) { return A.Key < B.Key; });
            for (int32 Index = 0; Index < Snippets.Num(); ++Index)
            {
                Snippets[Index].Value->_Path = CUTF8String("%s%d", Prefix, Index + 1);
            }
        }
    }

    virtual bool Ingest(const Verse::Vst::TNodeRef<Verse::Vst::Project>& VstProject, const SProgramContext&, const SBuildContext&) override
    {
        NameSnippets(*VstProject);
        return false;
    }
};

// Lists the places of the identifier dump of the body of an assert, before the body is desugared.
class CListBodyIdentifierPlaces : public IPreSemAnalysisInjection
{
public:
    virtual bool Ingest(const Verse::Vst::TNodeRef<Verse::Vst::Project>& VstProject, const SProgramContext&, const SBuildContext& BuildContext) override
    {
        // A body whose analysis does not reach its end has no lines
        GBodyIdentifierPlaces.Reset();
        GBodyIdentifiers.Reset();
        bGHasBodyIdentifiers = false;
        bGBodyHasErrors = false;

        // The places name the snippets they are in
        CNameBodySnippets::NameSnippets(*VstProject);
        for (const Verse::Vst::Package* Package : GetBodyPackages(*VstProject))
        {
            SBodyPackagePlaces& Places = GBodyIdentifierPlaces.AddDefaulted_GetRef();
            Places.Package = Package;
            ListLegacyIdentifierPlaces(*Package, BuildContext._Params._Dialect, Places.Places);
        }
        return false;
    }
};

// Lists the identifier dump of the body of an assert once it is analyzed, with errors or without
class CListBodyIdentifiers : public IIntraSemAnalysisInjection
{
public:
    virtual bool Ingest(const SIntraSemInjectArgs& Args, const SProgramContext&, const SBuildContext& BuildContext) override
    {
        if (Args._InjectionPass != ESemanticPass::SemanticPass__MaxValid || GBodyIdentifierPlaces.IsEmpty())
        {
            return false;
        }

        // Each package of the body, by the Vst it is made of: two can have one name
        const CSemanticProgram& Program = *Args._Program;
        GBodyIdentifiers.Reset();
        for (const CAstCompilationUnit* CompilationUnit : Program._AstProject->OrderedCompilationUnits())
        {
            for (const CAstPackage* Package : CompilationUnit->Packages())
            {
                const SBodyPackagePlaces* Places = GBodyIdentifierPlaces.FindByPredicate(
                    [Package](const SBodyPackagePlaces& Other) { return Other.Package == Package->GetMappedVstNode(); });
                if (Places == nullptr)
                {
                    continue;
                }

                ::TArray<FLegacySnippetIdentifiers> Snippets;
                ListLegacyIdentifiers(Program, *Package, Places->Places, Snippets);
                for (FLegacySnippetIdentifiers& Snippet : Snippets)
                {
                    GBodyIdentifiers.Append(::MoveTemp(Snippet.Lines));
                }
            }
        }
        bGHasBodyIdentifiers = true;
        bGBodyHasErrors = BuildContext._Diagnostics->HasErrors();
        return false;
    }

    virtual bool RunsWithErrors() const override
    {
        return true;
    }
};

// Builds the environment's packages and one test script, front end only. The static asserts run during the
// build, from CTestScriptVstFilter. The methods made from the evaluation asserts are analyzed and not called.
// If GParseOnly, the build ends after parsing.
static void RunTestScriptStatic(const TSRef<CSourceProject>& Environment,
                                const CUTF8String& SourceFilePath,
                                ::TArray<FTestScriptResult>* OutResults)
{
    VerboseLog(ELogVerbosity::Display, CUTF8String("Begin testing %s", SourceFilePath.AsCString()).AsCString());

    FString SourceTextAsFString;
    if (!FFileHelper::LoadFileToString(SourceTextAsFString, StringCast<TCHAR>(SourceFilePath.AsCString()).Get()))
    {
        AlwaysLog(ELogVerbosity::Error,
                  CUTF8String("Failed to open file '%s'.", SourceFilePath.AsCString()).AsCString());
        ++GState.NumErrors;
        return;
    }
    CUTF8String SourceText = FULangConversionUtils::FStringToULangStr(SourceTextAsFString);
    GState.PathToSource.Empty();
    GState.PathToSource[SourceFilePath] = SourceText;
    GState.CurrentSourceFilePath = SourceFilePath;
    GState.Asserts.Reset();
    FTestScriptResult ScriptResult;
    ScriptResult.Path = SourceFilePath;
    GScriptResult = &ScriptResult;
    ON_SCOPE_EXIT
    {
        GScriptResult = nullptr;
        GState.CurrentSourceFilePath.Reset();
        GState.PathToSource.Empty();
        GState.ScriptPackageNames.Reset();
    };

    // The script's own package, which depends on every package of the environment.
    const TSRef<CSourceProject> Project = TSRef<CSourceProject>::New(*Environment);
    CSourcePackage::SSettings Settings;
    Settings._VersePath = DefaultVersePath;
    Settings._VerseScope = DefaultVerseScope;
    Settings._VerseVersion = Verse::Version::LatestUnstable;
    Settings._bAllowExperimental = bDefaultAllowExperimental;
    for (const CSourceProject::SPackage& Package : Project->_Packages)
    {
        Settings._DependencyPackages.Add(Package._Package->GetName());
    }
    const TSRef<CSourceDataPackage> ScriptPackage = TSRef<CSourceDataPackage>::New(
        ISolIdeDataSource::DefaultDataSourceName, FilePathUtils::GetDirectory(SourceFilePath), Settings);
    Project->_Packages.Add({._Package = ScriptPackage});
    Project->AddSnippet(TSRef<CSourceDataSnippet>::New(CUTF8String(SourceFilePath), Move(SourceText)),
                        ISolIdeDataSource::DefaultDataSourceName,
                        DefaultVersePath);

    SBuildManagerParams BuildManagerParams;
    const TSRef<CProgramBuildManager> PBM = TSRef<CProgramBuildManager>::New(BuildManagerParams);
    PBM->SetPathToSource(&GState.PathToSource);
    PBM->EnableVstReuse();

    SBuildContext BuildContext;
    BuildContext._Params._Dialect = GState.Dialect;
    BuildContext._Params._bSemanticAnalysisOnly = true;
    BuildContext._Params._bVerbose = GState.bVerbose;
    BuildContext._Params._MaxNumPersistentVars = GState.MaxNumPersistentVars; // Tested in weak_map.versetest
    if (GParseOnly)
    {
        BuildContext._AddedInjections._PreSemAnalysisInjections.Add(TSRef<CStopBeforeSemanticAnalysis>::New());
    }
    PBM->BuildProject(*Project, BuildContext);

    for (const TSRef<SGlitch>& Glitch : BuildContext._Diagnostics->GetGlitches())
    {
        ReportGlitch(Glitch);
        ScriptResult.Glitches.Add(MakeGlitchRecord(*Glitch));
    }
    if (BuildContext._Diagnostics->HasErrors())
    {
        ReportError(STextRange{}, CUTF8String("Failed to compile: %s", SourceFilePath.AsCString()).AsCString());
        ++GState.NumErrors;
    }

    if (OutResults != nullptr)
    {
        OutResults->Add(::MoveTemp(ScriptResult));
    }
}

bool RunTestScripts(const CUTF8String& EnvironmentProjectPath,
                    const CUTF8String& FileOrDirectoryPath,
                    bool bVerbose,
                    bool bParseOnly,
                    bool bIdentifiers,
                    ::TArray<FTestScriptResult>* OutResults)
{
    GParseOnly = bParseOnly;
    const UE::VerseTestScript::FOptions Options;
    GOptions = &Options;
    ON_SCOPE_EXIT
    {
        GOptions = nullptr;
    };
    GState = SState();
    GState.bVerbose = bVerbose;
    GState.bTraceTests = false;
    GState.bAmalgamateDigests = false;
    GState.bStopAfterSemanticAnalysis = false;
    GState.bQualifyIdentifiers = false;
    GState.bPrintQualifiedCode = false;

    // The tests are written with map removal on. The engine's console variable is not in this program.
    IConsoleVariable* EnableMapRemoval = IConsoleManager::Get().FindConsoleVariable(TEXT("verse.EnableMapRemoval"));
    if (!EnableMapRemoval)
    {
        EnableMapRemoval = IConsoleManager::Get().RegisterConsoleVariable(
            TEXT("verse.EnableMapRemoval"), false, TEXT("Whether `set M[K] : false` removes a key from a map."));
    }
    const bool bMapRemovalWasEnabled = EnableMapRemoval->GetBool();
    EnableMapRemoval->Set(true);
    ON_SCOPE_EXIT
    {
        EnableMapRemoval->Set(bMapRemovalWasEnabled);
    };

    // The same for unions, which the mainline runner turns on when it targets the Verse VM.
    IConsoleVariable* EnableUnions = IConsoleManager::Get().FindConsoleVariable(TEXT("verse.EnableUnions"));
    if (!EnableUnions)
    {
        EnableUnions = IConsoleManager::Get().RegisterConsoleVariable(
            TEXT("verse.EnableUnions"), false, TEXT("Whether the union macro is available to every Verse program."));
    }
    const bool bUnionsWereEnabled = EnableUnions->GetBool();
    EnableUnions->Set(true);
    ON_SCOPE_EXIT
    {
        EnableUnions->Set(bUnionsWereEnabled);
    };

    // The same for reactive programming: live variables and the `await`, `when`, `upon` and `batch` macros.
    IConsoleVariable* EnableReactiveProgramming = IConsoleManager::Get().FindConsoleVariable(TEXT("verse.EnableReactiveProgramming"));
    if (!EnableReactiveProgramming)
    {
        EnableReactiveProgramming = IConsoleManager::Get().RegisterConsoleVariable(
            TEXT("verse.EnableReactiveProgramming"), false, TEXT("Whether reactive programming is available to every Verse program."));
    }
    const bool bReactiveProgrammingWasEnabled = EnableReactiveProgramming->GetBool();
    EnableReactiveProgramming->Set(true);
    ON_SCOPE_EXIT
    {
        EnableReactiveProgramming->Set(bReactiveProgrammingWasEnabled);
    };

    // The asserts make their own build managers, which take their passes from the registered features.
    TModularFeatureRegHandle<CParserPass> ParserRegistration;
    TModularFeatureRegHandle<CSemanticAnalyzerPass> SemanticAnalyzerRegistration;
    TModularFeatureRegHandle<CIrGeneratorPass> IrGeneratorRegistration;
    TModularFeatureRegHandle<CTestScriptVstFilter> TestScriptVstFilterRegistration(/*bPrintVst =*/false);
    TModularFeatureRegHandle<CValidateLociVstFilter> ValidateLociVstFilterRegistration;
    TModularFeatureRegHandle<CValidateExpressionTypesFilter> ValidateExpressionTypesFilterRegistration;
    TModularFeatureRegHandle<CDeprecatedUsageTelemetryInjection> DeprecatedUsageTelemetryRegistration;
    ::TOptional<TModularFeatureRegHandle<CNameBodySnippets>> NameBodySnippetsRegistration;
    ::TOptional<TModularFeatureRegHandle<CListBodyIdentifierPlaces>> ListBodyIdentifierPlacesRegistration;
    ::TOptional<TModularFeatureRegHandle<CListBodyIdentifiers>> ListBodyIdentifiersRegistration;
    if (OutResults != nullptr)
    {
        // What is compared with the queries names its snippet
        NameBodySnippetsRegistration.Emplace();
    }
    if (bIdentifiers)
    {
        ListBodyIdentifierPlacesRegistration.Emplace();
        ListBodyIdentifiersRegistration.Emplace();
    }

    const TSRef<CDiagnostics> ProjectDiagnostics = TSRef<CDiagnostics>::New();
    const TSRef<CSourceProject> Environment =
        TSRef<CSourceFileProject>::New(EnvironmentProjectPath, TSRef<CFileSystem>::New(), ProjectDiagnostics);
    for (const TSRef<SGlitch>& Glitch : ProjectDiagnostics->GetGlitches())
    {
        ReportGlitch(Glitch);
    }
    if (ProjectDiagnostics->HasErrors())
    {
        return false;
    }

    const TArray<CUTF8String> SourceFilePaths = EnumerateTestScripts(FileOrDirectoryPath);
    size_t NumAssertsNotExecuted = 0;
    for (const CUTF8String& SourceFilePath : SourceFilePaths)
    {
        RunTestScriptStatic(Environment, SourceFilePath, OutResults);
        NumAssertsNotExecuted += GState.Asserts.Num();
    }

    AlwaysLog("Processed commands%s:\n"
              "  %zu assert_valid\n"
              "  %zu assert_valid_syntax\n"
              "  %zu assert_syntax_error\n"
              "  %zu assert_semantic_error\n"
              "  %zu assert_ir_error\n"
              "  %zu assert_roundtrip\n"
              "  %zu asserts analyzed and not executed\n"
              "  %zu commands not run\n"
              "  from %d files, %zu errors.",
              bParseOnly ? ", parsing only" : "",
              GState.NumAssertValidCommands,
              GState.NumAssertValidSyntaxCommands,
              GState.NumAssertSyntaxErrorCommands,
              GState.NumAssertSemanticErrorCommands,
              GState.NumAssertIrErrorCommands,
              GState.NumAssertRoundtripCommands,
              NumAssertsNotExecuted,
              GState.NumNotRunCommands,
              SourceFilePaths.Num(),
              GState.NumErrors);
    return GState.NumErrors == 0;
}
