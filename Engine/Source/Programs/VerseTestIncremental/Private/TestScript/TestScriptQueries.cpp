// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestScript/TestScriptQueries.h"

#include "TestScript/LegacyVerseTestScriptCmd.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/FilterQueries.h"
#include "Compiler/IdentifierQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ProjectQueries.h"
#include "Compiler/ScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/StringConv.h"
#include "Containers/UnrealString.h"
#include "Misc/CString.h"
#include "Misc/Optional.h"
#include "Memory/MemoryView.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/TextRange.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "uLang/Common/Text/UTF8StringView.h"
#include "Compiler/Legacy/CompilerPasses/CompilerTypes.h"
#include "Compiler/Legacy/CompilerPasses/VerseDialect.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/PackageRole.h"
#include "Compiler/Legacy/SourceProject/SourceProject.h"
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
// 4 - the packages, modules and snippets of the `vpackage`, `vmodule`, `snippet` and `script` macros of the body; outputs the
//     packages in place of the body's snippet and scope
// 5 - a setting a `vpackage` states again keeps its value where the runner sets none, and the case of a package type is ignored
// 6 - the project has the glitches of the packages of one compilation unit
// 7 - a module has the places of its `vmodule`s among its snippets
// 8 - the project has the CurrentFNVersion of the arguments of an assert_valid
// 9 - also where another argument is one the runner reports and goes on from
// 10 - the place of each package
// 11 - the project has the limit of persistent `var`s of the runner
// 12 - the place of each module
static constexpr uint32 GTestAssertBodyQueryVersion = 12;

// 1 - initial version
static constexpr uint32 GTestBodySnippetQueryVersion = 1;

// 1 - initial version
// 2 - the Vst of the body is saved with the ids of its nodes
// 3 - takes the macro as a node ref, and the body has a handle per top-level node
// 4 - the glitches are those of the body's snippet with its scope
// 5 - the glitches are asked with the body's project
// 6 - the glitches of the body's macros and project, then of every snippet of its packages that is analyzed
// 7 - has the uses the analysis of each snippet tracked
// 8 - has the checks of each snippet that are not made
// 9 - the glitches of the packages
// 10 - a glitch of a module of the body is at the module's place
static constexpr uint32 GTestSemanticAssertQueryVersion = 10;

// 1 - initial version
// 2 - filters the script for the Verse VM
// 3 - given an environment, runs each assert_semantic_error whose body has no package macro
// 4 - reads the script a top-level node at a time
// 5 - with bIdentifiers, the identifier dump of the body of each assert_valid and assert_semantic_error
// 6 - a body has bHasErrors, which only the Legacy runner sets
// 7 - the dump of a body has that of each member of a `module{..}` body, and no line has the reason `module body`
// 8 - a line of the dump of a body has a kind, and the values of data definitions have lines
// 9 - the lines of an analyzed value have its analyzed nodes
// 10 - runs an assert whose body has a package macro, and dumps every snippet of the body's packages
// 11 - given an environment, runs each assert_valid with no arguments, one with an empty body too
// 12 - a line of the dump of a body has bInstantiatedType, which only the Legacy runner sets
// 13 - reads the script with the lines its entries of the override file give it; the glitches of an assert_semantic_error and
//      an assert_valid are in the order of their places, and the codes of an assert_semantic_error are compared in that order
// 14 - an assert with a `phase` or `decided` entry that does not pass has the glitches its new line does not list
// 15 - given an environment, runs each assert_valid with arguments: one that reports no glitch passes if the uses its
//      analysis tracked are those the arguments expect
// 16 - an assert_valid that reports no glitch has the kinds of use its analysis tracked; one with an argument the runner
//      reports and goes on from is run
// 17 - an assert_valid that reports no glitch does not pass if a check of its body says it is not made, and an
//      assert_semantic_error that does not pass has those checks
// 18 - an assert_valid and an assert_semantic_error have the checks of their body that are not made, which do not change
//      whether one passes
// 19 - an assert with a `phase` or `decided` entry has the head of the line the script has and that of the entry's new line
static constexpr uint32 GTestScriptQueryVersion = 19;

TOptional<EVersePackageType> ToVersePackageType(const FStringView String)
{
	if (String == TEXT("VNI"))
	{
		return {EVersePackageType::VNI};
	}
	if (String == TEXT("Content"))
	{
		return {EVersePackageType::Content};
	}
	if (String == TEXT("PublishedContent"))
	{
		return {EVersePackageType::PublishedContent};
	}
	if (String == TEXT("Assets"))
	{
		return {EVersePackageType::Assets};
	}
	return {};
}

// What the runner sets of every build it makes
struct FTestRunnerBuildParams
{
	static constexpr bool bUsesPackedSerializer = true;

	int32 MaxNumPersistentVars = 4;
};
NESS_REFLECT_STRUCT(, FTestRunnerBuildParams, void, MaxNumPersistentVars);

static void RegisterTestScriptQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&TestAssertTextQuery, "TestAssertTextQuery")
		.AddVersion(GTestAssertTextQueryVersion);

	Session.RegisterQuery(&TestBodySnippetQuery, "TestBodySnippetQuery")
		.AddVersion(GTestBodySnippetQueryVersion);

	Session.RegisterQuery(&TestAssertBodyQuery, "TestAssertBodyQuery")
		.AddVersion(GTestAssertBodyQueryVersion)
		.AddData(FTestRunnerBuildParams());

	Session.RegisterQuery(&TestSemanticAssertQuery, "TestSemanticAssertQuery")
		.AddVersion(GTestSemanticAssertQueryVersion);

	Session.RegisterQuery(&TestScriptQuery, "TestScriptQuery")
		.AddVersion(GTestScriptQueryVersion);
}
static const FQueryRegistrar GTestScriptQueriesRegistrar(&RegisterTestScriptQueries);

// The checks of the body of Assert that say they are not made. Whether it passes is not changed.
static void AddNotHandledChecks(FTestAssertResult& Assert, const FSnippetGlitches& Analysis)
{
	for (const FNotHandledCheck& NotHandled : Analysis.NotHandled)
	{
		Assert.NotHandled.Add(uLang::CUTF8String("%s at (%u,%u) are not handled", NotHandled.What.AsCString(), NotHandled.Row + 1, NotHandled.Column + 1));
	}
}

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

// The parse of the strings of TextClause, demanded. The text is a snippet of its own, parsed as the Legacy runner does: without a package.
// TextClause is a node of Member.
static TQueryHandle<FParsedSnippet> ParseAssertText(IQueryContext& Context, const TQueryHandle<FParsedMember>& Member, const VerseLegacy::Verse::Vst::Clause& TextClause, const uLang::CUTF8String& Path)
{
	const TQueryHandleUntyped Text = Context.Execute(TestAssertTextQuery, SVstNodeRef{Member, Member.Get()->Vst.GetId(TextClause)});
	const FParseSettings Settings{VerseLegacy::Verse::Version::Default, VerseLegacy::VerseFN::UploadedAtFNVersion::Latest};
	return Context.ExecuteAndDemand(ParseSnippetQuery, Text, Path, Settings);
}

// A package every assert's package depends on, as _BuiltInPackageNames of the legacy build context
static bool IsBuiltInPackage(const uLang::CUTF8String& Name)
{
	return Name == "Engine/VerseNative";
}

// The name of a macro whose name is an identifier, else null
static const uLang::CUTF8String* GetMacroName(const VerseLegacy::Verse::Vst::Node& Node)
{
	using namespace VerseLegacy::Verse::Vst;

	if (!Node.IsA<Macro>() || !Node.As<Macro>().GetName()->IsA<Identifier>())
	{
		return nullptr;
	}
	return &Node.As<Macro>().GetName()->As<Identifier>().GetSourceText();
}

// A macro ProcessTopLevelModules of the Legacy runner takes out of a body
static bool IsPackageMacroName(const uLang::CUTF8String& MacroName)
{
	return MacroName == "vpackage" || MacroName == "vmodule" || MacroName == "snippet" || MacroName == "script";
}

// As IsEvaluationAssertMacroName of the Legacy runner
static bool IsEvaluationAssertMacroName(const uLang::CUTF8String& MacroName)
{
	return MacroName == "assert" || MacroName == "assert_runtime_error" || MacroName == "assert_success_or_runtime_error" || MacroName == "assert_bytecode";
}

