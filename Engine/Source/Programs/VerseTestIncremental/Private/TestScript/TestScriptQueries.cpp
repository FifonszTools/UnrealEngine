// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestScript/TestScriptQueries.h"

#include "Compiler/DeclarationQueries.h"
#include "Compiler/FilterQueries.h"
#include "Compiler/IdentifierQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ProjectQueries.h"
#include "Compiler/ScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Memory/MemoryView.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/TextRange.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "uLang/Common/Text/UTF8StringView.h"
#include "Compiler/Legacy/CompilerPasses/CompilerTypes.h"
#include "Compiler/Legacy/CompilerPasses/VerseDialect.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"
#include "Compiler/Legacy/Syntax/VstNode.h"
#include "Compiler/Legacy/Syntax/VstPrint.h"
#include "Compiler/Legacy/Syntax/vsyntax_types.h"

#include <cstdlib>

// 1 - initial version
// 2 - takes the clause as a node ref
static constexpr uint32 GTestAssertTextQueryVersion = 2;

// 1 - initial version
// 2 - outputs the scope of the body in place of the Verse path of its package
// 3 - the package of the body has no digest: FDesugaredPackage has no field for one
static constexpr uint32 GTestAssertBodyQueryVersion = 3;

// 1 - initial version
// 2 - the Vst of the body is saved with the ids of its nodes
// 3 - takes the macro as a node ref, and the body has a handle per top-level node
// 4 - the glitches are those of the body's snippet with its scope
static constexpr uint32 GTestSemanticAssertQueryVersion = 4;

// 1 - initial version
// 2 - filters the script for the Verse VM
// 3 - given an environment, runs each assert_semantic_error whose body has no package macro
// 4 - reads the script a top-level node at a time
// 5 - with bIdentifiers, the identifier dump of the body of each assert_valid and assert_semantic_error
// 6 - a body has bHasErrors, which only the Legacy runner sets
// 7 - the dump of a body has that of each member of a `module{..}` body, and no line has the reason `module body`
static constexpr uint32 GTestScriptQueryVersion = 7;

static void RegisterTestScriptQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&TestAssertTextQuery, "TestAssertTextQuery")
		.AddVersion(GTestAssertTextQueryVersion);

	Session.RegisterQuery(&TestAssertBodyQuery, "TestAssertBodyQuery")
		.AddVersion(GTestAssertBodyQueryVersion);

	Session.RegisterQuery(&TestSemanticAssertQuery, "TestSemanticAssertQuery")
		.AddVersion(GTestSemanticAssertQueryVersion);

	Session.RegisterQuery(&TestScriptQuery, "TestScriptQuery")
		.AddVersion(GTestScriptQueryVersion);
}
static const FQueryRegistrar GTestScriptQueriesRegistrar(&RegisterTestScriptQueries);

static bool HoldsOnlyStrings(const VerseLegacy::Verse::Vst::Clause& Clause)
{
	for (const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Child : Clause.GetChildren())
	{
		if (!Child->IsA<VerseLegacy::Verse::Vst::StringLiteral>())
		{
			return false;
		}
	}
	return true;
}

void TestAssertTextQuery(IQueryContext& Context, FOutputHandleUntyped OutHandle, SVstNodeRef ClauseRef)
{
	using namespace VerseLegacy::Verse::Vst;

	const Node* ClauseNode = ClauseRef.Get();
	if (ClauseNode == nullptr || !ClauseNode->IsA<Clause>() || !HoldsOnlyStrings(ClauseNode->As<Clause>()))
	{
		OutHandle.FinalizeEmpty();
		return;
	}

	TArray64<uint8> Bytes;
	for (const TNodeRef<Node>& Child : ClauseNode->GetChildren())
	{
		const uLang::CUTF8String& Value = Child->As<StringLiteral>().GetStringValue();
		Bytes.Append(reinterpret_cast<const uint8*>(Value.AsCString()), static_cast<int64>(Value.ByteLen()));
	}
	OutHandle.FinalizeBytes(MoveTemp(Bytes));
}

// The codes an error assert names in its parentheses
struct FExpectedCodes
{
	// `_`: any glitches at all
	bool bAny = false;
	TArray<uint16> Codes;
};

static bool IsCodesWildcard(const VerseLegacy::Verse::Vst::Node& CodeNode)
{
	if (!CodeNode.IsA<VerseLegacy::Verse::Vst::Identifier>())
	{
		return false;
	}
	const VerseLegacy::Verse::Vst::Identifier& Identifier = CodeNode.As<VerseLegacy::Verse::Vst::Identifier>();
	return !Identifier.IsQualified() && Identifier.GetSourceText() == "_";
}