void TestBodySnippetQuery(IQueryContext& Context, TOutputHandle<FParsedSnippet> OutHandle, SVstNodeRef MacroRef, uLang::CUTF8String Path)
{
	using namespace VerseLegacy::Verse::Vst;

	// Copies, as the script belongs to its handle
	const Macro& MacroNode = MacroRef.Get()->As<Macro>();
	const uLang::CUTF8String& MacroName = MacroNode.GetName()->As<Identifier>().GetSourceText();
	const TNodeRef<Snippet> NewSnippet = TNodeRef<Snippet>::New(Path);
	NewSnippet->SetWhence(MacroNode.Whence());
	if (MacroName == "snippet")
	{
		// As ProcessSnippetMacro: the clause after the settings, if it has them
		Node::TransferChildren(MacroNode.GetClause(MacroNode.GetChildCount() == 3 ? 1 : 0)->CloneNode(), NewSnippet);
	}
	else if (MacroName == "script")
	{
		// As ProcessScriptMacro: the parameter clause, then what is in the body
		NewSnippet->_bScript = true;
		NewSnippet->AppendChild(MacroNode.GetClause(0)->CloneNode());
		Node::TransferChildren(MacroNode.GetClause(1)->CloneNode(), NewSnippet);
	}
	else
	{
		// As AnalyzeAssertValidOrInvalid: the body, which ProcessTopLevelModules takes the package macros out of
		const TNodeRef<Node> Body = MacroNode.GetClause(MacroNode.GetChildCount() - 2)->CloneNode();
		for (int32 ChildIndex = 0; ChildIndex < Body->GetChildCount(); ++ChildIndex)
		{
			const uLang::CUTF8String* ChildName = GetMacroName(*Body->GetChildren()[ChildIndex]);
			if (ChildName != nullptr && IsPackageMacroName(*ChildName))
			{
				Body->AccessChildren()[ChildIndex]->RemoveFromParent(ChildIndex--);
			}
		}
		Node::TransferChildren(Body, NewSnippet);
	}

	OutHandle.Finalize(SplitSnippet(Context, NewSnippet));
}

namespace
{
// A snippet the Legacy runner makes of a body
struct FBodySnippet
{
	// The macro TestBodySnippetQuery makes it of: the assert, a `snippet` or a `script`
	const VerseLegacy::Verse::Vst::Macro* Macro = nullptr;

	uLang::CUTF8String Path;
};

struct FBodyModule
{
	// Empty for the root module of a package
	uLang::CUTF8String Name;

	TArray<FBodySnippet> Snippets;
	TArray<FBodyModule> Submodules;

	// As FDesugaredModule::SubmodulePlaces
	TArray<int32> SubmodulePlaces;

	// Of the macro that makes it, none of the root module of a package
	uLang::STextRange Whence;
};

struct FBodyPackage
{
	FPackageSettings Settings;

	// Of the macro that makes it
	uLang::STextRange Whence;

	FBodyModule RootModule;
};

// As ParseIntLiteral of the Legacy runner
bool ParseIntLiteral(const uLang::CUTF8String& String, uint32 MinValue, uint32 MaxValue, uint32& OutValue)
{
	char* End = nullptr;
	const long long Value = ::strtoll(String.AsCString(), &End, 0);
	if (Value < static_cast<long long>(MinValue) || Value > static_cast<long long>(MaxValue) || End - String.AsCString() != String.ByteLen())
	{
		return false;
	}
	OutValue = static_cast<uint32>(Value);
	return true;
}

// As ParseBoolLiteral of the Legacy runner
bool ParseBoolLiteral(const uLang::CUTF8String& String, bool& bOutValue)
{
	if (String == "true")
	{
		bOutValue = true;
		return true;
	}
	if (String == "false")
	{
		bOutValue = false;
		return true;
	}
	return false;
}

// The packages, modules and snippets the Legacy runner makes of the macros of a body, and what it reports of them
struct FBodyMacros
{
	// The first is the body's own
	TArray<FBodyPackage> Packages;

	TArray<FGlitchRecord> Glitches;

	// The snippets and scripts with no name so far. The runner counts those of the whole run.
	int32 NumSnippets = 0;
	int32 NumScripts = 0;

	// TODO: an assert that is evaluated, in a `snippet`: a function of the snippet (ProcessEvaluationAssertMacro, MakeEvaluationAssert)
	bool bNotHandled = false;

	// The runner reports a macro once it is taken out of the snippet it is in, so with no snippet path
	void AddGlitch(VerseLegacy::EDiagnostic Id, const uLang::CUTF8String& Message, const VerseLegacy::Verse::Vst::Node& Node)
	{
		FGlitchRecord& Record = Glitches.AddDefaulted_GetRef();
		Record.Id = static_cast<uint16>(Id);
		Record.Message = Message;
		Record.BeginRow = Node.Whence().BeginRow();
		Record.BeginColumn = Node.Whence().BeginColumn();
		Record.EndRow = Node.Whence().EndRow();
		Record.EndColumn = Node.Whence().EndColumn();
	}

	struct FNamedArgument
	{
		const VerseLegacy::Verse::Vst::Identifier* Name = nullptr;
		const VerseLegacy::Verse::Vst::Node* Value = nullptr;
	};

	// As ProcessNamedArgument: `?Name:=Value`
	bool ReadNamedArgument(const VerseLegacy::Verse::Vst::Node& ArgNode, FNamedArgument& OutArgument)
	{
		using namespace VerseLegacy::Verse::Vst;

		const auto ReportMalformedArg = [this, &ArgNode]()
		{
			AddGlitch(VerseLegacy::EDiagnostic::ErrSemantic_Internal, "Malformed argument: expected named argument of the form '?Name:=Value'.", ArgNode);
			return false;
		};

		if (!ArgNode.IsA<Definition>())
		{
			return ReportMalformedArg();
		}
		if (ArgNode.GetChildCount() != 2 || !ArgNode.GetChildren()[0]->IsA<PrePostCall>())
		{
			return ReportMalformedArg();
		}

		const Node& ArgName = *ArgNode.GetChildren()[0];
		if (ArgName.GetChildCount() != 2
			|| ArgName.GetChildren()[0]->GetTag<PrePostCall::Op>() != PrePostCall::Op::Option
			|| ArgName.GetChildren()[1]->GetTag<PrePostCall::Op>() != PrePostCall::Op::Expression
			|| !ArgName.GetChildren()[0]->IsA<Clause>()
			|| !ArgName.GetChildren()[1]->IsA<Identifier>())
		{
			return ReportMalformedArg();
		}

		const Identifier& ArgNameIdentifier = ArgName.GetChildren()[1]->As<Identifier>();
		if (ArgNameIdentifier.IsQualified())
		{
			return ReportMalformedArg();
		}

		if (!ArgNode.GetChildren()[1]->IsA<Clause>())
		{
			return ReportMalformedArg();
		}
		const Node& ArgValueClause = *ArgNode.GetChildren()[1];
		if (ArgValueClause.GetChildCount() != 1)
		{
			return ReportMalformedArg();
		}

		OutArgument.Name = &ArgNameIdentifier;
		OutArgument.Value = &*ArgValueClause.GetChildren()[0];
		return true;
	}

	// As ProcessPackageMacro: `vpackage(Name, /Verse/Path, ?Setting:=Value, ..) {..}`
	void ProcessPackageMacro(const VerseLegacy::Verse::Vst::Macro& MacroNode)
	{
		using namespace VerseLegacy::Verse::Vst;
		using VerseLegacy::EDiagnostic;

		// As IsWellFormedPackageMacro
		if (MacroNode.GetChildCount() != 3 || MacroNode.GetClause(0)->GetChildCount() < 2
			|| !MacroNode.GetClause(0)->GetChildren()[0]->IsA<Identifier>()
			|| (!MacroNode.GetClause(0)->GetChildren()[1]->IsA<PathLiteral>() && !MacroNode.GetClause(0)->GetChildren()[1]->IsA<StringLiteral>()))
		{
			AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' macro.", MacroNode);
			return;
		}
		const Clause& SettingsClause = *MacroNode.GetClause(0);

		// What the macro states. A setting stated again keeps its value where the runner sets none for the new one.
		uLang::TOptional<VerseLegacy::EPackageRole> MaybeRole;
		uLang::TOptional<VerseLegacy::EVerseScope> MaybeVerseScope;
		TOptional<uLang::TArray<uLang::CUTF8String>> MaybeDependencies;
		TOptional<uLang::TArray<uLang::CUTF8String>> MaybeRootModuleScopes;
		uLang::TOptional<uint32_t> MaybeVerseVersion;
		TOptional<uint32> MaybeUploadedAtFNVersion;
		TOptional<bool> MaybeAllowExperimental;
		TOptional<bool> MaybeEnableAssetRedirectorReflection;
		uLang::TOptional<VerseLegacy::EAssetAccessSpecifier> MaybeAssetAccessSpecifier;
		TOptional<uLang::TArray<uLang::CUTF8String>> MaybeAdditionalScopedAccessPaths;
		TOptional<bool> MaybeAllowNative;
		TOptional<EVersePackageType> MaybePackageType;
		for (int32 ArgIndex = 2; ArgIndex < SettingsClause.GetChildCount(); ++ArgIndex)
		{
			FNamedArgument NamedArgument;
			if (!ReadNamedArgument(*SettingsClause.GetChildren()[ArgIndex], NamedArgument))
			{
				return;
			}
			const uLang::CUTF8String& ArgName = NamedArgument.Name->GetSourceText();
			const Node& ArgValueNode = *NamedArgument.Value;

			if (ArgName == "Dependencies")
			{
				// ?Dependencies:=(Id0, Id1, ..., IdN)
				if (ArgValueNode.IsA<Parens>())
				{
					uLang::TArray<uLang::CUTF8String> Dependencies;
					for (const TNodeRef<Node>& DependencyNameNode : ArgValueNode.GetChildren())
					{
						if (DependencyNameNode->IsA<Identifier>())
						{
							Dependencies.Add(DependencyNameNode->As<Identifier>().GetSourceText());
						}
						else if (DependencyNameNode->IsA<StringLiteral>())
						{
							Dependencies.Add(DependencyNameNode->As<StringLiteral>().GetSourceText());
						}
						else
						{
							AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' dependency name.", *DependencyNameNode);
						}
					}
					MaybeDependencies = MoveTemp(Dependencies);
				}
				if (!MaybeDependencies.IsSet())
				{
					AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' dependencies field.", ArgValueNode);
					return;
				}
			}
			else if (ArgName == "RootModuleScopes")
			{
				// ?RootModuleScopes:=(/Path/One, /Path/Two, ..., "/Path/N")
				if (ArgValueNode.IsA<Parens>())
				{
					uLang::TArray<uLang::CUTF8String> RootModuleScopes;
					for (const TNodeRef<Node>& RootModuleScopeNode : ArgValueNode.GetChildren())
					{
						if (RootModuleScopeNode->IsA<PathLiteral>())
						{
							RootModuleScopes.Add(RootModuleScopeNode->As<PathLiteral>().GetSourceText());
						}
						else if (RootModuleScopeNode->IsA<StringLiteral>())
						{
							RootModuleScopes.Add(RootModuleScopeNode->As<StringLiteral>().GetSourceText());
						}
						else
						{
							// "Ignoring a malformed path could silently widen access, so reject the whole package."
							AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' root module scope path.", *RootModuleScopeNode);
							return;
						}
					}
					MaybeRootModuleScopes = MoveTemp(RootModuleScopes);
				}
				if (!MaybeRootModuleScopes.IsSet())
				{
					AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' RootModuleScopes field.", ArgValueNode);
					return;
				}
			}
			else if (ArgName == "Role")
			{
				// ?Role:=Identifier
				if (ArgValueNode.IsA<Identifier>())
				{
					MaybeRole = VerseLegacy::ToPackageRole(ArgValueNode.As<Identifier>().GetSourceText());
				}
				if (!MaybeRole.IsSet())
				{
					AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' role value.", ArgValueNode);
					return;
				}
			}
			else if (ArgName == "Scope")
			{
				// ?Scope:=Identifier
				if (ArgValueNode.IsA<Identifier>())
				{
					MaybeVerseScope = VerseLegacy::ToVerseScope(ArgValueNode.As<Identifier>().GetSourceText());
				}
				if (!MaybeVerseScope.IsSet())
				{
					AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' scope value.", ArgValueNode);
					return;
				}
			}
			else if (ArgName == "VerseVersion")
			{
				// ?VerseVersion:=Integer
				if (!ArgValueNode.IsA<IntLiteral>())
				{
					AddGlitch(EDiagnostic::ErrSystem_InvalidVerseVersion, "Malformed 'vpackage' version value.", ArgValueNode);
					return;
				}
				uint32 VerseVersion = 0;
				if (ParseIntLiteral(ArgValueNode.As<IntLiteral>().GetStringValue(), VerseLegacy::Verse::Version::Minimum, VerseLegacy::Verse::Version::Maximum, VerseVersion))
				{
					MaybeVerseVersion = VerseVersion;
				}
				else
				{
					// "Require that the version is in the right range." The package is made.
					AddGlitch(EDiagnostic::ErrSystem_InvalidVerseVersion,
						uLang::CUTF8String("VerseVersion must be an integer in the range %u..%u", VerseLegacy::Verse::Version::Minimum, VerseLegacy::Verse::Version::Maximum), ArgValueNode);
				}
			}
			else if (ArgName == "UploadedAtFNVersion")
			{
				// ?UploadedAtFNVersion:=<uint32_t>
				if (ArgValueNode.IsA<IntLiteral>())
				{
					const uLang::CUTF8String& VersionAsText = ArgValueNode.As<IntLiteral>().GetSourceText();
					if (VersionAsText.IsFilled())
					{
						MaybeUploadedAtFNVersion.Emplace(FCString::Atoi(*FString(FUTF8ToTCHAR(VersionAsText.AsCString(), VersionAsText.ByteLen()))));
					}
				}
				if (!MaybeUploadedAtFNVersion.IsSet())
				{
					AddGlitch(EDiagnostic::ErrSemantic_Internal,
						"Malformed 'vpackage' UploadedAtFNVersion value. Expected an integer representing the "
						"Fortnite release version (without the dot separator for the major/minor version).", ArgValueNode);
					return;
				}
			}
			else if (ArgName == "AllowExperimental")
			{
				// ?AllowExperimental:=(true|false)
				bool bAllowExperimental = false;
				if (!ArgValueNode.IsA<Identifier>() || !ParseBoolLiteral(ArgValueNode.As<Identifier>().GetSourceText(), bAllowExperimental))
				{
					AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' AllowExperimental value.", ArgValueNode);
					return;
				}
				MaybeAllowExperimental = bAllowExperimental;
			}
			else if (ArgName == "EnableAssetRedirectorReflection")
			{
				// ?EnableAssetRedirectorReflection:=(true|false)
				bool bEnableAssetRedirectorReflection = false;
				if (!ArgValueNode.IsA<Identifier>() || !ParseBoolLiteral(ArgValueNode.As<Identifier>().GetSourceText(), bEnableAssetRedirectorReflection))
				{
					AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' EnableAssetRedirectorReflection value.", ArgValueNode);
					return;
				}
				MaybeEnableAssetRedirectorReflection = bEnableAssetRedirectorReflection;
			}
			else if (ArgName == "DefaultAssetAccessSpecifier")
			{
				// ?DefaultAssetAccessSpecifier:=Private|EpicInternal
				if (ArgValueNode.IsA<Identifier>())
				{
					MaybeAssetAccessSpecifier = VerseLegacy::ToAssetAccessSpecifier(ArgValueNode.As<Identifier>().GetSourceText());
				}
				if (!MaybeAssetAccessSpecifier.IsSet())
				{
					AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' asset access specifier value.", ArgValueNode);
					return;
				}
			}
			else if (ArgName == "AdditionalScopedAccessPaths")
			{
				// ?AdditionalScopedAccessPaths:=(/Path/One, /Path/Two, ..., "/Path/N")
				if (ArgValueNode.IsA<Parens>())
				{
					uLang::TArray<uLang::CUTF8String> ScopedAccessPaths;
					for (const TNodeRef<Node>& ScopedAccessPathNode : ArgValueNode.GetChildren())
					{
						if (ScopedAccessPathNode->IsA<PathLiteral>())
						{
							ScopedAccessPaths.Add(ScopedAccessPathNode->As<PathLiteral>().GetSourceText());
						}
						else if (ScopedAccessPathNode->IsA<StringLiteral>())
						{
							ScopedAccessPaths.Add(ScopedAccessPathNode->As<StringLiteral>().GetSourceText());
						}
						else
						{
							AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' additional scoped access path.", *ScopedAccessPathNode);
						}
					}
					MaybeAdditionalScopedAccessPaths = MoveTemp(ScopedAccessPaths);
				}
				if (!MaybeAdditionalScopedAccessPaths.IsSet())
				{
					AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' AdditionalScopedAccessPaths field.", ArgValueNode);
					return;
				}
			}
			else if (ArgName == "AllowNative")
			{
				// ?AllowNative:=(true|false)
				bool bAllowNative = false;
				if (!ArgValueNode.IsA<Identifier>() || !ParseBoolLiteral(ArgValueNode.As<Identifier>().GetSourceText(), bAllowNative))
				{
					AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' AllowNative value.", ArgValueNode);
					return;
				}
				MaybeAllowNative = bAllowNative;
			}
			else if (ArgName == "PackageType")
			{
				// ?PackageType:=Identifier
				if (ArgValueNode.IsA<Identifier>())
				{
					const uLang::CUTF8String& TypeText = ArgValueNode.As<Identifier>().GetSourceText();
					const TOptional<EVersePackageType> MaybeUEPackageType = ToVersePackageType(FString(FUTF8ToTCHAR(TypeText.AsCString(), TypeText.ByteLen())));
					if (MaybeUEPackageType)
					{
						MaybePackageType = MaybeUEPackageType.GetValue();
					}
				}
				if (!MaybePackageType.IsSet())
				{
					AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' package type value.", ArgValueNode);
					return;
				}
			}
			else
			{
				AddGlitch(EDiagnostic::ErrSemantic_Internal,
					uLang::CUTF8String(
						"Unknown 'vpackage' named argument '%s'. Known named arguments: "
						"AdditionalScopedAccessPaths, AllowExperimental, AllowNative, DefaultAssetAccessSpecifier, "
						"Dependencies, EnableAssetRedirectorReflection, PackageType, Role, RootModuleScopes, Scope, "
						"UploadedAtFNVersion, and VerseVersion.",
						ArgName.AsCString()),
					*NamedArgument.Name);
				return;
			}
		}

		// The package: a Vst package as it is made, then what the macro states
		FBodyPackage NewPackage;
		VerseLegacy::CSourcePackage::SSettings& Settings = NewPackage.Settings.Settings;
		Settings._VerseScope = VerseLegacy::EVerseScope::PublicUser;
		Settings._Role = VerseLegacy::EPackageRole::Source;
		Settings._bAllowExperimental = false;

		// An assets package has the assets sub path in its name, and its modules are implicit
		const bool bAssets = MaybePackageType.Get(EVersePackageType::Content) == EVersePackageType::Assets;
		const uLang::CUTF8String& PackageName = SettingsClause.GetChildren()[0]->As<Identifier>().GetSourceText();
		NewPackage.Settings.Name = bAssets ? uLang::CUTF8String("%s/Assets", PackageName.AsCString()) : PackageName;
		NewPackage.Whence = MacroNode.Whence();

		const Node& VersePath = *SettingsClause.GetChildren()[1];
		Settings._VersePath = VersePath.IsA<PathLiteral>() ? VersePath.As<PathLiteral>().GetSourceText() : VersePath.As<StringLiteral>().GetSourceText();

		if (MaybeRole)
		{
			Settings._Role = *MaybeRole;
		}
		if (MaybeVerseScope)
		{
			Settings._VerseScope = *MaybeVerseScope;
		}
		if (MaybeDependencies)
		{
			Settings._DependencyPackages = *MaybeDependencies;
		}
		if (MaybeRootModuleScopes)
		{
			Settings._RootModuleScopes = *MaybeRootModuleScopes;
		}
		if (MaybeUploadedAtFNVersion)
		{
			Settings._UploadedAtFNVersion = *MaybeUploadedAtFNVersion;
		}
		Settings._bTreatModulesAsImplicit = bAssets;
		if (MaybeAllowExperimental)
		{
			Settings._bAllowExperimental = *MaybeAllowExperimental;
		}
		if (MaybeEnableAssetRedirectorReflection)
		{
			Settings._bEnableAssetRedirectorReflection = *MaybeEnableAssetRedirectorReflection;
		}
		if (MaybeAssetAccessSpecifier)
		{
			Settings._DefaultAssetAccessSpecifier = *MaybeAssetAccessSpecifier;
		}
		if (MaybeAdditionalScopedAccessPaths)
		{
			Settings._AdditionalScopedAccessPaths = *MaybeAdditionalScopedAccessPaths;
		}
		if (MaybeAllowNative && *MaybeAllowNative)
		{
			// "Set a fake VNI destination directory to indicate that this package allows native bindings"
			Settings._VniDestDir = uLang::CUTF8String("Dummy");
		}
		Settings._VerseVersion = MaybeVerseVersion;

		ProcessPackageOrModuleChildren(MacroNode, NewPackage.RootModule);
		Packages.Add(MoveTemp(NewPackage));
	}