// False for a list the Legacy runner rejects
static bool ReadExpectedCodes(const VerseLegacy::Verse::Vst::Clause& CodesClause, FExpectedCodes& OutExpected)
{
	using namespace VerseLegacy::Verse::Vst;

	if (CodesClause.GetChildCount() == 0)
	{
		return false;
	}
	if (CodesClause.GetChildCount() == 1 && IsCodesWildcard(*CodesClause.GetChildren()[0]))
	{
		OutExpected.bAny = true;
		return true;
	}

	for (const TNodeRef<Node>& CodeNode : CodesClause.GetChildren())
	{
		if (!CodeNode->IsA<IntLiteral>())
		{
			return false;
		}
		const uLang::CUTF8String& Digits = CodeNode->As<IntLiteral>().GetStringValue();
		char* End = nullptr;
		const long long Value = ::strtoll(Digits.AsCString(), &End, 0);
		if (Value < 0 || Value > MAX_uint16 || End - Digits.AsCString() != Digits.ByteLen())
		{
			return false;
		}
		OutExpected.Codes.Add(static_cast<uint16>(Value));
	}
	return true;
}

// What parsing the strings of TextClause reports. The text is a snippet of its own, parsed as the Legacy runner does: without a package.
// TextClause is a node of Member.
static TArray<FGlitchRecord> ParseAssertText(IQueryContext& Context, const TQueryHandle<FParsedMember>& Member, const VerseLegacy::Verse::Vst::Clause& TextClause, const uLang::CUTF8String& Path)
{
	const TQueryHandleUntyped Text = Context.Execute(TestAssertTextQuery, SVstNodeRef{Member, Member.Get()->Vst.GetId(TextClause)});
	const FParseSettings Settings{VerseLegacy::Verse::Version::Default, VerseLegacy::VerseFN::UploadedAtFNVersion::Latest};
	return Context.Execute(ParseSnippetQuery, Text, Path, Settings).Get()->Glitches;
}

// A package every assert's package depends on, as _BuiltInPackageNames of the legacy build context
static bool IsBuiltInPackage(const uLang::CUTF8String& Name)
{
	return Name == "Solaris/VerseNative";
}