	// As ProcessModuleMacro: `vmodule(Name) {..}`
	void ProcessModuleMacro(const VerseLegacy::Verse::Vst::Macro& MacroNode, FBodyModule& Parent)
	{
		using namespace VerseLegacy::Verse::Vst;

		// As IsWellFormedModuleMacro
		if (MacroNode.GetChildCount() != 3 || MacroNode.GetClause(0)->GetChildCount() != 1 || !MacroNode.GetClause(0)->GetChildren()[0]->IsA<Identifier>())
		{
			AddGlitch(VerseLegacy::EDiagnostic::ErrSemantic_Internal, "Malformed 'vmodule' macro.", MacroNode);
			return;
		}

		FBodyModule NewModule;
		NewModule.Name = MacroNode.GetClause(0)->GetChildren()[0]->As<Identifier>().GetSourceText();
		NewModule.Whence = MacroNode.Whence();
		ProcessPackageOrModuleChildren(MacroNode, NewModule);
		Parent.Submodules.Add(MoveTemp(NewModule));
		Parent.SubmodulePlaces.Add(Parent.Snippets.Num());
	}

	// As ProcessSnippetMacro: `snippet {..}`, `snippet(?Name:="..") {..}`
	void ProcessSnippetMacro(const VerseLegacy::Verse::Vst::Macro& MacroNode, FBodyModule& Parent)
	{
		using namespace VerseLegacy::Verse::Vst;
		using VerseLegacy::EDiagnostic;

		const bool bHasSettingsClause = MacroNode.GetChildCount() == 3;
		if (MacroNode.GetChildCount() != 2 && !bHasSettingsClause)
		{
			AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'snippet' macro.", MacroNode);
			return;
		}

		uLang::CUTF8String SnippetName;
		if (bHasSettingsClause)
		{
			for (const TNodeRef<Node>& ArgNode : MacroNode.GetClause(0)->GetChildren())
			{
				FNamedArgument NamedArgument;
				if (!ReadNamedArgument(*ArgNode, NamedArgument))
				{
					return;
				}

				if (NamedArgument.Name->GetSourceText() != "Name")
				{
					AddGlitch(EDiagnostic::ErrSemantic_Internal, uLang::CUTF8String("Unknown 'snippet' argument '%s'.", NamedArgument.Name->GetSourceCStr()), *NamedArgument.Name);
					return;
				}
				if (!NamedArgument.Value->IsA<StringLiteral>())
				{
					AddGlitch(EDiagnostic::ErrSemantic_Internal, "Malformed 'snippet' name value.", *NamedArgument.Value);
					return;
				}
				SnippetName = NamedArgument.Value->As<StringLiteral>().GetSourceText();
			}
		}

		Parent.Snippets.Add(FBodySnippet{&MacroNode, !SnippetName.IsEmpty() ? SnippetName : uLang::CUTF8String("Snippet%d", ++NumSnippets)});

		for (const TNodeRef<Node>& ChildNode : MacroNode.GetClause(bHasSettingsClause ? 1 : 0)->GetChildren())
		{
			const uLang::CUTF8String* ChildName = GetMacroName(*ChildNode);
			if (ChildName != nullptr && IsEvaluationAssertMacroName(*ChildName))
			{
				bNotHandled = true;
			}
		}
	}

	// As ProcessScriptMacro: `script(<parameters>): <body>`
	void ProcessScriptMacro(const VerseLegacy::Verse::Vst::Macro& MacroNode, FBodyModule& Parent)
	{
		if (MacroNode.GetChildCount() != 3)
		{
			AddGlitch(VerseLegacy::EDiagnostic::ErrSemantic_Internal, "Malformed 'script' macro. Expected a parameter clause and a body clause.", MacroNode);
			return;
		}
		Parent.Snippets.Add(FBodySnippet{&MacroNode, uLang::CUTF8String("Script%d", ++NumScripts)});
	}