// As AnalyzeAssertValidOrInvalid of the Legacy runner makes the project it analyzes
void TestAssertBodyQuery(IQueryContext& Context, TOutputHandle<FTestAssertBody> OutHandle, SVstNodeRef MacroRef, TQueryHandle<FDesugaredProject> Environment, bool bDependsOnLibrary)
{
	using namespace VerseLegacy::Verse::Vst;

	// As DefaultVersePath of the Legacy runner
	const uLang::CUTF8String VersePath("/Verse.org/VerseTests");
	const FParseSettings ParseSettings{VerseLegacy::Verse::Version::LatestUnstable, VerseLegacy::VerseFN::UploadedAtFNVersion::Latest};

	// The body as a snippet at the script's path. A copy, as the script belongs to its handle.
	const Macro& MacroNode = MacroRef.Get()->As<Macro>();
	const char* Prefix = MacroNode.GetName()->As<Identifier>().GetSourceText() == "assert_valid" ? "Valid" : "Invalid";
	const TNodeRef<Snippet> BodySnippet = TNodeRef<Snippet>::New(MacroRef.Member.Get()->Vst.Root->_Path);
	Node::TransferChildren(MacroNode.GetClause(MacroNode.GetChildCount() - 2)->CloneNode(), BodySnippet);

	const TOutputHandle<FParsedSnippet> BodyHandle = Context.CreateHandle<FParsedSnippet>();
	BodyHandle.Finalize(SplitSnippet(Context, BodySnippet));
	const TQueryHandle<FDesugaredSnippet> Desugared = Context.Execute(DesugarSnippetQuery, TQueryHandle<FParsedSnippet>(BodyHandle), ParseSettings);

	FDesugaredModule Module;
	Module.Snippets.Add(Desugared);
	const TOutputHandle<FDesugaredModule> ModuleHandle = Context.CreateHandle<FDesugaredModule>();
	ModuleHandle.Finalize(MoveTemp(Module));

	FPackageSettings Settings;
	Settings.Name = uLang::CUTF8String("%sPackage", Prefix);
	Settings.Settings._VersePath = VersePath;
	Settings.Settings._VerseScope = VerseLegacy::EVerseScope::InternalAPI;
	Settings.Settings._VerseVersion = ParseSettings.VerseVersion;
	Settings.Settings._VniDestDir = uLang::CUTF8String("AssertCppModule");
	Settings.Settings._bAllowExperimental = true;

	// The packages of the environment the body can use, in their units, then the body's
	FDesugaredProject Project;
	Project.Name = uLang::CUTF8String("%sProject", Prefix);
	FCompilationUnitPackage UnitPackage;
	FPackageDialect Dialect;
	for (const TQueryHandle<FCompilationUnit>& UnitHandle : Environment.Get()->CompilationUnits)
	{
		const FCompilationUnit* Unit = UnitHandle.Get();
		FCompilationUnit Kept;
		for (const FCompilationUnitPackage& Dependency : Unit->Packages)
		{
			const FDesugaredPackage* Package = Dependency.Package.Get();
			const uLang::CUTF8String& Name = Package->Settings.Get()->Name;
			if (!bDependsOnLibrary && !IsBuiltInPackage(Name))
			{
				continue;
			}

			Kept.Packages.Add(Dependency);
			Settings.Settings._DependencyPackages.Add(Name);
			UnitPackage.Dependencies.Add(Dependency.Package);
			if (Package->Dialect.Get()->Dialect == VerseLegacy::EVerseDialect::BPVerse)
			{
				Dialect.Dialect = VerseLegacy::EVerseDialect::BPVerse;
			}
		}

		if (Kept.Packages.Num() == Unit->Packages.Num())
		{
			Project.CompilationUnits.Add(UnitHandle);
		}
		else if (!Kept.Packages.IsEmpty())
		{
			const TOutputHandle<FCompilationUnit> KeptHandle = Context.CreateHandle<FCompilationUnit>();
			KeptHandle.Finalize(MoveTemp(Kept));
			Project.CompilationUnits.Add(KeptHandle);
		}
	}

	const TOutputHandle<FPackageSettings> SettingsHandle = Context.CreateHandle<FPackageSettings>();
	SettingsHandle.Finalize(MoveTemp(Settings));
	const TOutputHandle<FPackageDialect> DialectHandle = Context.CreateHandle<FPackageDialect>();
	DialectHandle.Finalize(MoveTemp(Dialect));

	FDesugaredPackage Package;
	Package.Settings = SettingsHandle;
	Package.Dialect = DialectHandle;
	Package.EffectiveVerseVersion = ParseSettings.VerseVersion;
	Package.UploadedAtFNVersion = ParseSettings.UploadedAtFNVersion;
	Package.RootModule = ModuleHandle;
	const TOutputHandle<FDesugaredPackage> PackageHandle = Context.CreateHandle<FDesugaredPackage>();
	PackageHandle.Finalize(MoveTemp(Package));

	FCompilationUnit BodyUnit;
	UnitPackage.Package = PackageHandle;
	BodyUnit.Packages.Add(MoveTemp(UnitPackage));
	const TOutputHandle<FCompilationUnit> BodyUnitHandle = Context.CreateHandle<FCompilationUnit>();
	BodyUnitHandle.Finalize(MoveTemp(BodyUnit));
	Project.CompilationUnits.Add(BodyUnitHandle);

	const TOutputHandle<FDesugaredProject> ProjectHandle = Context.CreateHandle<FDesugaredProject>();
	ProjectHandle.Finalize(MoveTemp(Project));

	const TQueryHandle<FScope> BodyScope = Context.Execute(ScopeQuery, MakeSnippetScopeKey(ProjectHandle, PackageHandle, VersePath, Desugared));

	OutHandle.Finalize(FTestAssertBody{ProjectHandle, Desugared, BodyScope});
}

void TestSemanticAssertQuery(IQueryContext& Context, TOutputHandle<FSnippetGlitches> OutHandle, SVstNodeRef MacroRef, TQueryHandle<FDesugaredProject> Environment, bool bDependsOnLibrary)
{
	const FTestAssertBody& Body = *Context.Execute(TestAssertBodyQuery, MacroRef, Environment, bDependsOnLibrary).Get();
	OutHandle.FinalizeForward(Context.Execute(SnippetGlitchesQuery, Body.Snippet, TLazyQueryHandle<FScope>(Body.Scope)));
}