	// As ProcessPackageOrModuleChildren: the second clause of a `vpackage` or `vmodule`
	void ProcessPackageOrModuleChildren(const VerseLegacy::Verse::Vst::Macro& MacroNode, FBodyModule& PackageOrModule)
	{
		using namespace VerseLegacy::Verse::Vst;

		for (const TNodeRef<Node>& ChildNode : MacroNode.GetClause(1)->GetChildren())
		{
			const uLang::CUTF8String* ChildMacroName = GetMacroName(*ChildNode);
			if (ChildMacroName != nullptr && *ChildMacroName == "vmodule")
			{
				ProcessModuleMacro(ChildNode->As<Macro>(), PackageOrModule);
			}
			else if (ChildMacroName != nullptr && *ChildMacroName == "snippet")
			{
				ProcessSnippetMacro(ChildNode->As<Macro>(), PackageOrModule);
			}
			else if (ChildMacroName != nullptr && *ChildMacroName == "script")
			{
				ProcessScriptMacro(ChildNode->As<Macro>(), PackageOrModule);
			}
			else
			{
				AddGlitch(VerseLegacy::EDiagnostic::ErrSemantic_Internal,
					uLang::CUTF8String("'%s' macros may only contain other modules, snippets, and scripts.", MacroNode.GetName()->As<Identifier>().GetSourceCStr()), *ChildNode);
			}
		}
	}

	// As ProcessTopLevelModules: a `vpackage` is a package of the project, the others are in the root module of the body's own
	void ProcessTopLevelModules(const VerseLegacy::Verse::Vst::Clause& Body)
	{
		using namespace VerseLegacy::Verse::Vst;

		for (const TNodeRef<Node>& TopLevelNode : Body.GetChildren())
		{
			const uLang::CUTF8String* MacroName = GetMacroName(*TopLevelNode);
			if (MacroName == nullptr)
			{
				continue;
			}
			if (*MacroName == "vpackage")
			{
				ProcessPackageMacro(TopLevelNode->As<Macro>());
			}
			else if (*MacroName == "vmodule")
			{
				ProcessModuleMacro(TopLevelNode->As<Macro>(), Packages[0].RootModule);
			}
			else if (*MacroName == "snippet")
			{
				ProcessSnippetMacro(TopLevelNode->As<Macro>(), Packages[0].RootModule);
			}
			else if (*MacroName == "script")
			{
				ProcessScriptMacro(TopLevelNode->As<Macro>(), Packages[0].RootModule);
			}
		}
	}
};

// What the arguments of an assert_valid state
struct FAssertValidArguments
{
	TOptional<bool> ExpectUseOfExperimentalDefinition;
	TOptional<bool> ExpectUseOfDeprecatedDefinition;
	TOptional<bool> ExpectUseOfDiscontinuedDefinition;
	TOptional<uint32> CurrentFNVersion;
};

// As ProcessAssertValid reads the clause of arguments of an assert_valid. An argument with a name or a value it reports is
// left out, as it goes on to run the assert. False if one is no named argument: it does not run the assert.
// TODO: what it reports of an argument, an error of the script
bool ReadAssertValidArguments(const VerseLegacy::Verse::Vst::Clause& ArgClause, FAssertValidArguments& OutArguments)
{
	using namespace VerseLegacy::Verse::Vst;

	FBodyMacros Reader;
	for (const TNodeRef<Node>& ArgNode : ArgClause.GetChildren())
	{
		FBodyMacros::FNamedArgument NamedArgument;
		if (!Reader.ReadNamedArgument(*ArgNode, NamedArgument))
		{
			return false;
		}
		const uLang::CUTF8String& ArgName = NamedArgument.Name->GetSourceText();
		const Node& ArgValueNode = *NamedArgument.Value;

		const auto ReadBool = [&ArgValueNode](TOptional<bool>& OutValue)
		{
			bool bValue = false;
			if (ArgValueNode.IsA<Identifier>() && ParseBoolLiteral(ArgValueNode.As<Identifier>().GetSourceText(), bValue))
			{
				OutValue = bValue;
			}
		};

		if (ArgName == "ExpectUseOfExperimentalDefinition")
		{
			ReadBool(OutArguments.ExpectUseOfExperimentalDefinition);
		}
		else if (ArgName == "ExpectUseOfDeprecatedDefinition")
		{
			ReadBool(OutArguments.ExpectUseOfDeprecatedDefinition);
		}
		else if (ArgName == "ExpectUseOfDiscontinuedDefinition")
		{
			ReadBool(OutArguments.ExpectUseOfDiscontinuedDefinition);
		}
		else if (ArgName == "CurrentFNVersion")
		{
			uint32 CurrentFNVersion = 0;
			if (ArgValueNode.IsA<IntLiteral>() && ParseIntLiteral(ArgValueNode.As<IntLiteral>().GetStringValue(), 0u, MAX_uint32, CurrentFNVersion))
			{
				OutArguments.CurrentFNVersion = CurrentFNVersion;
			}
		}
	}
	return true;
}

// The module of Source, a module of a package whose snippets are desugared with ParseSettings, and the modules in it
TQueryHandle<FDesugaredModule> MakeBodyModule(IQueryContext& Context, const TQueryHandle<FParsedMember>& Script, const FBodyModule& Source, const FParseSettings& ParseSettings)
{
	FDesugaredModule Module;
	Module.Name = Source.Name;

	// As ProcessModuleMacro: "Mark as a vmodule file so the module is public"
	Module.bLegacyPublic = Source.Name.IsFilled();
	if (Source.Name.IsFilled())
	{
		Module.FilePath = uLang::CUTF8String("%s.vmodule", Source.Name.AsCString());
		Module.BeginRow = Source.Whence.BeginRow();
		Module.BeginColumn = Source.Whence.BeginColumn();
		Module.EndRow = Source.Whence.EndRow();
		Module.EndColumn = Source.Whence.EndColumn();
	}

	for (const FBodySnippet& Snippet : Source.Snippets)
	{
		const TQueryHandle<FParsedSnippet> Parsed = Context.Execute(TestBodySnippetQuery, SVstNodeRef{Script, Script.Get()->Vst.GetId(*Snippet.Macro)}, Snippet.Path);
		Module.Snippets.Add(Context.Execute(DesugarSnippetQuery, Parsed, ParseSettings));
	}
	for (const FBodyModule& Submodule : Source.Submodules)
	{
		Module.Submodules.Add(MakeBodyModule(Context, Script, Submodule, ParseSettings));
	}
	Module.SubmodulePlaces = Source.SubmodulePlaces;

	const TOutputHandle<FDesugaredModule> ModuleHandle = Context.CreateHandle<FDesugaredModule>();
	ModuleHandle.Finalize(MoveTemp(Module));
	return ModuleHandle;
}
} // namespace

// As AnalyzeAssertValidOrInvalid of the Legacy runner makes the project it analyzes
void TestAssertBodyQuery(IQueryContext& Context, TOutputHandle<FTestAssertBody> OutHandle, SVstNodeRef MacroRef, TQueryHandle<FDesugaredProject> Environment, bool bDependsOnLibrary)
{
	using namespace VerseLegacy::Verse::Vst;

	const Macro& MacroNode = MacroRef.Get()->As<Macro>();
	const char* Prefix = MacroNode.GetName()->As<Identifier>().GetSourceText() == "assert_valid" ? "Valid" : "Invalid";

	// As FillInProjectAndPackage: the body's own package, with the body as a snippet at the script's path
	FBodyMacros Macros;
	{
		FBodyPackage& AssertPackage = Macros.Packages.AddDefaulted_GetRef();
		AssertPackage.Settings.Name = uLang::CUTF8String("%sPackage", Prefix);
		AssertPackage.Settings.Settings._VersePath = uLang::CUTF8String("/Verse.org/VerseTests"); // DefaultVersePath
		AssertPackage.Settings.Settings._VerseScope = VerseLegacy::EVerseScope::InternalAPI;
		AssertPackage.Settings.Settings._VerseVersion = VerseLegacy::Verse::Version::LatestUnstable;
		AssertPackage.Settings.Settings._VniDestDir = uLang::CUTF8String("AssertCppModule");
		AssertPackage.Settings.Settings._bAllowExperimental = true;
		AssertPackage.Whence = MacroNode.Whence();
		AssertPackage.RootModule.Snippets.Add(FBodySnippet{&MacroNode, MacroRef.Member.Get()->Vst.Root->_Path});
	}
	Macros.ProcessTopLevelModules(*MacroNode.GetClause(MacroNode.GetChildCount() - 2));

	FTestAssertBody Body;
	if (Macros.bNotHandled)
	{
		Body.bNotHandled = true;
		OutHandle.Finalize(MoveTemp(Body));
		return;
	}
	Body.Glitches = MoveTemp(Macros.Glitches);

	// The packages of the environment the body can use, in their units
	FDesugaredProject Project;
	Project.Name = uLang::CUTF8String("%sProject", Prefix);

	Project.MaxNumPersistentVars = Context.GetQueryData<FTestRunnerBuildParams>()->MaxNumPersistentVars;

	// As ProcessAssertValid sets the version of the build it makes
	FAssertValidArguments Arguments;
	if (MacroNode.GetChildCount() == 3 && MacroNode.GetName()->As<Identifier>().GetSourceText() == "assert_valid" && ReadAssertValidArguments(*MacroNode.GetClause(0), Arguments)
		&& Arguments.CurrentFNVersion.IsSet())
	{
		Project.CurrentFNVersion = Arguments.CurrentFNVersion.GetValue();
	}
	TArray<TQueryHandle<FDesugaredPackage>> EnvironmentPackages;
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
			Macros.Packages[0].Settings.Settings._DependencyPackages.Add(Name);
			EnvironmentPackages.Add(Dependency.Package);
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

	// As DesugarPackage of the legacy desugarer: every package of a BPVerse build is BPVerse
	const TOutputHandle<FPackageDialect> DialectHandle = Context.CreateHandle<FPackageDialect>();
	DialectHandle.Finalize(MoveTemp(Dialect));

	// The packages of the body. A Vst package has the latest upload version until one is set.
	TArray<FCompilationUnitPackage> UnitPackages;
	TArray<uLang::STextRange> Whences;
	for (const FBodyPackage& Source : Macros.Packages)
	{
		FDesugaredPackage Package;
		Package.Dialect = DialectHandle;
		SetPackageVersions(Package, Source.Settings.Settings, VerseLegacy::VerseFN::UploadedAtFNVersion::Latest);
		Package.RootModule = MakeBodyModule(Context, MacroRef.Member, Source.RootModule, FParseSettings{Package.EffectiveVerseVersion, Package.UploadedAtFNVersion});

		const TOutputHandle<FPackageSettings> SettingsHandle = Context.CreateHandle<FPackageSettings>();
		SettingsHandle.Finalize(FPackageSettings(Source.Settings));
		Package.Settings = SettingsHandle;

		const TOutputHandle<FDesugaredPackage> PackageHandle = Context.CreateHandle<FDesugaredPackage>();
		PackageHandle.Finalize(MoveTemp(Package));
		UnitPackages.AddDefaulted_GetRef().Package = PackageHandle;
		Whences.Add(Source.Whence);
		Body.Packages.Add(PackageHandle);

		// On the package's node, which has no path
		FGlitchRecord& Place = Body.PackagePlaces.AddDefaulted_GetRef();
		Place.BeginRow = Source.Whence.BeginRow();
		Place.BeginColumn = Source.Whence.BeginColumn();
		Place.EndRow = Source.Whence.EndRow();
		Place.EndColumn = Source.Whence.EndColumn();
	}

	// A dependency is a package of the environment before one of the body
	const TArray<TArray<int32>> Dependencies = ResolvePackageDependencies(UnitPackages, EnvironmentPackages, Whences, Project.Glitches);
	Project.CompilationUnits.Append(MakeCompilationUnits(Context, MoveTemp(UnitPackages), Dependencies, Whences, Project.Glitches));

	const TOutputHandle<FDesugaredProject> ProjectHandle = Context.CreateHandle<FDesugaredProject>();
	ProjectHandle.Finalize(MoveTemp(Project));
	Body.Project = ProjectHandle;

	OutHandle.Finalize(MoveTemp(Body));
}

namespace
{
struct FAnalyzedBodySnippet
{
	TQueryHandle<FDesugaredSnippet> Snippet;
	TQueryHandle<FScope> Scope;
};

// The snippets of the module of Package at Path and of the modules in it, each with its scope
void AddAnalyzedSnippets(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDesugaredPackage>& Package, const uLang::CUTF8String& Path,
	const TQueryHandle<FDesugaredModule>& ModuleHandle, TArray<FAnalyzedBodySnippet>& OutSnippets)
{
	const FModuleParts& Parts = *Context.Execute(ModulePartsQuery, Project, GetRootRole(*Package.Get()), Path).Get();
	if (!Parts.Parts.ContainsByPredicate([&Package, &ModuleHandle](const FModulePart& Part) { return Part.Package == Package && Part.Module == ModuleHandle; }))
	{
		// A directory that is an error (AnalyzeFileModule): nothing in it is analyzed
		return;
	}

	const FDesugaredModule& Module = *ModuleHandle.Get();
	for (const TQueryHandle<FDesugaredSnippet>& Snippet : Module.Snippets)
	{
		OutSnippets.Add(FAnalyzedBodySnippet{Snippet, Context.Execute(ScopeQuery, MakeSnippetScopeKey(Project, Package, Path, Snippet))});
	}
	for (const TQueryHandle<FDesugaredModule>& Submodule : Module.Submodules)
	{
		AddAnalyzedSnippets(Context, Project, Package, GetSubmodulePath(Path, Submodule.Get()->Name), Submodule, OutSnippets);
	}
}

// The snippets of the packages of Body that the compiler analyzes
TArray<FAnalyzedBodySnippet> GetAnalyzedSnippets(IQueryContext& Context, const FTestAssertBody& Body)
{
	TArray<FAnalyzedBodySnippet> Result;
	for (const TQueryHandle<FDesugaredPackage>& Package : Body.Packages)
	{
		AddAnalyzedSnippets(Context, Body.Project, Package, Package.Get()->Settings.Get()->Settings._VersePath, Package.Get()->RootModule, Result);
	}
	return Result;
}
} // namespace