// The identifier dump of each top-level member of the body of the assert at MacroRef, and of each member of a `module{..}` in it
static void AddBodyIdentifiers(IQueryContext& Context, FTestScriptResult& Result, const uLang::CUTF8String& MacroName, const VerseLegacy::Verse::Vst::Macro& MacroNode,
	const SVstNodeRef& MacroRef, const TQueryHandle<FDesugaredProject>& Environment, bool bDependsOnLibrary)
{
	FTestBodyIdentifiers& Identifiers = Result.Bodies.AddDefaulted_GetRef();
	Identifiers.Macro = MacroName;
	Identifiers.Row = MacroNode.Whence().BeginRow();
	Identifiers.Column = MacroNode.Whence().BeginColumn();

	const FTestAssertBody& Body = *Context.Execute(TestAssertBodyQuery, MacroRef, Environment, bDependsOnLibrary).Get();
	for (const TQueryHandle<FDefinition>& Declaration : GetDeclarationsWithBodies(Context, Context.Execute(SnippetDeclarationsQuery, Body.Snippet, TLazyQueryHandle<FScope>(Body.Scope))))
	{
		Identifiers.Lines.Append(Context.Execute(IdentifierDumpQuery, Body.Project, Declaration).Get()->Lines);
	}
}

// The body has a macro the Legacy runner makes a package, module or snippet of
static bool HasPackageMacro(const VerseLegacy::Verse::Vst::Clause& Body)
{
	using namespace VerseLegacy::Verse::Vst;

	for (const TNodeRef<Node>& Child : Body.GetChildren())
	{
		if (!Child->IsA<Macro>())
		{
			continue;
		}
		const Identifier* Name = Child->As<Macro>().GetName()->AsNullable<Identifier>();
		if (Name != nullptr && !Name->IsQualified())
		{
			const uLang::CUTF8String& Text = Name->GetSourceText();
			if (Text == "vpackage" || Text == "vmodule" || Text == "snippet" || Text == "script")
			{
				return true;
			}
		}
	}
	return false;
}

// The macro's name has the attribute `<depends_on_library>`
static bool DependsOnLibrary(const VerseLegacy::Verse::Vst::Identifier& MacroName)
{
	using namespace VerseLegacy::Verse::Vst;

	if (!MacroName.GetAux())
	{
		return false;
	}
	for (const TNodeRef<Node>& Child : MacroName.GetAux()->GetChildren())
	{
		const Identifier* Attribute = Child->GetChildCount() == 1 ? Child->GetChildren()[0]->AsNullable<Identifier>() : nullptr;
		if (Attribute != nullptr && Attribute->GetSourceText() == "depends_on_library")
		{
			return true;
		}
	}
	return false;
}

// The source text of a clause, as ClauseToStringView of the Legacy runner
static uLang::CUTF8StringView GetClauseText(const uLang::CUTF8StringView& Source, const VerseLegacy::Verse::Vst::Clause& Clause, bool& bOutBraced)
{
	uLang::CUTF8StringView Text = VerseLegacy::TextRangeToStringView(Source, Clause.Whence());

	bOutBraced = Text.StartsWith("{") && Text.EndsWith("}");
	if (bOutBraced)
	{
		Text = Text.SubView(1, Text.ByteLen() - 2);
	}
	else if (Text.StartsWith(":"))
	{
		Text = Text.SubViewTrimBegin(1);
	}

	if (Text.StartsWith("\r\n"))
	{
		Text = Text.SubViewTrimBegin(2);
	}
	else if (Text.StartsWith("\n"))
	{
		Text = Text.SubViewTrimBegin(1);
	}
	return Text;
}

static uLang::CUTF8String WithUnixLineEndings(const uLang::CUTF8StringView& Text)
{
	uLang::CUTF8StringBuilder Builder;
	const uLang::UTF8Char* Data = Text.Data();
	const int32 Num = Text.ByteLen();
	int32 Begin = 0;
	for (int32 Index = 0; Index + 1 < Num; ++Index)
	{
		if (Data[Index] == '\r' && Data[Index + 1] == '\n')
		{
			Builder.Append(Text.SubView(Begin, Index - Begin));
			Begin = Index + 1;
		}
	}
	Builder.Append(Text.SubView(Begin, Num - Begin));
	return Builder.MoveToString();
}

static FTestAssertResult& AddAssert(FTestScriptResult& Result, const uLang::CUTF8String& MacroName, const VerseLegacy::Verse::Vst::Macro& MacroNode)
{
	FTestAssertResult& Assert = Result.Asserts.AddDefaulted_GetRef();
	Assert.Macro = MacroName;
	Assert.Row = MacroNode.Whence().BeginRow();
	Assert.Column = MacroNode.Whence().BeginColumn();
	return Assert;
}