void TestSemanticAssertQuery(IQueryContext& Context, TOutputHandle<FSnippetGlitches> OutHandle, SVstNodeRef MacroRef, TQueryHandle<FDesugaredProject> Environment, bool bDependsOnLibrary)
{
	const FTestAssertBody& Body = *Context.Execute(TestAssertBodyQuery, MacroRef, Environment, bDependsOnLibrary).Get();

	FSnippetGlitches Result;
	if (!Body.bNotHandled)
	{
		Result.Glitches = Body.Glitches;
		Result.Glitches.Append(Body.Project.Get()->Glitches);
		for (int32 Index = 0; Index < Body.Packages.Num(); ++Index)
		{
			for (const FGlitchRecord& Glitch : Context.Execute(PackageGlitchesQuery, Body.Project, Body.Packages[Index]).Get()->Glitches)
			{
				// On the package's node, but for one of a module of the body, which is on the module's
				FGlitchRecord& Placed = Result.Glitches[Result.Glitches.Add(Glitch.SnippetPath.IsFilled() ? Glitch : Body.PackagePlaces[Index])];
				Placed.Id = Glitch.Id;
				Placed.Message = Glitch.Message;
			}
		}
		const TArray<FAnalyzedBodySnippet> Snippets = GetAnalyzedSnippets(Context, Body);
		TArray<TQueryHandle<FSnippetGlitches>> SnippetGlitchesHandles;
		SnippetGlitchesHandles.Reserve(Snippets.Num());
		for (const FAnalyzedBodySnippet& Snippet : Snippets)
		{
			SnippetGlitchesHandles.Add(Context.ExecuteAndDemand(SnippetGlitchesQuery, Body.Project, Snippet.Snippet, TLazyQueryHandle<FScope>(Snippet.Scope)));
		}
		for (const TQueryHandle<FSnippetGlitches>& SnippetGlitchesHandle : SnippetGlitchesHandles)
		{
			const FSnippetGlitches& SnippetGlitches = *SnippetGlitchesHandle.Get();
			Result.Glitches.Append(SnippetGlitches.Glitches);
			Result.Uses.Append(SnippetGlitches.Uses);
			Result.NotHandled.Append(SnippetGlitches.NotHandled);
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

// The identifier dump of each top-level member of each snippet of the body of the assert at MacroRef, and of each member of a
// `module{..}` in one
static void AddBodyIdentifiers(IQueryContext& Context, FTestScriptResult& Result, const uLang::CUTF8String& MacroName, const VerseLegacy::Verse::Vst::Macro& MacroNode,
	const SVstNodeRef& MacroRef, const TQueryHandle<FDesugaredProject>& Environment, bool bDependsOnLibrary)
{
	FTestBodyIdentifiers& Identifiers = Result.Bodies.AddDefaulted_GetRef();
	Identifiers.Macro = MacroName;
	Identifiers.Row = MacroNode.Whence().BeginRow();
	Identifiers.Column = MacroNode.Whence().BeginColumn();

	const FTestAssertBody& Body = *Context.Execute(TestAssertBodyQuery, MacroRef, Environment, bDependsOnLibrary).Get();
	for (const FAnalyzedBodySnippet& Snippet : GetAnalyzedSnippets(Context, Body))
	{
		const TArray<TQueryHandle<FDefinition>> Declarations = GetDeclarationsWithBodies(Context, Context.Execute(SnippetDeclarationsQuery, Snippet.Snippet, TLazyQueryHandle<FScope>(Snippet.Scope)));
		TArray<TQueryHandle<FIdentifierDump>> Dumps;
		Dumps.Reserve(Declarations.Num());
		for (const TQueryHandle<FDefinition>& Declaration : Declarations)
		{
			Dumps.Add(Context.ExecuteAndDemand(IdentifierDumpQuery, Body.Project, Declaration));
		}
		for (const TQueryHandle<FIdentifierDump>& Dump : Dumps)
		{
			Identifiers.Lines.Append(Dump.Get()->Lines);
		}
	}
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

// By where the range begins, then by code
static void SortByPlace(TOffsetArray<FGlitchRecord>& Glitches)
{
	Glitches.StableSort([](const FGlitchRecord& A, const FGlitchRecord& B)
	{
		if (A.BeginRow != B.BeginRow)
		{
			return A.BeginRow < B.BeginRow;
		}
		if (A.BeginColumn != B.BeginColumn)
		{
			return A.BeginColumn < B.BeginColumn;
		}
		return VerseLegacy::GetDiagnosticInfo(static_cast<VerseLegacy::EDiagnostic>(A.Id)).ReferenceCode < VerseLegacy::GetDiagnosticInfo(static_cast<VerseLegacy::EDiagnostic>(B.Id)).ReferenceCode;
	});
}

static FTestAssertResult& AddAssert(FTestScriptResult& Result, const uLang::CUTF8String& MacroName, const VerseLegacy::Verse::Vst::Macro& MacroNode)
{
	FTestAssertResult& Assert = Result.Asserts.AddDefaulted_GetRef();
	Assert.Macro = MacroName;
	Assert.Row = MacroNode.Whence().BeginRow();
	Assert.Column = MacroNode.Whence().BeginColumn();
	return Assert;
}

void TestScriptQuery(IQueryContext& Context, TOutputHandle<FTestScriptResult> OutHandle, uLang::CUTF8String Path, TLazyQueryHandle<FDesugaredProject> Environment, bool bIdentifiers,
	TQueryHandle<FAssertOverrides> Overrides)
{
	using namespace VerseLegacy::Verse::Vst;

	FTestScriptResult Result;
	Result.Path = Path;

	const auto AddOverrideGlitch = [&Result, &Path](const FAssertOverride& Entry, const char* Message)
	{
		FGlitchRecord& Glitch = Result.OverrideGlitches.AddDefaulted_GetRef();
		Glitch.Id = static_cast<uint16>(VerseLegacy::EDiagnostic::ErrSemantic_Internal);
		Glitch.Message = Message;
		Glitch.SnippetPath = Path;
		Glitch.BeginRow = static_cast<uint32>(Entry.Line - 1);
		Glitch.EndRow = static_cast<uint32>(Entry.Line - 1);
	};

	// The entries of the override file that fit the script. The text has their new lines.
	const TConstArrayView<FAssertOverride> Entries = Overrides.Get()->Entries;
	TArray<const FAssertOverride*> EntriesRead;
	if (!Entries.IsEmpty())
	{
		const TArray<uLang::CUTF8StringView> Lines = SplitLines(Context.ReadFile(Path).GetBytes());
		for (const FAssertOverride& Entry : Entries)
		{
			if (IsOldLineAt(Lines, Entry))
			{
				EntriesRead.Add(&Entry);
			}
			else
			{
				AddOverrideGlitch(Entry, "The old line of the entry of the override file is not at this line of the script.");
			}
		}
	}

	// The script is parsed as a snippet of the package the Legacy runner makes for it: newest version, not user code,
	// so filtered, for the Verse VM.
	const TQueryHandleUntyped Text = EntriesRead.IsEmpty() ? Context.ReadFile(Path) : Context.Execute(TestScriptTextQuery, Path, Overrides);
	const FParseSettings ScriptSettings{VerseLegacy::Verse::Version::LatestUnstable, VerseLegacy::VerseFN::UploadedAtFNVersion::Latest};
	const FVstFilterSettings FilterSettings;
	const TQueryHandle<FParsedSnippet> Script = Context.Execute(FilterSnippetQuery, Context.Execute(ParseSnippetQuery, Text, Path, ScriptSettings), FilterSettings);
	const FParsedSnippet* Parsed = Script.Get();
	Result.Glitches = Parsed->Glitches;

	if (Parsed->HasErrors())
	{
		if (!EntriesRead.IsEmpty())
		{
			AddOverrideGlitch(*EntriesRead[0], "The script has errors as the queries read it, with the new lines of its entries of the override file.");
		}
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	// The rows where an assert_semantic_error or an assert_valid starts at the top level, and of those the rows of the asserts
	// that are run with an entry
	TArray<uint32> SemanticAssertRows;
	TArray<uint32> OverriddenRows;

	// The positions in the Vst count from after the byte order mark
	FMemoryView Bytes = Text.GetBytes();
	const uint8* Data = static_cast<const uint8*>(Bytes.GetData());
	if (Bytes.GetSize() >= 3 && Data[0] == 0xef && Data[1] == 0xbb && Data[2] == 0xbf)
	{
		Bytes = Bytes.RightChop(3);
	}
	const uLang::CUTF8StringView Source(static_cast<const char*>(Bytes.GetData()), static_cast<size_t>(Bytes.GetSize()));

	// What each member asks of the queries. A macro of another shape than its assert takes is an error of the script, which the
	// Legacy runner reports and does not run: it asks nothing.
	struct FMemberQueries
	{
		// Null of a member that is no macro with a name
		const Macro* Node = nullptr;
		FExpectedCodes Expected;
		FAssertValidArguments Arguments;

		// The parse of the text of a syntax assert
		TQueryHandle<FParsedSnippet> Text;

		// Of an assert_semantic_error or assert_valid. The analysis is null of a body that is not handled.
		SVstNodeRef MacroRef;
		bool bDependsOnLibrary = false;
		TQueryHandle<FTestAssertBody> Body;
		TQueryHandle<FSnippetGlitches> Analysis;
	};
	TArray<FMemberQueries> MemberQueries;
	MemberQueries.SetNum(Parsed->Members.Num());
	for (int32 MemberIndex = 0; MemberIndex < Parsed->Members.Num(); ++MemberIndex)
	{
		const FParsedSnippetMember& Member = Parsed->Members[MemberIndex];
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

		FMemberQueries& Queries = MemberQueries[MemberIndex];
		Queries.Node = &MacroNode;

		const uLang::CUTF8String& MacroName = MacroIdentifier->GetSourceText();
		bool bHasBody = false;
		if (MacroName == "assert_valid_syntax")
		{
			if (MacroNode.GetChildCount() == 2 && MacroNode.GetClause(0)->GetChildCount() != 0 && HoldsOnlyStrings(*MacroNode.GetClause(0)))
			{
				Queries.Text = ParseAssertText(Context, Member.Member, *MacroNode.GetClause(0), Path);
			}
		}
		else if (MacroName == "assert_syntax_error")
		{
			if (MacroNode.GetChildCount() == 3
				&& MacroNode.GetClause(0)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_of
				&& MacroNode.GetClause(1)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_none
				&& MacroNode.GetClause(1)->GetChildCount() != 0
				&& ReadExpectedCodes(*MacroNode.GetClause(0), Queries.Expected)
				&& HoldsOnlyStrings(*MacroNode.GetClause(1)))
			{
				Queries.Text = ParseAssertText(Context, Member.Member, *MacroNode.GetClause(1), Path);
			}
		}
		else if (MacroName == "assert_semantic_error" && !Environment.IsNullOrEmpty())
		{
			bHasBody = MacroNode.GetChildCount() == 3
				&& MacroNode.GetClause(0)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_of
				&& MacroNode.GetClause(1)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_none
				&& MacroNode.GetClause(1)->GetChildCount() != 0
				&& ReadExpectedCodes(*MacroNode.GetClause(0), Queries.Expected);
		}
		else if (MacroName == "assert_valid" && !Environment.IsNullOrEmpty())
		{
			const bool bNoArguments = MacroNode.GetChildCount() == 2 && MacroNode.GetClause(0)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_none;
			const bool bArguments = MacroNode.GetChildCount() == 3
				&& MacroNode.GetClause(0)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_of
				&& MacroNode.GetClause(1)->GetTag<VerseLegacy::vsyntax::res_t>() == VerseLegacy::vsyntax::res_none
				&& ReadAssertValidArguments(*MacroNode.GetClause(0), Queries.Arguments);
			bHasBody = bNoArguments || bArguments;
		}

		if (bHasBody)
		{
			// TestAssertBodyQuery makes a project of the body
			Queries.MacroRef = SVstNodeRef{Member.Member, MemberVst.GetId(MacroNode)};
			Queries.bDependsOnLibrary = DependsOnLibrary(*MacroIdentifier);
			Queries.Body = Context.ExecuteAndDemand(TestAssertBodyQuery, Queries.MacroRef, TQueryHandle<FDesugaredProject>(Environment), Queries.bDependsOnLibrary);
		}
	}
	for (FMemberQueries& Queries : MemberQueries)
	{
		if (!Queries.Body.Identity.IsZero() && !Queries.Body.Get()->bNotHandled)
		{
			Queries.Analysis = Context.ExecuteAndDemand(TestSemanticAssertQuery, Queries.MacroRef, TQueryHandle<FDesugaredProject>(Environment), Queries.bDependsOnLibrary);
		}
	}

	for (const FMemberQueries& Queries : MemberQueries)
	{
		if (Queries.Node == nullptr)
		{
			continue;
		}
		const Macro& MacroNode = *Queries.Node;
		const uLang::CUTF8String& MacroName = MacroNode.GetName()->As<Identifier>().GetSourceText();
		if (MacroName == "assert_semantic_error" || MacroName == "assert_valid")
		{
			SemanticAssertRows.Add(MacroNode.Whence().BeginRow());
		}

		// Of an assert_semantic_error or assert_valid that does not pass, the glitches its line does not list
		TArray<FGlitchRecord> Unlisted;

		if (MacroName == "assert_valid_syntax")
		{
			if (!Queries.Text.Identity.IsZero())
			{
				FTestAssertResult& Assert = AddAssert(Result, MacroName, MacroNode);
				Assert.Glitches = Queries.Text.Get()->Glitches;
				Assert.bPassed = Assert.Glitches.IsEmpty();
			}
		}
		else if (MacroName == "assert_syntax_error")
		{
			if (!Queries.Text.Identity.IsZero())
			{
				const FExpectedCodes& Expected = Queries.Expected;
				FTestAssertResult& Assert = AddAssert(Result, MacroName, MacroNode);
				Assert.Glitches = Queries.Text.Get()->Glitches;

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
			if (!Queries.Analysis.Identity.IsZero())
			{
				const FExpectedCodes& Expected = Queries.Expected;
				FTestAssertResult& Assert = AddAssert(Result, MacroName, MacroNode);
				const FSnippetGlitches& Analysis = *Queries.Analysis.Get();
				Assert.Glitches = Analysis.Glitches;
				SortByPlace(Assert.Glitches);

				// As ProcessAssertBuildError: the codes in the order they are reported, which for the queries is that of their places
				TArray<uint16> Codes;
				for (const FGlitchRecord& Glitch : Assert.Glitches)
				{
					Codes.Add(VerseLegacy::GetDiagnosticInfo(static_cast<VerseLegacy::EDiagnostic>(Glitch.Id)).ReferenceCode);
				}
				Assert.bPassed = Expected.bAny ? !Codes.IsEmpty() : Codes == Expected.Codes;

				// Of one that does not pass, the glitches the line does not list
				TArray<uint16> Listed = Expected.Codes;
				for (int32 Index = 0; !Assert.bPassed && Index < Codes.Num(); ++Index)
				{
					if (Listed.RemoveSingle(Codes[Index]) == 0)
					{
						Unlisted.Add(Assert.Glitches[Index]);
					}
				}

				AddNotHandledChecks(Assert, Analysis);

				if (bIdentifiers)
				{
					AddBodyIdentifiers(Context, Result, MacroName, MacroNode, Queries.MacroRef, TQueryHandle<FDesugaredProject>(Environment), Queries.bDependsOnLibrary);
				}
			}
		}
		else if (MacroName == "assert_valid" && !Environment.IsNullOrEmpty())
		{
			// TODO: what generating the IR reports. The runner analyzes an assert_valid that far.
			if (!Queries.Analysis.Identity.IsZero())
			{
				const FAssertValidArguments& Arguments = Queries.Arguments;

				// As ProcessValidBuildError: any glitch fails it
				FTestAssertResult& Assert = AddAssert(Result, MacroName, MacroNode);
				const FSnippetGlitches& Analysis = *Queries.Analysis.Get();
				Assert.Glitches = Analysis.Glitches;
				SortByPlace(Assert.Glitches);
				Assert.bPassed = Assert.Glitches.IsEmpty();
				Unlisted = Assert.Glitches.ToArray();

				// As ProcessAssertValid: of a body that built, the uses the arguments expect
				if (Assert.bPassed)
				{
					const auto CheckExpectedUse = [&Assert, &Analysis](const TOptional<bool>& Expected, ETrackedUse Kind, const char* MetadataName)
					{
						const bool bActual = Analysis.Uses.ContainsByPredicate([Kind](const FTrackedUse& Use) { return Use.Kind == Kind; });
						if (bActual)
						{
							Assert.Uses.Add(uLang::CUTF8String("%s", MetadataName));
						}
						if (Expected.IsSet() && Expected.GetValue() != bActual)
						{
							Assert.Errors.Add(uLang::CUTF8String("assert_valid successfully compiled, but with unexpected %s metadata. Expected: %s, Actual: %s", MetadataName,
								Expected.GetValue() ? "true" : "false", bActual ? "true" : "false"));
							Assert.bPassed = false;
						}
					};
					CheckExpectedUse(Arguments.ExpectUseOfExperimentalDefinition, ETrackedUse::Experimental, "use-of-experimental-definitions");
					CheckExpectedUse(Arguments.ExpectUseOfDeprecatedDefinition, ETrackedUse::Deprecated, "use-of-deprecated-definitions");
					CheckExpectedUse(Arguments.ExpectUseOfDiscontinuedDefinition, ETrackedUse::Discontinued, "use-of-discontinued-definitions");
				}
				AddNotHandledChecks(Assert, Analysis);

				if (bIdentifiers)
				{
					AddBodyIdentifiers(Context, Result, MacroName, MacroNode, Queries.MacroRef, TQueryHandle<FDesugaredProject>(Environment), Queries.bDependsOnLibrary);
				}
			}
		}

		// An assert whose line an entry replaces. The entry moves what the body has on that line if the two lines differ in length.
		const FAssertOverride* const* Entry = EntriesRead.FindByPredicate([&MacroNode](const FAssertOverride* Other) { return static_cast<uint32>(Other->Line - 1) == MacroNode.Whence().BeginRow(); });
		if (Entry != nullptr && !Result.Asserts.IsEmpty() && Result.Asserts.Last().Row == MacroNode.Whence().BeginRow() && (MacroName == "assert_semantic_error" || MacroName == "assert_valid"))
		{
			const Clause& Body = *MacroNode.GetClause(MacroNode.GetChildCount() - 2);
			OverriddenRows.Add(MacroNode.Whence().BeginRow());
			Result.Asserts.Last().Override = (*Entry)->Reason;
			if ((*Entry)->Reason == EAssertOverrideReason::Phase || (*Entry)->Reason == EAssertOverrideReason::Decided)
			{
				Result.Asserts.Last().Unlisted = MoveTemp(Unlisted);
				Result.Asserts.Last().OverrideChange = DescribeAssertHeadChange(**Entry);
			}
			Result.Asserts.Last().bOverrideMovesBody = (*Entry)->OldLine.ByteLen() != (*Entry)->NewLine.ByteLen()
				&& Body.GetChildCount() != 0 && Body.GetChildren()[0]->Whence().BeginRow() == MacroNode.Whence().BeginRow();
		}
	}

	for (const FAssertOverride* Entry : EntriesRead)
	{
		const uint32 Row = static_cast<uint32>(Entry->Line - 1);
		if (!SemanticAssertRows.Contains(Row))
		{
			AddOverrideGlitch(*Entry, "No assert_semantic_error or assert_valid starts at this line at the top level of the script, and the line has an entry of the override file.");
		}
		else if (!Environment.IsNullOrEmpty() && !OverriddenRows.Contains(Row))
		{
			AddOverrideGlitch(*Entry, "The queries do not run the assert at this line, which has an entry of the override file.");
		}
	}

	OutHandle.Finalize(MoveTemp(Result));
}