void TestScriptQuery(IQueryContext& Context, TOutputHandle<FTestScriptResult> OutHandle, uLang::CUTF8String Path, TLazyQueryHandle<FDesugaredProject> Environment, bool bIdentifiers)
{
	using namespace VerseLegacy::Verse::Vst;

	FTestScriptResult Result;
	Result.Path = Path;

	// The script is parsed as a snippet of the package the Legacy runner makes for it: newest version, not user code,
	// so filtered, for the Verse VM.
	const TQueryHandleUntyped Text = Context.ReadFile(Path);
	const FParseSettings ScriptSettings{VerseLegacy::Verse::Version::LatestUnstable, VerseLegacy::VerseFN::UploadedAtFNVersion::Latest};
	const FVstFilterSettings FilterSettings;
	const TQueryHandle<FParsedSnippet> Script = Context.Execute(FilterSnippetQuery, Context.Execute(ParseSnippetQuery, Text, Path, ScriptSettings), FilterSettings);
	const FParsedSnippet* Parsed = Script.Get();
	Result.Glitches = Parsed->Glitches;

	if (Parsed->HasErrors())
	{
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	// The positions in the Vst count from after the byte order mark
	FMemoryView Bytes = Text.GetBytes();
	const uint8* Data = static_cast<const uint8*>(Bytes.GetData());
	if (Bytes.GetSize() >= 3 && Data[0] == 0xef && Data[1] == 0xbb && Data[2] == 0xbf)
	{
		Bytes = Bytes.RightChop(3);
	}
	const uLang::CUTF8StringView Source(static_cast<const char*>(Bytes.GetData()), static_cast<size_t>(Bytes.GetSize()));

	for (const FParsedSnippetMember& Member : Parsed->Members)
	{
		if (Member.bComment)
		{
			continue;
		}

		const SVstSnippet& MemberVst = Member.Member.Get()->Vst;
		const TNodeRef<Node>& TopLevelNode = MemberVst.Root->GetChildren()[0];
		if (!TopLevelNode->IsA<Macro>())
		{
			continue;
		}
		const Macro& MacroNode = TopLevelNode->As<Macro>();
		const Identifier* MacroIdentifier = MacroNode.GetName()->AsNullable<Identifier>();
		if (MacroIdentifier == nullptr)
		{
			continue;
		}
		const uLang::CUTF8String& MacroName = MacroIdentifier->GetSourceText();

		// A macro of another shape is an error of the script, which the Legacy runner reports and does not run.
		if (MacroName == "assert_valid_syntax")
		{
			if (MacroNode.GetChildCount() == 2 && MacroNode.GetClause(0)->GetChildCount() != 0 && HoldsOnlyStrings(*MacroNode.GetClause(0)))
			{
				FTestAssertResult& Assert = AddAssert(Result, MacroName, MacroNode);
				Assert.Glitches = ParseAssertText(Context, Member.Member, *MacroNode.GetClause(0), Path);
				Assert.bPassed = Assert.Glitches.IsEmpty();
			}
		}
		else if (MacroName == "assert_syntax_error")
		{
			FExpectedCodes Expected;
			if (MacroNode.GetChildCount() == 3
				&& MacroNode.GetClause(0)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_of
				&& MacroNode.GetClause(1)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_none
				&& MacroNode.GetClause(1)->GetChildCount() != 0
				&& ReadExpectedCodes(*MacroNode.GetClause(0), Expected)
				&& HoldsOnlyStrings(*MacroNode.GetClause(1)))
			{
				FTestAssertResult& Assert = AddAssert(Result, MacroName, MacroNode);
				Assert.Glitches = ParseAssertText(Context, Member.Member, *MacroNode.GetClause(1), Path);

				TArray<uint16> Codes;
				for (const FGlitchRecord& Glitch : Assert.Glitches)
				{
					Codes.Add(VerseLegacy::GetDiagnosticInfo(static_cast<VerseLegacy::EDiagnostic>(Glitch.Id)).ReferenceCode);
				}
				Assert.bPassed = Expected.bAny ? !Codes.IsEmpty() : Codes == Expected.Codes;
			}
		}
		else if (MacroName == "assert_roundtrip")
		{
			const bool bSameText = MacroNode.GetChildCount() == 2
				&& MacroNode.GetClause(0)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_none;
			const bool bGivenText = MacroNode.GetChildCount() == 3
				&& MacroNode.GetClause(0)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_of
				&& MacroNode.GetClause(1)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_none;
			if (bSameText || bGivenText)
			{
				bool bBraced = false;
				bool bExpectedBraced = false;
				const uLang::CUTF8StringView ClauseText = GetClauseText(Source, *MacroNode.GetClause(0), bBraced);
				const uLang::CUTF8StringView ExpectedText = bGivenText ? GetClauseText(Source, *MacroNode.GetClause(1), bExpectedBraced) : ClauseText;

				// A copy, as the snippet belongs to its handle. The macro is not printed, so neither are the newlines before its first child.
				const TNodeRef<Clause> PrintedClause = MacroNode.GetClause(0)->CloneNode().As<Clause>();
				if (PrintedClause->GetChildCount() != 0)
				{
					PrintedClause->AccessChildren()[0]->SetNumNewLinesBefore(0);
				}

				const uLang::CUTF8String Printed = WithUnixLineEndings(VerseLegacy::Verse::PrettyPrintClause(PrintedClause, 0, bBraced ? "; " : ""));
				const uLang::CUTF8String Expected = WithUnixLineEndings(ExpectedText);
				if (Printed != Expected)
				{
					// The Legacy runner reports it on the script
					Result.Glitches.Add(MakeGlitchRecord(VerseLegacy::SGlitch(
						VerseLegacy::SGlitchResult(VerseLegacy::EDiagnostic::ErrSemantic_Internal, uLang::CUTF8String("assert_roundtrip produced:\n'%s'\nbut expected:\n'%s'", Printed.AsCString(), Expected.AsCString())),
						VerseLegacy::SGlitchLocus(&MacroNode))));
				}

				FTestAssertResult& Assert = AddAssert(Result, MacroName, MacroNode);
				Assert.Printed = Printed;
				Assert.bPassed = Printed == Expected;
			}
		}
		else if (MacroName == "assert_semantic_error" && !Environment.IsNullOrEmpty())
		{
			FExpectedCodes Expected;
			if (MacroNode.GetChildCount() == 3
				&& MacroNode.GetClause(0)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_of
				&& MacroNode.GetClause(1)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_none
				&& MacroNode.GetClause(1)->GetChildCount() != 0
				&& ReadExpectedCodes(*MacroNode.GetClause(0), Expected)
				&& !HasPackageMacro(*MacroNode.GetClause(1)))
			{
				const SVstNodeRef MacroRef{Member.Member, MemberVst.GetId(MacroNode)};

				FTestAssertResult& Assert = AddAssert(Result, MacroName, MacroNode);
				Assert.Glitches = Context.Execute(TestSemanticAssertQuery, MacroRef, TQueryHandle<FDesugaredProject>(Environment), DependsOnLibrary(*MacroIdentifier)).Get()->Glitches;

				// In no order: the queries do not report in the order of the Legacy analyzer
				TArray<uint16> Codes;
				for (const FGlitchRecord& Glitch : Assert.Glitches)
				{
					Codes.Add(VerseLegacy::GetDiagnosticInfo(static_cast<VerseLegacy::EDiagnostic>(Glitch.Id)).ReferenceCode);
				}
				Codes.Sort();
				Expected.Codes.Sort();
				Assert.bPassed = Expected.bAny ? !Codes.IsEmpty() : Codes == Expected.Codes;

				if (bIdentifiers)
				{
					AddBodyIdentifiers(Context, Result, MacroName, MacroNode, MacroRef, TQueryHandle<FDesugaredProject>(Environment), DependsOnLibrary(*MacroIdentifier));
				}
			}
		}
		else if (MacroName == "assert_valid" && bIdentifiers && !Environment.IsNullOrEmpty())
		{
			// TODO: run the assert. Its body is built for the identifier dump alone.
			// TODO: an assert_valid with arguments, of which CurrentFNVersion changes what is available (ProcessAssertValid)
			if (MacroNode.GetChildCount() == 2
				&& MacroNode.GetClause(0)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_none
				&& MacroNode.GetClause(0)->GetChildCount() != 0
				&& !HasPackageMacro(*MacroNode.GetClause(0)))
			{
				const SVstNodeRef MacroRef{Member.Member, MemberVst.GetId(MacroNode)};
				AddBodyIdentifiers(Context, Result, MacroName, MacroNode, MacroRef, TQueryHandle<FDesugaredProject>(Environment), DependsOnLibrary(*MacroIdentifier));
			}
		}
	}

	OutHandle.Finalize(MoveTemp(Result));
}
