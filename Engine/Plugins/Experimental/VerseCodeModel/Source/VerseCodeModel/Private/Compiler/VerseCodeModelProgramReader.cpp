// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/VerseCodeModelProgramReader.h"

#include "Api/VerseCodeModelDebug.h"
#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiledProgram.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Compiler/VerseCodeModelProgramMaps.h"
#include "Compiler/VerseCodeModelProjectSourceState.h"
#include "Containers/Set.h"
#include "Containers/VersePath.h"
#include "CoreGlobals.h"
#include "HAL/PlatformTime.h"
#include "Misc/AssertionMacros.h"
#include "Misc/DateTime.h"
#include "Misc/Paths.h"
#include "Misc/StringBuilder.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "ULangUEUtils.h"

#include "Import/VerseCodeModelImport.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Read/VerseCodeModelExtract.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelMemory.h"
#include "VerseCodeModelSubsystem.h"
#include "Write/VerseCodeModelSourceText.h"
#include "Write/VerseCodeModelWrite.h"

#include "uLang/Common/Common.h"
#include "uLang/Semantics/AccessibilityScope.h"
#include "uLang/Semantics/AstPrinter.h"
#include "uLang/Semantics/DataDefinition.h"
#include "uLang/Semantics/Definition.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticEnumeration.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Semantics/SemanticScope.h"
#include "uLang/SourceProject/PackageRole.h"
#include "uLang/SourceProject/SourceProject.h"
#include "uLang/SourceProject/VerseScope.h"
#include "uLang/Syntax/VstNode.h"
#include "VerseCodeModelLog.h"

namespace UE::VerseCodeModel::Private
{
// TODO: Remove once CL 59575684 adds CDefinition::IsAccessibleFromAtLevel and CheckConstructorAccessOf calls it instead.
// CScope::CanAccess is protected, and explicit instantiation skips access checks, so this hands out a pointer to it:
// the constructor check then runs the compiler's own rules rather than a copy of them.
using FScopeCanAccessPtr = bool (uLang::CScope::*)(const uLang::CDefinition&, const uLang::SAccessLevel&) const;

template <FScopeCanAccessPtr Ptr>
struct TScopeCanAccessThief
{
	friend FScopeCanAccessPtr GetScopeCanAccessPtr()
	{
		return Ptr;
	}
};

FScopeCanAccessPtr GetScopeCanAccessPtr();

template struct TScopeCanAccessThief<&uLang::CScope::CanAccess>;

static FVerseCodeModelAccessCheck CheckReadOf(const uLang::CScope& Context, const uLang::CDefinition& Target, const UE::Core::FVersePath& TargetVersePath)
{
	FVerseCodeModelAccessCheck Check;
	Check.bAllowed = Target.IsAccessibleFrom(Context);
	if (!Check.bAllowed)
	{
		Check.Reason = FString::Printf(TEXT("'%s' is accessible %s."), *TargetVersePath, *ToFString(uLang::GetAccessibilityScope(Target).Describe()));
	}
	return Check;
}

/** The check the analyzer's RequireConstructorAccessible makes, of a constructed class and of every supertype alike. */
static FVerseCodeModelAccessCheck CheckConstructorAccessOf(
	const uLang::CScope& Context,
	const uLang::CClass& Class,
	const UE::Core::FVersePath& ClassVersePath,
	const TCHAR* Verb)
{
	FVerseCodeModelAccessCheck Check;
	Check.bAllowed = (Context.*GetScopeCanAccessPtr())(Class, Class.DerivedConstructorAccessLevel());
	if (!Check.bAllowed)
	{
		Check.Reason = FString::Printf(TEXT("'%s' can be %s %s."),
			*ClassVersePath, Verb, *ToFString(uLang::GetConstructorAccessibilityScope(Class).Describe()));
	}
	return Check;
}

/** Through ToClassKind, so that a path and the class extracted from it cannot disagree on what the class is. */
static EVersePathKind ToVersePathKind(const uLang::CClass& Class)
{
	switch (ToClassKind(Class))
	{
	case EVerseCodeModelClassKind::Interface:
		return EVersePathKind::Interface;
	case EVerseCodeModelClassKind::Struct:
		return EVersePathKind::Struct;
	case EVerseCodeModelClassKind::Class:
		break;
	}

	return EVersePathKind::Class;
}

static const TCHAR* GetClausePunctuationName(const Verse::Vst::Clause::EPunctuation Punctuation)
{
	switch (Punctuation)
	{
	case Verse::Vst::Clause::EPunctuation::Braces:      return TEXT("Braces");
	case Verse::Vst::Clause::EPunctuation::Colon:       return TEXT("Colon");
	case Verse::Vst::Clause::EPunctuation::Indentation: return TEXT("Indentation");
	default:                                            return nullptr;
	}
}

static void AppendVstNodeDetail(const Verse::Vst::Node& VstNode, FStringBuilderBase& OutText)
{
	FString LeafText;
	bool bHasLeafText = false;
	// Trap: the node table counts a char literal as an atom, but CharLiteral holds a code point, not a CAtom's text.
	if (const Verse::Vst::CharLiteral* Char = VstNode.AsNullable<Verse::Vst::CharLiteral>())
	{
		LeafText = UE::VerseCodeModel::Private::ToFString(Char->ToString());
		bHasLeafText = true;
	}
	else if (VstNode.GetElementInfo().bIsCAtom)
	{
		LeafText = UE::VerseCodeModel::Private::ToFString(static_cast<const Verse::Vst::CAtom&>(VstNode).GetSourceText());
		bHasLeafText = true;
	}

	if (bHasLeafText)
	{
		// Escaped so a string literal or comment spanning lines cannot break the one-line-per-node layout.
		OutText.Appendf(TEXT("  \"%ls\""), *LeafText.ReplaceCharWithEscapedChar());
	}
	else if (const Verse::Vst::Clause* Clause = VstNode.AsNullable<Verse::Vst::Clause>())
	{
		OutText.Append(TEXT("  "));
		OutText.Append(UE::VerseCodeModel::Private::ToFString(uLang::MacroClauseFormAsCString(Clause->GetForm())));
		if (const TCHAR* PunctuationName = GetClausePunctuationName(Clause->GetPunctuation()))
		{
			OutText.Append(TEXT(", "));
			OutText.Append(PunctuationName);
		}
	}

	// The line-break trivia, which is what a reprint spends: where blank lines come from when a file grows them.
	if (VstNode.HasNewLinesBefore() || VstNode.HasNewLinesAfter())
	{
		OutText.Appendf(TEXT("  nl:%d/%d"), VstNode.NumNewLinesBefore(), VstNode.NumNewLinesAfter());
	}
}

static void AppendVstTreeText(const Verse::Vst::Node& VstNode, const TCHAR* Label, int32 Depth, FStringBuilderBase& OutText)
{
	for (int32 Index = 0; Index < Depth; ++Index)
	{
		OutText.Append(TEXT("  "));
	}

	if (Label != nullptr)
	{
		OutText.Append(Label);
		OutText.Append(TEXT(": "));
	}

	OutText.Append(UE::VerseCodeModel::Private::ToFString(Verse::Vst::GetNodeTypeName(VstNode.GetElementType())));

	OutText.Appendf(TEXT("   [%d:%d]"),
		static_cast<int32>(VstNode.Whence().BeginRow()) + 1,
		static_cast<int32>(VstNode.Whence().BeginColumn()) + 1);

	AppendVstNodeDetail(VstNode, OutText);
	OutText.Append(TEXT("\n"));

	if (VstNode.GetAux().IsValid())
	{
		AppendVstTreeText(*VstNode.GetAux(), TEXT("aux"), Depth + 1, OutText);
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : VstNode.GetChildren())
	{
		AppendVstTreeText(*Child, nullptr, Depth + 1, OutText);
	}
}

static void GatherTransitive(
	const UE::VerseCodeModel::FProgramMaps& Maps,
	const TMap<int32, TArray<int32>>& Edges,
	const UE::Core::FVersePath& VersePath,
	TArray<UE::Core::FVersePath>& OutVersePaths)
{
	const int32 PathId = Maps.FindPathId(VersePath);
	if (PathId == INDEX_NONE)
	{
		return;
	}

	// Seeded with the queried path so that inheritance cycling back to it - a compile error, but one
	// the semantic program still holds - neither loops forever nor reports the type as its own.
	TSet<int32> Seen;
	Seen.Add(PathId);

	TArray<int32> Pending;
	Pending.Add(PathId);

	while (!Pending.IsEmpty())
	{
		const TArray<int32>* Adjacent = Edges.Find(Pending.Pop());
		if (Adjacent == nullptr)
		{
			continue;
		}

		for (const int32 Next : *Adjacent)
		{
			bool bSeenAlready = false;
			Seen.Add(Next, &bSeenAlready);
			if (bSeenAlready)
			{
				continue;
			}

			OutVersePaths.Add(Maps.GetPath(Next));
			Pending.Add(Next);
		}
	}
}
}

FVerseCodeModelProgramReader::FVerseCodeModelProgramReader(FPrivateToken, TSharedRef<FVerseCodeModelCompiler> InCompiler)
	: Compiler(MoveTemp(InCompiler))
{
	CompileStartedHandle = Compiler->OnCompileStarted().AddRaw(this, &FVerseCodeModelProgramReader::HandleCompileStarted);
	CompileFinishedHandle = Compiler->OnCompileFinished().AddRaw(this, &FVerseCodeModelProgramReader::HandleBuildComplete);

	// The compiler may already hold a program, in which case no compile event is coming for it.
	if (const TSharedPtr<IVerseCodeModelProgram> Program = Compiler->GetProgram().Pin())
	{
		bLastBuildFailed = !Program->Succeeded();
	}

	// The editor's reader is made before every module has loaded, when the native packages cannot be compiled yet: the
	// first read after that compiles them.
	CompileNativePackagesProgram();
	BuildCaches();
}

bool FVerseCodeModelProgramReader::CompileNativePackagesProgram() const
{
	if (bBuildInFlight || NativePackagesProgram.IsValid() || Compiler->GetProgram().IsValid() || !IsEngineStartupModuleLoadingComplete())
	{
		return false;
	}

	const double StartSeconds = FPlatformTime::Seconds();
	FVerseCodeModelBuildInputs Inputs;
	Inputs.PackageMode = EVerseCodeModelPackageMode::NativePackagesOnly;
	NativePackagesProgram = FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs))->Compile();

	UE_LOGF(LogVerseCodeModel, Log, "The Verse program of the native packages %ls in %.3f s, %d diagnostic(s).",
		NativePackagesProgram->Succeeded() ? TEXT("compiled") : TEXT("failed to compile"), FPlatformTime::Seconds() - StartSeconds, NativePackagesProgram->GetDiagnostics().Num());
	if (!NativePackagesProgram->Succeeded())
	{
		UE_LOGF(LogVerseCodeModel, Warning, "The code model reads nothing while its compiler has no program: the native packages failed to compile.");
		for (const FVerseCodeModelDiagnostic& Diagnostic : NativePackagesProgram->GetDiagnostics())
		{
			UE_CLOGF(Diagnostic.bIsError, LogVerseCodeModel, Warning, "  %ls(%d:%d): %ls", *Diagnostic.Path, Diagnostic.Line, Diagnostic.Column, *Diagnostic.Message);
		}
	}
	return true;
}

FVerseCodeModelProgramReader::~FVerseCodeModelProgramReader()
{
	// AddRaw does not survive this object, and the compiler can outlive it.
	Compiler->OnCompileStarted().Remove(CompileStartedHandle);
	Compiler->OnCompileFinished().Remove(CompileFinishedHandle);

	FlushCaches();
}

void FVerseCodeModelProgramReader::EnsureProgramRead() const
{
	// Silently: a program appearing under a read is no program change to the listeners, and the read returns what it finds.
	if (CompileNativePackagesProgram() && !Caches.bRebuilding)
	{
		RebuildCaches();
	}
}

void FVerseCodeModelProgramReader::HandleCompileStarted()
{
	// The caches are unsynchronised on purpose: assert the assumption rather than let an off-thread compile corrupt
	// them silently.
	check(IsInGameThread());

	// Rebuilt here rather than on completion: a compile releases the previous program at its start, so every cached
	// pointer is dangling from this moment on. Emptied silently: the model refreshes its instances on a program change,
	// which a build starting is not.
	bBuildInFlight = true;
	RebuildCaches();
}

void FVerseCodeModelProgramReader::HandleBuildComplete(bool bSucceeded, bool bCompiledAnything)
{
	check(IsInGameThread());

	bBuildInFlight = false;

	// A build that compiled nothing left the program as it was, so it leaves the state as it was: Solaris skips
	// compiling sources that match the last successful build, even when a failed build has replaced the program since.
	if (bCompiledAnything)
	{
		bLastBuildFailed = !bSucceeded;
		// Read only until the compiler's first program, which this build provided; a build that compiled nothing may
		// have left none, so it stays for that, as it does for a build whose program was released.
		if (Compiler->GetProgram().IsValid())
		{
			NativePackagesProgram.Reset();
		}
	}
	else
	{
		UE_CLOGF(bLastBuildFailed, LogVerseCodeModel, Log,
			"A Verse build compiled nothing, so the program is still the one the last failed build left; the code model stays read-only.");
	}

	// Built from a failed program too: nothing better is left, since the build freed the previous one at its start, and
	// the source text it still resolves is what the user needs to fix the build.
	BuildCaches();
}

EVerseCodeModelState FVerseCodeModelProgramReader::GetState() const
{
	if (bBuildInFlight)
	{
		return EVerseCodeModelState::Building;
	}

	return bLastBuildFailed ? EVerseCodeModelState::LastBuildFailed : EVerseCodeModelState::Available;
}

const Verse::Vst::Node* FVerseCodeModelProgramReader::ResolveVstNode(const UE::Core::FVersePath& VersePath) const
{
	const uLang::CDefinition* Definition = ResolveDefinition(VersePath);
	const uLang::CExpressionBase* Ast = Definition != nullptr ? Definition->GetAstNode() : nullptr;
	return Ast != nullptr ? Ast->GetMappedVstNode() : nullptr;
}

const uLang::ISourceSnippet* FVerseCodeModelProgramReader::ResolveSnippet(const UE::Core::FVersePath& VersePath, bool& bOutFromDigest) const
{
	bOutFromDigest = false;

	const Verse::Vst::Node* Vst = ResolveVstNode(VersePath);
	if (Vst == nullptr)
	{
		return nullptr;
	}

	if (bBuildInFlight)
	{
		return nullptr;
	}

	const TSharedPtr<const UE::VerseCodeModel::FCompiledProgram> Compiled = GetCompiledProgram();
	if (!Compiled.IsValid())
	{
		return nullptr;
	}

	// Compared as the compiler stores them, with no path normalization: both sides come from the same
	// build, and normalizing only risks making two equal paths look different.
	const uLang::CUTF8String& SnippetPath = Vst->GetSnippetPath();

	const uLang::ISourceSnippet* Found = nullptr;
	for (const uLang::CSourceProject::SPackage& Entry : Compiled->GetSourceProject()->_Packages)
	{
		if (!Entry._Package.IsValid())
		{
			continue;
		}

		// VisitAll covers submodules, which is where a subfolder's snippets live.
		Entry._Package->_RootModule->VisitAll(
			[&SnippetPath, &Found](const uLang::CSourceModule& Module) -> bool
			{
				for (const uLang::TSRef<uLang::ISourceSnippet>& Snippet : Module._SourceSnippets)
				{
					if (Snippet->GetPath() == SnippetPath)
					{
						Found = &*Snippet;
						return false;
					}
				}
				return true;
			});

		if (Found != nullptr)
		{
			break;
		}

		// A digest-loaded package keeps its snippet on the package's digest rather than in the module
		// tree, so the walk above finds nothing for anything that came from a digest.
		const uLang::TOptional<uLang::CSourcePackage::SVersionedDigest>& Digest = Entry._Package->_Digest;
		if (Digest.IsSet() && Digest->_Snippet->GetPath() == SnippetPath)
		{
			Found = &*Digest->_Snippet;
			bOutFromDigest = true;
			break;
		}
	}

	return Found;
}

FString FVerseCodeModelProgramReader::GetSourceText(const UE::Core::FVersePath& VersePath) const
{
	bool bFromDigest = false;
	const uLang::ISourceSnippet* Snippet = ResolveSnippet(VersePath, bFromDigest);
	if (Snippet == nullptr)
	{
		return FString();
	}

	const uLang::TOptional<uLang::CUTF8String> Text = Snippet->GetText();
	if (!Text.IsSet())
	{
		// Distinguishes "no snippet for this path" from "snippet found but it has no text" - the empty
		// FString alone cannot tell the caller which.
		UE_LOGF(LogVerseCodeModel, Warning,
			"Snippet '%ls' has no text (fromDigest %d, inMemoryOnly %d).",
			*UE::VerseCodeModel::Private::ToFString(Snippet->GetPath()),
			bFromDigest ? 1 : 0,
			Snippet->IsInMemoryOnly() ? 1 : 0);
		return FString();
	}

	return UE::VerseCodeModel::Private::ToFString(*Text);
}

bool FVerseCodeModelProgramReader::FindDeclarationRange(const UE::Core::FVersePath& VersePath, FVerseCodeModelTextRange& OutRange) const
{
	const Verse::Vst::Node* Vst = ResolveVstNode(VersePath);
	if (Vst == nullptr || Vst->Whence().IsEmpty())
	{
		return false;
	}

	const Verse::SLocus& Whence = Vst->Whence();
	OutRange.StartLine = static_cast<int32>(Whence.BeginRow());
	OutRange.StartColumn = static_cast<int32>(Whence.BeginColumn());
	OutRange.EndLine = static_cast<int32>(Whence.EndRow());
	OutRange.EndColumn = static_cast<int32>(Whence.EndColumn());
	return true;
}

uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> FVerseCodeModelProgramReader::GetSnippetVstRoot(const UE::Core::FVersePath& VersePath) const
{
	bool bFromDigest = false;
	if (ResolveSnippet(VersePath, bFromDigest) == nullptr)
	{
		return uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>();
	}

	// The root above the definition's own Vst, not the snippet's: a build that compiles nothing still gives the IDE
	// a new, unparsed source project, whose snippet at the same path has no Vst, while the program's Vst stays alive.
	const Verse::Vst::Snippet* Root = ResolveVstNode(VersePath)->FindSnippet();
	if (Root == nullptr)
	{
		return uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>();
	}

	return uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>(Verse::Vst::TNodeRef<Verse::Vst::Snippet>::MakeSharedFromThis(Root));
}

TSharedPtr<const UE::VerseCodeModel::FSourceText> FVerseCodeModelProgramReader::FindVerifiedSourceText(const Verse::Vst::Snippet& Root) const
{
	const FCaches::FVerifiedSourceText* Found = Caches.VerifiedSourceTexts.Find(&Root);
	return Found != nullptr ? Found->SourceText : TSharedPtr<const UE::VerseCodeModel::FSourceText>();
}

void FVerseCodeModelProgramReader::KeepVerifiedSourceText(const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Root, TSharedRef<const UE::VerseCodeModel::FSourceText> SourceText) const
{
	Caches.VerifiedSourceTexts.Emplace(&*Root, FCaches::FVerifiedSourceText{ Root, MoveTemp(SourceText), FString(), {}, {} });
}

const FString* FVerseCodeModelProgramReader::FindSourceTextMismatch(const Verse::Vst::Snippet& Root) const
{
	const FCaches::FVerifiedSourceText* Found = Caches.VerifiedSourceTexts.Find(&Root);
	return Found != nullptr && !Found->SourceText.IsValid() ? &Found->Mismatch : nullptr;
}

void FVerseCodeModelProgramReader::KeepSourceTextMismatch(const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Root, FString Mismatch) const
{
	Caches.VerifiedSourceTexts.Emplace(&*Root, FCaches::FVerifiedSourceText{ Root, nullptr, MoveTemp(Mismatch), {}, {} });
}

TSet<const Verse::Vst::Node*>* FVerseCodeModelProgramReader::FindReparsedDefinitions(const Verse::Vst::Snippet& Root) const
{
	FCaches::FVerifiedSourceText* Found = Caches.VerifiedSourceTexts.Find(&Root);
	return Found != nullptr && Found->SourceText.IsValid() ? &Found->ReparsedDefinitions : nullptr;
}

FVerseCodeModelProgramReader::FResultParse* FVerseCodeModelProgramReader::FindResultParse(const Verse::Vst::Snippet& Root, bool bWithFunctionDifferences) const
{
	FCaches::FVerifiedSourceText* Found = Caches.VerifiedSourceTexts.Find(&Root);
	return Found != nullptr && Found->SourceText.IsValid() ? &Found->ResultParses[bWithFunctionDifferences ? 1 : 0] : nullptr;
}

bool FVerseCodeModelProgramReader::IsSourceTextEditable(const UE::Core::FVersePath& VersePath) const
{
	bool bFromDigest = false;
	const uLang::ISourceSnippet* Snippet = ResolveSnippet(VersePath, bFromDigest);

	// A digest is never editable whatever it reports: amalgamation rewrites several package digests into
	// one file, so the path a digest snippet carries is the pre-amalgamation name and does not exist.
	return Snippet != nullptr && !bFromDigest && !Snippet->IsInMemoryOnly();
}

void FVerseCodeModelProgramReader::FlushCaches() const
{
	// Empty rather than Reset, at the cost of reallocating the tables on each build: the memory report then tracks
	// what the caches hold now, not the largest build they have held.
	Caches.EmptyMaps();
	Caches.VerifiedSourceTexts.Empty();
}

void FVerseCodeModelProgramReader::BuildCaches() const
{
	RebuildCaches();

	ModelChangedEvent.Broadcast();
}

void FVerseCodeModelProgramReader::RebuildCaches() const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FVerseCodeModelProgramReader::RebuildCaches);
	TGuardValue<bool> RebuildingGuard(Caches.bRebuilding, true);

	// Recorded before any broadcast: listeners refresh on it and read the report straight away.
	const double StartSeconds = FPlatformTime::Seconds();
	auto RecordCacheBuild = [this, StartSeconds]()
	{
		Caches.LastBuildSeconds = FPlatformTime::Seconds() - StartSeconds;
		Caches.bLastBuildOffGameThread = false;
		Caches.LastBuildTime = FDateTime::UtcNow();
	};

	FlushCaches();

	const TSharedPtr<IVerseCodeModelProgram> ProgramRead = GetProgramRead();
	if (!ProgramRead.IsValid())
	{
		RecordCacheBuild();
		return;
	}

	UE::VerseCodeModel::FCompiledProgram& CompiledProgram = UE::VerseCodeModel::FCompiledProgram::Get(*ProgramRead);
	if (const TUniquePtr<UE::VerseCodeModel::FProgramMaps> PrebuiltMaps = CompiledProgram.TakePrebuiltMaps())
	{
		static_cast<UE::VerseCodeModel::FProgramMaps&>(Caches) = MoveTemp(*PrebuiltMaps);

		// The sweep's own time, not the time of the move above: what the report shows is what filling the maps cost.
		RecordCacheBuild();
		Caches.LastBuildSeconds = CompiledProgram.GetPrebuiltMapsSeconds();
		Caches.bLastBuildOffGameThread = true;
		return;
	}

	UE::VerseCodeModel::BuildProgramMaps(CompiledProgram.GetSemanticProgram(), Caches);
	RecordCacheBuild();
}

const uLang::CSemanticProgram* FVerseCodeModelProgramReader::GetSemanticProgram() const
{
	const TSharedPtr<const UE::VerseCodeModel::FCompiledProgram> Compiled = GetCompiledProgram();
	if (!Compiled.IsValid())
	{
		return nullptr;
	}

	return &Compiled->GetSemanticProgram();
}

TSharedPtr<const UE::VerseCodeModel::FCompiledProgram> FVerseCodeModelProgramReader::GetCompiledProgram() const
{
	return StaticCastSharedPtr<const UE::VerseCodeModel::FCompiledProgram>(GetProgramRead());
}

TSharedPtr<IVerseCodeModelProgram> FVerseCodeModelProgramReader::GetProgramRead() const
{
	// Nothing while a build is in flight: the compiler released its program at the build's start, and nothing reads the
	// model inside a build.
	if (bBuildInFlight)
	{
		return nullptr;
	}

	// The native packages' program stands in before the compiler's first program: what the compiler's program holds of
	// those packages, it holds already. A failed program is read for what the build left; the model decides what may be
	// extracted from it.
	EnsureProgramRead();
	const TSharedPtr<IVerseCodeModelProgram> Own = Compiler->GetProgram().Pin();
	const bool bNativeStandsIn = NativePackagesProgram.IsValid() && NativePackagesProgram->Succeeded();
	return Own.IsValid() ? Own : bNativeStandsIn ? NativePackagesProgram : nullptr;
}

bool FVerseCodeModelProgramReader::IsAvailable() const
{
	return !bBuildInFlight && Compiler->GetProgram().IsValid();
}

bool FVerseCodeModelProgramReader::HasProgram() const
{
	return GetSemanticProgram() != nullptr;
}

bool FVerseCodeModelProgramReader::HasVersePath(const UE::Core::FVersePath& VersePath) const
{
	return ResolveClass(VersePath) != nullptr;
}

const uLang::CClass* FVerseCodeModelProgramReader::ResolveClass(const UE::Core::FVersePath& VersePath) const
{
	EnsureProgramRead();
	const UE::VerseCodeModel::FProgramPathEntry* Found = Caches.FindEntry(VersePath);
	return Found != nullptr ? Found->Class : nullptr;
}

const uLang::CDataDefinition* FVerseCodeModelProgramReader::ResolveField(const UE::Core::FVersePath& VersePath) const
{
	if (!VersePath.IsValid())
	{
		return nullptr;
	}

	EnsureProgramRead();
	if (const UE::VerseCodeModel::FProgramPathEntry* Found = Caches.FindEntry(VersePath); Found != nullptr && Found->Field != nullptr)
	{
		return Found->Field;
	}

	// A module's data definition: the sweep keys only classes' fields, and a module's is found among its definitions.
	const uLang::CDefinition* Definition = ResolveDefinition(VersePath);
	const uLang::CDataDefinition* Data = Definition != nullptr ? Definition->AsNullable<uLang::CDataDefinition>() : nullptr;
	return Data != nullptr && Data->_EnclosingScope.GetLogicalScope().GetKind() == uLang::CScope::EKind::Module ? Data : nullptr;
}

const uLang::CDefinition* FVerseCodeModelProgramReader::ResolveDefinition(const UE::Core::FVersePath& VersePath) const
{
	EnsureProgramRead();
	const UE::VerseCodeModel::FProgramPathEntry* Found = Caches.FindEntry(VersePath);
	return Found != nullptr ? Found->Definition : nullptr;
}

void FVerseCodeModelProgramReader::GatherClassVersePaths(const UE::Core::FVersePath& RootVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	if (!RootVersePath.IsValid())
	{
		return;
	}

	// IsBaseOf rather than a prefix match, so that a root only matches on whole path steps - /a/bc is not
	// under /a/b.
	for (const int32 ClassId : Caches.ClassIds)
	{
		const UE::Core::FVersePath& ClassVersePath = Caches.GetPath(ClassId);
		if (ClassVersePath != RootVersePath && RootVersePath.IsBaseOf(ClassVersePath))
		{
			OutVersePaths.Add(ClassVersePath);
		}
	}
}

void FVerseCodeModelProgramReader::GatherClassVersePathsWithAttribute(const UE::Core::FVersePath& AttributeClassVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	const uLang::CClass* AttributeClass = ResolveClass(AttributeClassVersePath);
	const uLang::CSemanticProgram* Program = GetSemanticProgram();
	if (AttributeClass == nullptr || Program == nullptr)
	{
		return;
	}

	for (const int32 ClassId : Caches.ClassIds)
	{
		const uLang::CDefinition* Definition = Caches.GetEntry(ClassId).Class->Definition();
		if (Definition == nullptr)
		{
			continue;
		}

		for (const uLang::SAttribute& Attribute : Definition->GetPrototypeDefinition()->GetAttributes()._Attributes)
		{
			if (Attribute._Type == uLang::SAttribute::EType::Attribute
				&& UE::VerseCodeModel::Private::GetExpressionClass(*Attribute._Expression, *Program) == AttributeClass)
			{
				OutVersePaths.Add(Caches.GetPath(ClassId));
				break;
			}
		}
	}
}

void FVerseCodeModelProgramReader::GatherAllClassVersePaths(TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	Caches.AppendPaths(Caches.ClassIds, OutVersePaths);
}

int32 FVerseCodeModelProgramReader::GetClassSlotNum() const
{
	return Caches.ClassIds.Num();
}

void FVerseCodeModelProgramReader::GatherClassVersePathsAtSlots(int32 FirstSlot, int32 Num, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	const int32 End = FMath::Min(FirstSlot + Num, Caches.ClassIds.Num());
	if (FirstSlot < End)
	{
		Caches.AppendPaths(MakeConstArrayView(Caches.ClassIds).Slice(FirstSlot, End - FirstSlot), OutVersePaths);
	}
}

void FVerseCodeModelProgramReader::GatherAllModuleVersePaths(TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	GatherModuleVersePathsAtSlots(0, GetModuleSlotNum(), OutVersePaths);
}

int32 FVerseCodeModelProgramReader::GetModuleSlotNum() const
{
	EnsureProgramRead();
	return Caches.ModuleChildren.GetMaxIndex();
}

void FVerseCodeModelProgramReader::GatherModuleVersePathsAtSlots(int32 FirstSlot, int32 Num, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	EnsureProgramRead();

	const int32 End = FMath::Min(FirstSlot + Num, Caches.ModuleChildren.GetMaxIndex());
	for (int32 Slot = FirstSlot; Slot < End; ++Slot)
	{
		const FSetElementId Id = FSetElementId::FromInteger(Slot);
		if (!Caches.ModuleChildren.IsValidId(Id))
		{
			continue;
		}

		// The keys also hold the parents of nested classes, which are classes.
		const int32 PathId = Caches.ModuleChildren.Get(Id).Key;
		const uLang::CDefinition* Definition = Caches.GetEntry(PathId).Definition;
		if (Definition != nullptr && Definition->GetKind() == uLang::CDefinition::EKind::Module)
		{
			OutVersePaths.Add(Caches.GetPath(PathId));
		}
	}
}

bool FVerseCodeModelProgramReader::IsFromDigest(const UE::Core::FVersePath& VersePath) const
{
	bool bFromDigest = false;
	ResolveSnippet(VersePath, bFromDigest);
	return bFromDigest;
}

void FVerseCodeModelProgramReader::GatherAllNamedTypeVersePaths(TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	GatherAllClassVersePaths(OutVersePaths);

	for (const TPair<UE::Core::FVersePath, UE::VerseCodeModel::FProgramPathEntry>& Entry : Caches.Paths)
	{
		const uLang::CDefinition* Definition = Entry.Value.Definition;
		if (Definition != nullptr
			&& (Definition->GetKind() == uLang::CDefinition::EKind::Enumeration || Definition->GetKind() == uLang::CDefinition::EKind::TypeAlias))
		{
			OutVersePaths.Add(Entry.Key);
		}
	}
}

bool FVerseCodeModelProgramReader::CanInstantiateClass(const UE::Core::FVersePath& VersePath) const
{
	return UE::VerseCodeModel::FExtractor::CanInstantiateClass(*this, VersePath);
}

TArray<FVerseCodeModelType> FVerseCodeModelProgramReader::ExtractTypeParameters(const UE::Core::FVersePath& VersePath) const
{
	return UE::VerseCodeModel::FExtractor::ExtractTypeParameters(*this, VersePath);
}

bool FVerseCodeModelProgramReader::IsClassAdmittedBySubtype(const UE::Core::FVersePath& VersePath, EVerseCodeModelSubtypeConstraint Constraint) const
{
	const uLang::CClass* Class = ResolveClass(VersePath);
	if (Class == nullptr)
	{
		return true;
	}

	switch (Constraint)
	{
	case EVerseCodeModelSubtypeConstraint::None:
		return true;
	case EVerseCodeModelSubtypeConstraint::Castable:
		return Class->IsCastable();
	case EVerseCodeModelSubtypeConstraint::Concrete:
		return Class->IsConcrete();
	case EVerseCodeModelSubtypeConstraint::CastableConcrete:
		return Class->IsCastable() && Class->IsConcrete();
	}

	checkf(false, TEXT("A subtype constraint with no case: %d."), static_cast<int32>(Constraint));
	return false;
}

void FVerseCodeModelProgramReader::GatherConstantVersePaths(const FVerseCodeModelType& Type, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	if (!Type.IsValid())
	{
		return;
	}

	for (const TPair<UE::Core::FVersePath, UE::VerseCodeModel::FProgramPathEntry>& Entry : Caches.Paths)
	{
		const uLang::CDataDefinition* Data = Entry.Value.Definition != nullptr ? Entry.Value.Definition->AsNullable<uLang::CDataDefinition>() : nullptr;
		// A module's own, or a file's at its top level, which sit in a part of the module or in the snippet itself.
		const uLang::CScope::EKind ScopeKind = Data != nullptr ? Data->_EnclosingScope.GetKind() : uLang::CScope::EKind::Program;
		const bool bInModule = ScopeKind == uLang::CScope::EKind::Module || ScopeKind == uLang::CScope::EKind::ModulePart || ScopeKind == uLang::CScope::EKind::Snippet;
		if (Data == nullptr || !bInModule || Data->IsVar())
		{
			continue;
		}

		if (UE::VerseCodeModel::FExtractor::ExtractDeclaredType(*Data) == Type)
		{
			OutVersePaths.Add(Entry.Key);
		}
	}
}

void FVerseCodeModelProgramReader::GatherEnumerators(const UE::Core::FVersePath& EnumerationVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	const uLang::CDefinition* Definition = ResolveDefinition(EnumerationVersePath);
	const uLang::CEnumeration* Enumeration = Definition != nullptr ? Definition->AsNullable<uLang::CEnumeration>() : nullptr;
	if (Enumeration == nullptr)
	{
		return;
	}

	for (const uLang::TSRef<uLang::CDefinition>& Member : Enumeration->GetDefinitions())
	{
		if (Member->AsNullable<uLang::CEnumerator>() != nullptr)
		{
			OutVersePaths.Add(UE::VerseCodeModel::Private::GetVersePath(*Member));
		}
	}
}

FVerseCodeModelAccessCheck FVerseCodeModelProgramReader::CheckClassEffects(const FVerseCodeModelEffectSet& Effects) const
{
	FVerseCodeModelAccessCheck Check;
	const uLang::CSemanticProgram* Program = GetSemanticProgram();
	if (Program == nullptr)
	{
		Check.Reason = TEXT("There is no program to check the effects against.");
		return Check;
	}

	uLang::TArray<const uLang::CClass*> EffectClasses;
	for (const EVerseCodeModelEffect Effect : Effects.ToArray())
	{
		const uLang::CClass* EffectClass = UE::VerseCodeModel::Private::GetEffectClass(*Program, Effect);
		if (EffectClass == nullptr)
		{
			Check.Reason = FString::Printf(TEXT("The program has no <%s> effect."), LexToString(Effect));
			return Check;
		}

		// The compiler lets a class state nothing beyond <transacts>.
		const uLang::TOptional<uLang::SEffectSet> Alone = Program->ConvertEffectClassesToEffectSet({ EffectClass }, uLang::EffectSets::ClassAndInterfaceDefault);
		if (!Alone.IsSet() || (*Alone & ~uLang::EffectSets::Transacts) != uLang::EffectSets::Bot)
		{
			Check.Reason = FString::Printf(TEXT("<%s> is not allowed on a class, which may state <transacts> at most."), LexToString(Effect));
			return Check;
		}

		EffectClasses.Add(EffectClass);
	}

	uLang::SConvertEffectClassesToEffectSetError Error;
	if (!Program->ConvertEffectClassesToEffectSet(EffectClasses, uLang::EffectSets::ClassAndInterfaceDefault, &Error).IsSet())
	{
		Check.Reason = Error.InvalidPairs.IsEmpty()
			? FString(TEXT("The compiler does not accept these effects together."))
			: FString::Printf(TEXT("<%s> and <%s> cannot be stated together."),
				*UE::VerseCodeModel::Private::ToFString(Error.InvalidPairs[0].First->AsNameCString()),
				*UE::VerseCodeModel::Private::ToFString(Error.InvalidPairs[0].Second->AsNameCString()));
		return Check;
	}

	Check.bAllowed = true;
	return Check;
}

FVerseCodeModelEffectSet FVerseCodeModelProgramReader::GetClassEffects(const UE::Core::FVersePath& VersePath) const
{
	const uLang::CSemanticProgram* Program = GetSemanticProgram();
	const uLang::CClass* Class = Program != nullptr ? ResolveClass(VersePath) : nullptr;
	return Class != nullptr ? UE::VerseCodeModel::Private::ExtractClassEffects(*Program, *Class) : FVerseCodeModelEffectSet();
}

/** What constructing a class that states Effects may do; unset for effects the program lacks or refuses together. */
static uLang::TOptional<uLang::SEffectSet> ConvertClassEffects(const uLang::CSemanticProgram& Program, const FVerseCodeModelEffectSet& Effects)
{
	uLang::TArray<const uLang::CClass*> EffectClasses;
	for (const EVerseCodeModelEffect Effect : Effects.ToArray())
	{
		const uLang::CClass* EffectClass = UE::VerseCodeModel::Private::GetEffectClass(Program, Effect);
		if (EffectClass == nullptr)
		{
			return uLang::TOptional<uLang::SEffectSet>();
		}

		EffectClasses.Add(EffectClass);
	}

	return Program.ConvertEffectClassesToEffectSet(EffectClasses, uLang::EffectSets::ClassAndInterfaceDefault);
}

bool FVerseCodeModelProgramReader::DoClassEffectsAllocate(const FVerseCodeModelEffectSet& Effects) const
{
	const uLang::CSemanticProgram* Program = GetSemanticProgram();
	const uLang::TOptional<uLang::SEffectSet> Converted = Program != nullptr ? ConvertClassEffects(*Program, Effects) : uLang::TOptional<uLang::SEffectSet>();
	return !Converted.IsSet() || (*Converted)[uLang::EEffect::allocates];
}

bool FVerseCodeModelProgramReader::DoClassEffectsCover(const FVerseCodeModelEffectSet& Effects, const FVerseCodeModelEffectSet& CoveredEffects) const
{
	const uLang::CSemanticProgram* Program = GetSemanticProgram();
	if (Program == nullptr)
	{
		return true;
	}

	const uLang::TOptional<uLang::SEffectSet> Converted = ConvertClassEffects(*Program, Effects);
	const uLang::TOptional<uLang::SEffectSet> Covered = ConvertClassEffects(*Program, CoveredEffects);
	return !Converted.IsSet() || !Covered.IsSet() || (*Covered & ~*Converted) == uLang::EffectSets::Bot;
}

bool FVerseCodeModelProgramReader::CanClassOrInterfaceStatePredicts(const UE::Core::FVersePath& VersePath) const
{
	const uLang::CClass* Class = ResolveClass(VersePath);
	return Class == nullptr || Class->CanAccessEpicInternal();
}

TOptional<EVerseCodeModelClassKind> FVerseCodeModelProgramReader::GetClassKind(const UE::Core::FVersePath& VersePath) const
{
	const uLang::CClass* Class = ResolveClass(VersePath);
	return Class != nullptr ? UE::VerseCodeModel::Private::ToClassKind(*Class) : TOptional<EVerseCodeModelClassKind>();
}

EVersePathKind FVerseCodeModelProgramReader::GetVersePathKind(const UE::Core::FVersePath& VersePath) const
{
	// Straight off the cached definitions, at most two map lookups: a caller filtering a list of every class in
	// the program asks this thousands of times, and extracting each one to ask would be hopeless.
	const uLang::CDefinition* Definition = ResolveDefinition(VersePath);
	if (Definition == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' resolves to no definition in the Verse program (available: %ls, %d definitions cached).",
			*VersePath, IsAvailable() ? TEXT("yes") : TEXT("no"), Caches.Paths.Num());
		return EVersePathKind::Unknown;
	}

	switch (Definition->GetKind())
	{
	case uLang::CDefinition::EKind::Class:
	{
		if (const uLang::CClass* Class = ResolveClass(VersePath))
		{
			return UE::VerseCodeModel::Private::ToVersePathKind(*Class);
		}

		// Both are filled by the same sweep, so this means it gave the class and its definition different paths.
		UE_LOGF(LogVerseCodeModel, Warning, "'%ls' is a class definition the class cache does not hold (%d classes cached), so its kind is unknown.",
			*VersePath, Caches.ClassIds.Num());
		return EVersePathKind::Unknown;
	}
	case uLang::CDefinition::EKind::Data:
		return EVersePathKind::Data;
	case uLang::CDefinition::EKind::Enumeration:
		return EVersePathKind::Enumeration;
	case uLang::CDefinition::EKind::Enumerator:
		return EVersePathKind::Enumerator;
	case uLang::CDefinition::EKind::Function:
		return EVersePathKind::Function;
	case uLang::CDefinition::EKind::Module:
		return EVersePathKind::Module;
	case uLang::CDefinition::EKind::ModuleAlias:
		return EVersePathKind::ModuleAlias;
	case uLang::CDefinition::EKind::TypeAlias:
		return EVersePathKind::TypeAlias;
	case uLang::CDefinition::EKind::TypeVariable:
		return EVersePathKind::TypeVariable;
	case uLang::CDefinition::EKind::Union:
		return EVersePathKind::Union;
	case uLang::CDefinition::EKind::UnionVariant:
		return EVersePathKind::UnionVariant;
	}

	UE_LOGF(LogVerseCodeModel, Warning, "'%ls' is a %hs, which EVersePathKind has no member for.",
		*VersePath, uLang::DefinitionKindAsCString(Definition->GetKind()));
	return EVersePathKind::Unknown;
}

bool FVerseCodeModelProgramReader::DescribeModule(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutSubmoduleVersePaths, TArray<UE::Core::FVersePath>& OutClassVersePaths, bool& bOutEditable) const
{
	const uLang::CDefinition* Definition = ResolveDefinition(VersePath);
	if (Definition == nullptr || Definition->GetKind() != uLang::CDefinition::EKind::Module)
	{
		return false;
	}

	OutSubmoduleVersePaths.Reset();
	OutClassVersePaths.Reset();
	if (const FModuleChildren* Children = Caches.ModuleChildren.Find(Caches.FindPathId(VersePath)))
	{
		Caches.AppendPaths(Children->Submodules, OutSubmoduleVersePaths);
		Caches.AppendPaths(Children->Classes, OutClassVersePaths);
		OutSubmoduleVersePaths.Sort(FVersePathLess());
		OutClassVersePaths.Sort(FVersePathLess());
	}

	bOutEditable = false;
	FindModuleSourceEditable(VersePath, bOutEditable);
	return true;
}

bool FVerseCodeModelProgramReader::GatherModuleDeclarationFiles(const UE::Core::FVersePath& VersePath, TArray<FString>& OutFilePaths) const
{
	const uLang::CDefinition* Definition = ResolveDefinition(VersePath);
	const uLang::CModule* Module = Definition != nullptr ? Definition->AsNullable<uLang::CModule>() : nullptr;
	if (Module == nullptr)
	{
		return false;
	}

	bool bEveryPartInline = true;
	for (const uLang::CModulePart* Part : Module->GetParts())
	{
		const uLang::CExprModuleDefinition* PartAst = Part->IsExplicitDefinition() ? Part->GetAstNode() : nullptr;
		const Verse::Vst::Node* PartVst = PartAst != nullptr ? PartAst->GetMappedVstNode() : nullptr;
		if (PartVst == nullptr)
		{
			bEveryPartInline = false;
			continue;
		}

		OutFilePaths.AddUnique(FPaths::ConvertRelativePathToFull(UE::VerseCodeModel::Private::ToFString(PartVst->GetSnippetPath())));
	}

	return bEveryPartInline && !OutFilePaths.IsEmpty();
}
bool FVerseCodeModelProgramReader::IsModuleFromDigest(const UE::Core::FVersePath& VersePath) const
{
	// As FindModuleSourceEditable finds a module's source: its own snippet, else that of the first class or submodule.
	bool bFromDigest = false;
	if (ResolveSnippet(VersePath, bFromDigest) != nullptr)
	{
		return bFromDigest;
	}

	const FModuleChildren* Children = Caches.ModuleChildren.Find(Caches.FindPathId(VersePath));
	if (Children == nullptr)
	{
		return false;
	}

	for (const int32 ClassId : Children->Classes)
	{
		const UE::Core::FVersePath& ClassVersePath = Caches.GetPath(ClassId);
		if (ResolveSnippet(ClassVersePath, bFromDigest) != nullptr)
		{
			return bFromDigest;
		}
	}

	for (const int32 SubmoduleId : Children->Submodules)
	{
		const UE::Core::FVersePath& SubmoduleVersePath = Caches.GetPath(SubmoduleId);
		if (IsModuleFromDigest(SubmoduleVersePath))
		{
			return true;
		}
	}

	return false;
}
bool FVerseCodeModelProgramReader::FindModuleSourceEditable(const UE::Core::FVersePath& VersePath, bool& bOutEditable) const
{
	// A module declared inline has a snippet of its own; a folder module has none, so the first class or submodule
	// with one answers for it.
	bool bFromDigest = false;
	if (const uLang::ISourceSnippet* Snippet = ResolveSnippet(VersePath, bFromDigest))
	{
		bOutEditable = !bFromDigest && !Snippet->IsInMemoryOnly();
		return true;
	}

	const FModuleChildren* Children = Caches.ModuleChildren.Find(Caches.FindPathId(VersePath));
	if (Children == nullptr)
	{
		return false;
	}

	for (const int32 ClassId : Children->Classes)
	{
		const UE::Core::FVersePath& ClassVersePath = Caches.GetPath(ClassId);
		if (const uLang::ISourceSnippet* Snippet = ResolveSnippet(ClassVersePath, bFromDigest))
		{
			bOutEditable = !bFromDigest && !Snippet->IsInMemoryOnly();
			return true;
		}
	}

	for (const int32 SubmoduleId : Children->Submodules)
	{
		const UE::Core::FVersePath& SubmoduleVersePath = Caches.GetPath(SubmoduleId);
		if (FindModuleSourceEditable(SubmoduleVersePath, bOutEditable))
		{
			return true;
		}
	}

	return false;
}

bool FVerseCodeModelProgramReader::ResolveAccessQuery(
	const UE::Core::FVersePath& ContextVersePath,
	const UE::Core::FVersePath& TargetVersePath,
	const uLang::CScope*& OutContext,
	const uLang::CDefinition*& OutTarget,
	FVerseCodeModelAccessCheck& OutCheck) const
{
	OutContext = nullptr;
	OutTarget = nullptr;

	// Not against a failed program, which may be wrong exactly where it failed.
	if (GetState() == EVerseCodeModelState::LastBuildFailed)
	{
		OutCheck.Reason = FString::Printf(TEXT("Access is not checked while the Verse code model is %s."), LexToString(GetState()));
		return false;
	}

	if (!HasProgram())
	{
		OutCheck.Reason = TEXT("Access is not checked with no Verse program to read.");
		return false;
	}

	// A context the program does not have yet, such as a class AddClass made, is checked from its nearest enclosing
	// definition that it does: exact for every access level but protected, which depends on being a subtype.
	UE::Core::FVersePath ResolvedContextPath = ContextVersePath;
	const uLang::CDefinition* ContextDefinition = ResolveDefinition(ResolvedContextPath);
	while (ContextDefinition == nullptr && ResolvedContextPath.IsValid())
	{
		ResolvedContextPath = GetVersePathParent(ResolvedContextPath);
		ContextDefinition = ResolvedContextPath.IsValid() ? ResolveDefinition(ResolvedContextPath) : nullptr;
	}

	if (ContextDefinition == nullptr)
	{
		OutCheck.Reason = FString::Printf(TEXT("Nothing enclosing '%s' is in the compiled Verse program; save and build it first."), *ContextVersePath);
		return false;
	}

	// Allowed without a verdict: a target the program does not have yet, such as a class AddClass made, has nothing to
	// check against, and the next build is what judges it.
	OutTarget = ResolveDefinition(TargetVersePath);
	if (OutTarget == nullptr)
	{
		OutCheck.bAllowed = true;
		OutCheck.bUnverified = true;
		OutCheck.Reason = FString::Printf(TEXT("'%s' is not in the compiled Verse program yet; the next build decides."), *TargetVersePath);
		return false;
	}

	if (const uLang::CClass* Class = ResolveClass(ResolvedContextPath))
	{
		OutContext = Class;
	}
	else if (const uLang::CModule* Module = ContextDefinition->AsNullable<uLang::CModule>())
	{
		OutContext = Module;
	}
	else if (const uLang::CFunction* Function = ContextDefinition->AsNullable<uLang::CFunction>())
	{
		OutContext = Function;
	}
	else
	{
		OutContext = &ContextDefinition->_EnclosingScope;
	}

	// CScope::CanAccess dereferences the context's package without a null check.
	if (OutContext->GetPackage() == nullptr)
	{
		OutCheck.Reason = FString::Printf(TEXT("'%s' belongs to no Verse package."), *ContextVersePath);
		return false;
	}

	return true;
}

FVerseCodeModelAccessCheck FVerseCodeModelProgramReader::CanRead(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const
{
	FVerseCodeModelAccessCheck Check;
	const uLang::CScope* Context = nullptr;
	const uLang::CDefinition* Target = nullptr;
	if (ResolveAccessQuery(ContextVersePath, TargetVersePath, Context, Target, Check))
	{
		Check = UE::VerseCodeModel::Private::CheckReadOf(*Context, *Target, TargetVersePath);
	}
	return Check;
}

FVerseCodeModelAccessCheck FVerseCodeModelProgramReader::CanWrite(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const
{
	using namespace UE::VerseCodeModel::Private;

	FVerseCodeModelAccessCheck Check;
	const uLang::CScope* Context = nullptr;
	const uLang::CDefinition* Target = nullptr;
	if (!ResolveAccessQuery(ContextVersePath, TargetVersePath, Context, Target, Check))
	{
		return Check;
	}

	const uLang::CDataDefinition* Data = Target->AsNullable<uLang::CDataDefinition>();
	if (Data == nullptr || !Data->IsVar())
	{
		Check.Reason = FString::Printf(TEXT("'%s' is not a var."), *TargetVersePath);
		return Check;
	}

	// Read first: the var access is checked against the var alone, not against whether it can be read at all.
	Check = CheckReadOf(*Context, *Data, TargetVersePath);
	if (Check.bAllowed && !Data->IsVarWritableFrom(*Context))
	{
		Check.bAllowed = false;
		Check.Reason = FString::Printf(TEXT("'%s' can be assigned %s."),
			*TargetVersePath, *ToFString(uLang::GetAccessibilityScope(*Data, Data->DerivedVarAccessLevel()).Describe()));
	}
	return Check;
}

FVerseCodeModelAccessCheck FVerseCodeModelProgramReader::CanConstruct(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const
{
	using namespace UE::VerseCodeModel::Private;

	FVerseCodeModelAccessCheck Check;
	const uLang::CScope* Context = nullptr;
	const uLang::CDefinition* Target = nullptr;
	if (!ResolveAccessQuery(ContextVersePath, TargetVersePath, Context, Target, Check))
	{
		return Check;
	}

	const uLang::CClass* Class = ResolveClass(TargetVersePath);
	if (Class == nullptr)
	{
		Check.Reason = FString::Printf(TEXT("'%s' is not a class or struct."), *TargetVersePath);
	}
	else if (Class->GetClassKind() == uLang::EClassKind::Interface)
	{
		Check.Reason = FString::Printf(TEXT("'%s' is an interface, which cannot be constructed."), *TargetVersePath);
	}
	else if (Class->IsAbstract())
	{
		Check.Reason = FString::Printf(TEXT("'%s' is abstract, so it cannot be constructed."), *TargetVersePath);
	}
	else
	{
		Check = CheckReadOf(*Context, *Class, TargetVersePath);
		if (Check.bAllowed)
		{
			Check = CheckConstructorAccessOf(*Context, *Class, TargetVersePath, TEXT("constructed"));
		}
	}
	return Check;
}

UE::Core::FVersePath FVerseCodeModelProgramReader::GetAttributeBaseVersePath() const
{
	const uLang::CSemanticProgram* Program = GetSemanticProgram();
	return Program != nullptr && Program->_attributeClass != nullptr
		? UE::VerseCodeModel::Private::GetClassVersePath(*Program->_attributeClass)
		: UE::Core::FVersePath();
}

FVerseCodeModelAccessCheck FVerseCodeModelProgramReader::CheckAttributeScope(
	const UE::Core::FVersePath& AttributeClassVersePath,
	EVerseCodeModelAttributeTarget Target) const
{
	FVerseCodeModelAccessCheck Check;
	const uLang::CSemanticProgram* Program = GetSemanticProgram();
	const uLang::CClass* AttributeClass = ResolveClass(AttributeClassVersePath);
	if (Program == nullptr || Program->_attributeClass == nullptr || AttributeClass == nullptr)
	{
		Check.Reason = FString::Printf(TEXT("'%s' is not a class of the compiled program."), *AttributeClassVersePath);
		return Check;
	}

	if (!AttributeClass->IsSubtypeOf(*Program->_attributeClass))
	{
		Check.Reason = FString::Printf(TEXT("'%s' does not inherit from attribute."), *AttributeClassVersePath);
		return Check;
	}

	const uLang::CAttributable& Scopes = AttributeClass->GetAttributes();
	const auto HasScope = [&Scopes, Program](const uLang::CClass* ScopeClass)
	{
		return ScopeClass != nullptr && Scopes.HasAttributeClass(ScopeClass, *Program);
	};

	// An attribute tagged for a type macro goes in the macro's angle brackets, `class<name>`, unless it may also qualify
	// a name. Not asked of an attribute class, which the compiler does not ask either.
	const TCHAR* TargetText = nullptr;
	const uLang::CClass* MacroScope = nullptr;
	bool bHasTargetScope = false;
	switch (Target)
	{
	case EVerseCodeModelAttributeTarget::Class:
		TargetText = TEXT("classes");
		MacroScope = Program->_attributeScopeClassMacro;
		bHasTargetScope = HasScope(Program->_attributeScopeClass);
		break;

	case EVerseCodeModelAttributeTarget::AttributeClass:
		TargetText = TEXT("attribute classes");
		bHasTargetScope = HasScope(Program->_attributeScopeClass) || HasScope(Program->_attributeScopeAttributeClass);
		break;

	case EVerseCodeModelAttributeTarget::Struct:
		TargetText = TEXT("structs");
		MacroScope = Program->_attributeScopeStructMacro;
		bHasTargetScope = HasScope(Program->_attributeScopeStruct);
		break;

	case EVerseCodeModelAttributeTarget::Interface:
		TargetText = TEXT("interfaces");
		MacroScope = Program->_attributeScopeInterfaceMacro;
		bHasTargetScope = HasScope(Program->_attributeScopeInterface);
		break;

	case EVerseCodeModelAttributeTarget::Data:
		TargetText = TEXT("data members");
		bHasTargetScope = HasScope(Program->_attributeScopeData);
		break;

	case EVerseCodeModelAttributeTarget::Function:
		TargetText = TEXT("functions");
		bHasTargetScope = HasScope(Program->_attributeScopeFunction);
		break;
	}

	if (TargetText == nullptr)
	{
		checkf(false, TEXT("EVerseCodeModelAttributeTarget %d is not handled: map it to the scope classes the compiler checks for it."), static_cast<int32>(Target));
		Check.Reason = FString::Printf(TEXT("'%s' is checked for an unknown kind of declaration."), *AttributeClassVersePath);
		return Check;
	}

	if (MacroScope != nullptr && HasScope(MacroScope) && !HasScope(Program->_attributeScopeName))
	{
		Check.Reason = FString::Printf(TEXT("'%s' goes on the type macro, not before the declaration."), *AttributeClassVersePath);
	}
	else if (!bHasTargetScope)
	{
		Check.Reason = FString::Printf(TEXT("'%s' cannot be used with %s."), *AttributeClassVersePath, TargetText);
	}
	else if (HasScope(Program->_attributeScopeSpecifier))
	{
		Check.Reason = FString::Printf(TEXT("'%s' can only be used as a <specifier>."), *AttributeClassVersePath);
	}
	else if (HasScope(Program->_attributeScopeName))
	{
		Check.Reason = FString::Printf(TEXT("'%s' can only be used with names."), *AttributeClassVersePath);
	}
	else if (HasScope(Program->_attributeScopeEffect))
	{
		Check.Reason = FString::Printf(TEXT("'%s' can only be used as an effect."), *AttributeClassVersePath);
	}
	else
	{
		Check.bAllowed = true;
	}

	return Check;
}

/** Reachable is not unique: two used modules can both expose the name. A definition beside Head is an overload, which the arguments tell apart. */
static bool IsUniqueByName(const uLang::CScope& FromScope, const uLang::CDefinition& Head)
{
	const uLang::CLogicalScope& HeadScope = Head._EnclosingScope.GetLogicalScope();
	for (const uLang::SResolvedDefinition& Resolved : FromScope.ResolveDefinition(Head.GetName()))
	{
		if (Resolved._Definition != &Head && &Resolved._Definition->_EnclosingScope.GetLogicalScope() != &HeadScope)
		{
			return false;
		}
	}
	return true;
}

TOptional<FString> FVerseCodeModelProgramReader::SpellReference(const UE::Core::FVersePath& TargetVersePath, const FVerseCodeModelScope& ContextClass) const
{
	namespace Private = UE::VerseCodeModel::Private;

	const uLang::CDefinition* Target = ResolveDefinition(TargetVersePath);
	if (Target == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not in the compiled Verse program, so no name in '%ls' reaches it yet.", *TargetVersePath, *ContextClass.GetVersePath());
		return TOptional<FString>();
	}

	// A class no build has seen has no scope: its deepest enclosing module in the program sees what it would. A module
	// is the first module of the walk.
	const FVerseCodeModelClass* Class = CastNode<FVerseCodeModelClass>(&ContextClass);
	const uLang::CClass* FromClass = Class != nullptr ? ResolveClass(Private::GetProgramVersePath(*Class)) : nullptr;
	const uLang::CScope* FromScope = FromClass;
	for (UE::Core::FVersePath ModuleVersePath = Class != nullptr ? GetVersePathParent(ContextClass.GetVersePath()) : ContextClass.GetVersePath();
		FromScope == nullptr && ModuleVersePath.IsValid();
		ModuleVersePath = GetVersePathParent(ModuleVersePath))
	{
		const uLang::CDefinition* ModuleDefinition = ResolveDefinition(ModuleVersePath);
		FromScope = ModuleDefinition != nullptr ? ModuleDefinition->AsNullable<uLang::CModule>() : nullptr;
	}
	if (FromScope == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "Nothing enclosing '%ls' is in the compiled Verse program; save and build it first.", *ContextClass.GetVersePath());
		return TOptional<FString>();
	}

	// Each enclosing definition passed before one the context reaches by name becomes a qualifier: `module.name`.
	TArray<FString> Parts;
	Parts.Add(Private::ToFString(Target->AsNameCString()));
	const uLang::CDefinition* Head = Target;
	for (const uLang::CScope* Scope = &Target->_EnclosingScope;;)
	{
		switch (Scope->GetKind())
		{
		case uLang::CScope::EKind::Program:
		case uLang::CScope::EKind::CompatConstraintRoot:
			// Only a target that is itself a domain, `/Foo.com`, sits right under the root.
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' is a domain, which no identifier spells; a `using` reaches what is in it.", *TargetVersePath);
			return TOptional<FString>();

		case uLang::CScope::EKind::Module:
		case uLang::CScope::EKind::ModulePart:
		case uLang::CScope::EKind::Snippet:
		{
			if (Private::IsReachableByName(*FromScope, *Scope) && IsUniqueByName(*FromScope, *Head))
			{
				return FString::Join(Parts, TEXT("."));
			}

			// A module under the root alone is a domain, `/Foo.com`, which no identifier spells: only a `using` reaches it.
			const uLang::CModule* Module = Scope->GetModule();
			if (Module == nullptr || Module->_EnclosingScope.GetKind() == uLang::CScope::EKind::Program || Module->_EnclosingScope.GetKind() == uLang::CScope::EKind::CompatConstraintRoot)
			{
				UE_LOGF(LogVerseCodeModel, Log, "No name in '%ls' leads to '%ls' alone; it takes a `using` for its module first.", *ContextClass.GetVersePath(), *TargetVersePath);
				return TOptional<FString>();
			}

			Parts.Insert(Private::ToFString(Module->AsNameCString()), 0);
			Head = Module;
			Scope = &Module->_EnclosingScope;
			continue;
		}

		case uLang::CScope::EKind::Class:
		{
			// A member of the class or a supertype is read as if through Self; any other instance is the client's to name.
			const uLang::CDefinition* OwnerDefinition = Scope->ScopeAsDefinition();
			const uLang::CClass* Owner = OwnerDefinition != nullptr ? OwnerDefinition->AsNullable<uLang::CClass>() : nullptr;
			// A context the program lacks has its supertypes in the model alone.
			const bool bReadThroughSelf = Owner != nullptr && (FromClass != nullptr
				? FromClass == Owner || FromClass->IsSubtypeOf(*Owner)
				: Class != nullptr && Class->IsSubtypeOf(Private::GetClassVersePath(*Owner)));
			if (bReadThroughSelf)
			{
				return FString::Join(Parts, TEXT("."));
			}

			UE_LOGF(LogVerseCodeModel, Log, "'%ls' is a member of '%ls', which '%ls' reaches only through an instance: give the identifier a context.",
				*TargetVersePath, Owner != nullptr ? *Private::GetClassVersePath(*Owner) : TEXT("another class"), *ContextClass.GetVersePath());
			return TOptional<FString>();
		}

		// Verse reads an enumerator or a union variant through its type: `my_union.Variant`.
		case uLang::CScope::EKind::Enumeration:
		case uLang::CScope::EKind::Union:
		{
			const uLang::CDefinition* Owner = Scope->ScopeAsDefinition();
			if (Owner == nullptr)
			{
				return TOptional<FString>();
			}

			Parts.Insert(Private::ToFString(Owner->AsNameCString()), 0);
			Head = Owner;
			Scope = &Owner->_EnclosingScope;
			continue;
		}

		case uLang::CScope::EKind::Function:
		case uLang::CScope::EKind::ControlScope:
		case uLang::CScope::EKind::Type:
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' is local to a %hs, which nothing outside it spells.", *TargetVersePath, uLang::CScope::KindToCString(Scope->GetKind()));
			return TOptional<FString>();
		}

		checkf(false, TEXT("SpellReference does not handle the %hs scope kind."), uLang::CScope::KindToCString(Scope->GetKind()));
		return TOptional<FString>();
	}
}

FVerseCodeModelAccessCheck FVerseCodeModelProgramReader::CanInherit(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const
{
	using namespace UE::VerseCodeModel::Private;

	FVerseCodeModelAccessCheck Check;
	const uLang::CScope* Context = nullptr;
	const uLang::CDefinition* Target = nullptr;
	if (!ResolveAccessQuery(ContextVersePath, TargetVersePath, Context, Target, Check))
	{
		return Check;
	}

	const uLang::CClass* Class = ResolveClass(TargetVersePath);
	if (Class == nullptr)
	{
		Check.Reason = FString::Printf(TEXT("'%s' is not a class or interface."), *TargetVersePath);
		return Check;
	}

	// The compiler requires every supertype's constructor to be accessible from the class that names it.
	Check = CheckReadOf(*Context, *Class, TargetVersePath);
	if (Check.bAllowed)
	{
		Check = CheckConstructorAccessOf(*Context, *Class, TargetVersePath, TEXT("inherited"));
	}
	return Check;
}

FVerseCodeModelAccessCheck FVerseCodeModelProgramReader::CanOverride(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const
{
	FVerseCodeModelAccessCheck Check;
	const uLang::CScope* Context = nullptr;
	const uLang::CDefinition* Target = nullptr;
	if (!ResolveAccessQuery(ContextVersePath, TargetVersePath, Context, Target, Check))
	{
		return Check;
	}

	Check = UE::VerseCodeModel::Private::CheckReadOf(*Context, *Target, TargetVersePath);
	if (!Check.bAllowed && Target->GetDefinitionAccessibilityRoot().DerivedAccessLevel()._Kind == uLang::SAccessLevel::EKind::Protected)
	{
		Check.bAllowed = true;
		Check.Reason.Reset();
	}
	return Check;
}

void FVerseCodeModelProgramReader::GatherSupertypes(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	if (!VersePath.IsValid())
	{
		return;
	}

	UE::VerseCodeModel::Private::GatherTransitive(Caches, Caches.DirectSupertypes, VersePath, OutVersePaths);
}

void FVerseCodeModelProgramReader::GatherDirectSupertypes(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	if (const TArray<int32>* Direct = Caches.DirectSupertypes.Find(Caches.FindPathId(VersePath)))
	{
		Caches.AppendPaths(*Direct, OutVersePaths);
	}
}

void FVerseCodeModelProgramReader::GatherImplementors(const UE::Core::FVersePath& VersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	if (!VersePath.IsValid())
	{
		return;
	}

	UE::VerseCodeModel::Private::GatherTransitive(Caches, Caches.DirectSubtypes, VersePath, OutVersePaths);
}

void FVerseCodeModelProgramReader::GatherClassesSpellingName(const FString& Name, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	EnsureProgramRead();

	TMap<FString, TArray<UE::Core::FVersePath>> ClassesBySnippetPath;
	for (const int32 ClassId : Caches.ClassIds)
	{
		const uLang::CExprClassDefinition* ClassAst = Caches.GetEntry(ClassId).Class->GetAstNode();
		const Verse::Vst::Node* ClassVst = ClassAst != nullptr ? ClassAst->GetMappedVstNode() : nullptr;
		if (ClassVst != nullptr)
		{
			ClassesBySnippetPath.FindOrAdd(UE::VerseCodeModel::Private::ToFString(ClassVst->GetSnippetPath())).Add(Caches.GetPath(ClassId));
		}
	}

	for (const TPair<FString, TArray<UE::Core::FVersePath>>& Entry : ClassesBySnippetPath)
	{
		// Not editability: a digest is never written, but a snippet held in memory is the save's to refuse.
		const UE::Core::FVersePath& AnyClassVersePath = Entry.Value[0];
		bool bFromDigest = false;
		const uLang::ISourceSnippet* Snippet = ResolveSnippet(AnyClassVersePath, bFromDigest);
		if (Snippet != nullptr && !bFromDigest && UE::VerseCodeModel::Private::ContainsIdentifier(GetSourceText(AnyClassVersePath), Name))
		{
			OutVersePaths.Append(Entry.Value);
		}
	}
}

void FVerseCodeModelProgramReader::GatherClassVersePathsInFile(const FString& FilePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	EnsureProgramRead();

	if (const TArray<int32>* FileClasses = Caches.ClassesByFile.Find(UE::VerseCodeModel::MakeProgramFileKey(FilePath)))
	{
		Caches.AppendPaths(*FileClasses, OutVersePaths);
	}
}

TSharedPtr<FVerseCodeModelClass> FVerseCodeModelProgramReader::ExtractClass(FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath) const
{
	return UE::VerseCodeModel::FExtractor::ExtractClass(*this, CodeModel, VersePath);
}

/**
 * The module of a writable user package that the class's module path falls in, and the steps of that path
 * the package has no folder for, which the class's file declares as inline module parts. Null, with the
 * packages passed over logged, when no package qualifies.
 */
static const uLang::CSourceModule* FindOwningSourceModule(
	const uLang::CSourceProject& SourceProject,
	const UE::Core::FVersePath& ModuleVersePath,
	TArray<FString>& OutMissingSteps)
{
	const uLang::CSourceModule* Module = nullptr;
	for (const uLang::CSourceProject::SPackage& Entry : SourceProject._Packages)
	{
		if (!Entry._Package.IsValid() || Entry._bReadonly)
		{
			continue;
		}

		const uLang::CSourcePackage::SSettings& PackageSettings = Entry._Package->GetSettings();
		if ((PackageSettings._Role != uLang::EPackageRole::Source && PackageSettings._Role != uLang::EPackageRole::External)
			|| (PackageSettings._VerseScope != uLang::EVerseScope::PublicUser
				&& PackageSettings._VerseScope != uLang::EVerseScope::InternalUser))
		{
			continue;
		}

		const UE::Core::FVersePath PackageVersePath =
			UE::VerseCodeModel::Private::MakeVersePath(UE::VerseCodeModel::Private::ToFString(PackageSettings._VersePath));

		// IsBaseOf answers both halves at once: whether the module is in this package, and which steps of
		// it lie below the package root. It reports a path as a base of itself, with no steps left over.
		FStringView LeafPath;
		if (!PackageVersePath.IsValid() || !PackageVersePath.IsBaseOf(ModuleVersePath, &LeafPath))
		{
			continue;
		}

		TArray<FString> Steps;
		FString(LeafPath).ParseIntoArray(Steps, TEXT("/"));

		const uLang::CSourceModule* Candidate = &*Entry._Package->_RootModule;
		int32 FoundStepNum = 0;
		for (; FoundStepNum < Steps.Num(); ++FoundStepNum)
		{
			const uLang::TOptional<uLang::TSRef<uLang::CSourceModule>> Submodule =
				Candidate->FindSubmodule(FULangConversionUtils::FStringToULangStr(Steps[FoundStepNum]));
			if (!Submodule.IsSet())
			{
				break;
			}

			Candidate = &**Submodule;
		}

		// The steps left over are what the class's file declares as inline module parts. The deepest match
		// wins, so an outer package cannot claim a path that a package nested inside it holds.
		if (Module == nullptr || Steps.Num() - FoundStepNum < OutMissingSteps.Num())
		{
			Module = Candidate;
			OutMissingSteps = TArray<FString>(Steps.GetData() + FoundStepNum, Steps.Num() - FoundStepNum);
		}
	}

	if (Module == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not a module of a user source package.", *ModuleVersePath);
		for (const uLang::CSourceProject::SPackage& Entry : SourceProject._Packages)
		{
			const uLang::CSourcePackage::SSettings* PackageSettings = Entry._Package.IsValid() ? &Entry._Package->GetSettings() : nullptr;
			if (PackageSettings != nullptr
				&& UE::VerseCodeModel::Private::MakeVersePath(UE::VerseCodeModel::Private::ToFString(PackageSettings->_VersePath)).IsBaseOf(ModuleVersePath))
			{
				UE_LOGF(LogVerseCodeModel, Log, "  Passed over package '%hs': role %hs, scope %hs%hs.",
					Entry._Package->GetName().AsCString(), uLang::ToString(PackageSettings->_Role),
					uLang::ToString(PackageSettings->_VerseScope), Entry._bReadonly ? ", read-only" : "");
			}
		}
	}

	return Module;
}

TSharedPtr<FVerseCodeModelClass> FVerseCodeModelProgramReader::MakeAddedClass(FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath) const
{
	const FString ClassName = GetVersePathLeaf(VersePath);
	if (!UE::Core::FVersePath::IsValidIdent(*ClassName))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not a Verse identifier.", *ClassName);
		return nullptr;
	}

	if (ResolveDefinition(VersePath) != nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is already defined.", *VersePath);
		return nullptr;
	}

	FString ResolvedSourceFilePath;
	if (!ResolveAddedClassSourceFilePath(VersePath, ResolvedSourceFilePath))
	{
		return nullptr;
	}

	return UE::VerseCodeModel::FModelBuilder::MakeAddedClass(CodeModel, VersePath);
}

/**
 * The folder a source module's files are in: the folder of a module read from disk, and for one a compile put together
 * from snippets, which has none, the folder of its first snippet. Empty for a module that holds no file.
 */
static FString GetSourceModuleFolder(const uLang::CSourceModule& Module)
{
	const FString ModuleFilePath = UE::VerseCodeModel::Private::ToFString(Module.GetFilePath());
	if (!ModuleFilePath.IsEmpty())
	{
		return FPaths::GetPath(ModuleFilePath);
	}

	if (Module._SourceSnippets.IsEmpty())
	{
		return FString();
	}

	return FPaths::GetPath(FPaths::ConvertRelativePathToFull(UE::VerseCodeModel::Private::ToFString(Module._SourceSnippets[0]->GetPath())));
}

FString FVerseCodeModelProgramReader::GetAddedClassSourceFilePath(const UE::Core::FVersePath& VersePath) const
{
	const TSharedPtr<const UE::VerseCodeModel::FCompiledProgram> Compiled = GetCompiledProgram();
	if (!Compiled.IsValid())
	{
		return FString();
	}

	TArray<FString> MissingSteps;
	const UE::Core::FVersePath ModuleVersePath = GetVersePathParent(VersePath);
	const uLang::CSourceModule* Module = FindOwningSourceModule(*Compiled->GetSourceProject(), ModuleVersePath, MissingSteps);
	FString Folder = Module != nullptr ? GetSourceModuleFolder(*Module) : FString();
	if (Folder.IsEmpty())
	{
		return FString();
	}

	// A module with no folder, declared inline or added and not built yet, gets a folder of its name beside the file
	// that declares it: the compiler takes the two for one module, which an editor build has shown for a module nested in
	// another too.
	for (const FString& MissingStep : MissingSteps)
	{
		Folder = FPaths::Combine(Folder, MissingStep);
	}

	return FPaths::Combine(Folder, GetVersePathLeaf(VersePath) + TEXT(".verse"));
}

bool FVerseCodeModelProgramReader::ResolveAddedClassSourceFilePath(const UE::Core::FVersePath& VersePath, FString& OutSourceFilePath) const
{
	OutSourceFilePath.Reset();

	const TSharedPtr<const UE::VerseCodeModel::FCompiledProgram> Compiled = GetCompiledProgram();
	if (!Compiled.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "No Verse program to place '%ls' in.", *VersePath);
		return false;
	}

	const UE::Core::FVersePath ModuleVersePath = GetVersePathParent(VersePath);
	TArray<FString> MissingSteps;
	const uLang::CSourceModule* Module = FindOwningSourceModule(*Compiled->GetSourceProject(), ModuleVersePath, MissingSteps);
	if (Module == nullptr)
	{
		return false;
	}

	OutSourceFilePath = GetAddedClassSourceFilePath(VersePath);

	if (!OutSourceFilePath.IsEmpty() && FPaths::FileExists(OutSourceFilePath))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' already exists.", *OutSourceFilePath);
		return false;
	}

	return true;
}

bool FVerseCodeModelProgramReader::ResolveModuleOwnFilePath(const UE::Core::FVersePath& ModuleVersePath, FString& OutFilePath) const
{
	OutFilePath.Reset();

	const uLang::CDefinition* Definition = ResolveDefinition(ModuleVersePath);
	if (Definition == nullptr || Definition->GetKind() != uLang::CDefinition::EKind::Module)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not a module of the program.", *ModuleVersePath);
		return false;
	}

	if (const Verse::Vst::Node* ModuleVst = ResolveVstNode(ModuleVersePath))
	{
		const FString SnippetPath = FPaths::ConvertRelativePathToFull(UE::VerseCodeModel::Private::ToFString(ModuleVst->GetSnippetPath()));

		// A folder module read from disk has a syntax node too: a Vst::Module, whose snippet path is its folder, not a file.
		if (ModuleVst->GetElementType() == Verse::Vst::NodeType::Module)
		{
			if (!SnippetPath.IsEmpty())
			{
				FString FolderPath = SnippetPath;
				FPaths::NormalizeDirectoryName(FolderPath);
				OutFilePath = FPaths::Combine(FolderPath, GetVersePathLeaf(ModuleVersePath) + TEXT(".verse"));
				return true;
			}
		}
		else
		{
			// An inline module's own file is in the folder of its name beside the file that declares it, where a class
			// added to it goes: the file of a class named as the module is.
			OutFilePath = GetAddedClassSourceFilePath(MakeChildVersePath(ModuleVersePath, GetVersePathLeaf(ModuleVersePath)));
			return !OutFilePath.IsEmpty();
		}
	}

	const TSharedPtr<const UE::VerseCodeModel::FCompiledProgram> Compiled = GetCompiledProgram();
	if (!Compiled.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "No Verse program to place a member of '%ls' in.", *ModuleVersePath);
		return false;
	}

	// A folder module's is module_name.verse in its folder, made by the first save that writes to it.
	TArray<FString> MissingSteps;
	const uLang::CSourceModule* Module = FindOwningSourceModule(*Compiled->GetSourceProject(), ModuleVersePath, MissingSteps);
	const FString ModuleFilePath = Module != nullptr ? UE::VerseCodeModel::Private::ToFString(Module->GetFilePath()) : FString();
	if (!MissingSteps.IsEmpty() || ModuleFilePath.IsEmpty())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no folder of its own to declare a member in.", *ModuleVersePath);
		return false;
	}

	OutFilePath = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::GetPath(ModuleFilePath), GetVersePathLeaf(ModuleVersePath) + TEXT(".verse")));
	return true;
}

bool FVerseCodeModelProgramReader::RefreshClass(FVerseCodeModelClass& Class) const
{
	return UE::VerseCodeModel::FExtractor::RefreshClass(*this, Class);
}

bool FVerseCodeModelProgramReader::ExtractModuleMembers(FVerseCodeModelVerseModule& Module) const
{
	return UE::VerseCodeModel::FExtractor::ExtractModuleMembers(*this, Module);
}

FString FVerseCodeModelProgramReader::GetClassSourceFilePath(const UE::Core::FVersePath& VersePath) const
{
	return UE::VerseCodeModel::FExtractor::ExtractClassSourceFilePath(*this, VersePath);
}

bool FVerseCodeModelProgramReader::RegenerateClassSourceText(
	const FVerseCodeModelClass& Class,
	FString& OutSourceText,
	TConstArrayView<const FVerseCodeModelClass*> Companions,
	TConstArrayView<const FVerseCodeModelVerseModule*> ModuleCompanions) const
{
	return UE::VerseCodeModel::FWriter::RegenerateClassSourceText(*this, Class, OutSourceText, Companions, ModuleCompanions);
}

bool FVerseCodeModelProgramReader::RegenerateFileSourceText(
	const FString& FilePath,
	TConstArrayView<const FVerseCodeModelClass*> Classes,
	TConstArrayView<const FVerseCodeModelVerseModule*> Modules,
	FString& OutSourceText) const
{
	return UE::VerseCodeModel::FWriter::RegenerateFileSourceText(*this, FilePath, Classes, Modules, OutSourceText);
}

bool FVerseCodeModelProgramReader::RegenerateAddedModuleSourceText(const FVerseCodeModelVerseModule& Module, FString& OutSourceText) const
{
	return UE::VerseCodeModel::FWriter::RegenerateAddedModuleSourceText(*this, Module, OutSourceText);
}

bool FVerseCodeModelProgramReader::SaveFile(const FString& FilePath, TConstArrayView<const FVerseCodeModelClass*> Classes, TConstArrayView<const FVerseCodeModelVerseModule*> Modules) const
{
	return UE::VerseCodeModel::FWriter::SaveFile(*this, FilePath, Classes, Modules);
}

FString FVerseCodeModelProgramReader::ExportClassText(const FVerseCodeModelClass& Class) const
{
	return UE::VerseCodeModel::FWriter::ExportClassText(*this, Class);
}

TWeakPtr<FVerseCodeModelFunction> FVerseCodeModelProgramReader::ImportFunctionVerseText(const FString& Text, FVerseCodeModelScope& Scope, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const
{
	return UE::VerseCodeModel::FImporter::ImportFunctionVerseText(*this, Text, Scope, OutReasons);
}

bool FVerseCodeModelProgramReader::CanImportFunctionVerseText(const FString& Text, const FVerseCodeModelScope& Scope, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const
{
	return UE::VerseCodeModel::FImporter::CanImportFunctionVerseText(*this, Text, Scope, OutReasons);
}

const uLang::CFunction* FVerseCodeModelProgramReader::ResolveFunction(const UE::Core::FVersePath& VersePath, const FString& Signature) const
{
	const uLang::CDefinition* Definition = ResolveDefinition(VersePath);
	const uLang::CFunction* Function = Definition != nullptr ? Definition->AsNullable<uLang::CFunction>() : nullptr;
	const uLang::CLogicalScope* Owner = Function != nullptr ? Function->_EnclosingScope.AsClass() : nullptr;
	if (Owner == nullptr && Function != nullptr)
	{
		Owner = Function->_EnclosingScope.GetModule();
	}
	if (Owner == nullptr)
	{
		return nullptr;
	}

	// The cache keeps one definition per path, and an overload set shares one: asked of the owning class or module, so
	// the signature picks the overload and a function the model left out resolves to nothing.
	TArray<const uLang::CFunction*> Modeled;
	UE::VerseCodeModel::Private::CollectModeledFunctions(*Owner, Modeled);
	for (const uLang::CFunction* Candidate : Modeled)
	{
		if (Candidate->AsNameStringView() == Function->AsNameStringView()
			&& UE::VerseCodeModel::Private::GetFunctionSignature(*Candidate) == Signature)
		{
			return Candidate;
		}
	}

	return nullptr;
}

bool FVerseCodeModelProgramReader::CanImportFieldVerseText(const FString& Text, const FVerseCodeModelScope& Scope, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const
{
	return UE::VerseCodeModel::FImporter::CanImportFieldVerseText(*this, Text, Scope, OutReasons);
}

TWeakPtr<FVerseCodeModelField> FVerseCodeModelProgramReader::ImportFieldVerseText(const FString& Text, FVerseCodeModelScope& Scope, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const
{
	return UE::VerseCodeModel::FImporter::ImportFieldVerseText(*this, Text, Scope, OutReasons);
}

bool FVerseCodeModelProgramReader::CanImportMembersVerseText(const FString& Text, const FVerseCodeModelClass& Class, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const
{
	return UE::VerseCodeModel::FImporter::CanImportMembersVerseText(*this, Text, Class, OutReasons);
}

bool FVerseCodeModelProgramReader::ImportMembersVerseText(const FString& Text, FVerseCodeModelClass& Class, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const
{
	return UE::VerseCodeModel::FImporter::ImportMembersVerseText(*this, Text, Class, OutReasons);
}

TOptional<FVerseCodeModelType> FVerseCodeModelProgramReader::ParseType(const FString& Text, const FVerseCodeModelScope& Scope, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const
{
	return UE::VerseCodeModel::FImporter::ParseTypeText(*this, Text, Scope, OutReasons);
}

TSharedPtr<FVerseCodeModelValue> FVerseCodeModelProgramReader::ParseValue(const FString& Text, const FVerseCodeModelType& Type, const FVerseCodeModelScope& Class, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const
{
	return UE::VerseCodeModel::FImporter::ParseValueText(*this, Text, Type, Class, OutReasons);
}

FString FVerseCodeModelProgramReader::GetClassNameFromText(const FString& Text) const
{
	return UE::VerseCodeModel::FImporter::GetClassNameFromText(Text);
}

bool FVerseCodeModelProgramReader::ImportClassText(const FString& Text, FVerseCodeModelClass& Class, UE::VerseCodeModel::Private::FRefusalReasons& OutReasons) const
{
	return UE::VerseCodeModel::FImporter::ImportClassText(*this, Text, Class, OutReasons);
}

bool FVerseCodeModelProgramReader::SaveClass(
	const FVerseCodeModelClass& Class,
	TConstArrayView<const FVerseCodeModelClass*> Companions,
	TConstArrayView<const FVerseCodeModelVerseModule*> ModuleCompanions) const
{
	return UE::VerseCodeModel::FWriter::SaveClass(*this, Class, Companions, ModuleCompanions);
}

FString FVerseCodeModelProgramReader::PrintAst(const UE::Core::FVersePath& VersePath) const
{
	const uLang::CDefinition* Definition = ResolveDefinition(VersePath);
	const uLang::CSemanticProgram* Program = GetSemanticProgram();
	if (Definition == nullptr || Program == nullptr)
	{
		return FString();
	}

	const uLang::CExpressionBase* Ast = Definition->GetAstNode();
	if (Ast == nullptr)
	{
		return FString();
	}

	return UE::VerseCodeModel::Private::ToFString(uLang::PrintAst(*Program, *Ast));
}

FString FVerseCodeModelProgramReader::PrintVst(const UE::Core::FVersePath& VersePath) const
{
	const uLang::CDefinition* Definition = ResolveDefinition(VersePath);
	if (Definition == nullptr)
	{
		return FString();
	}

	const uLang::CExpressionBase* Ast = Definition->GetAstNode();
	const Verse::Vst::Node* Vst = Ast != nullptr ? Ast->GetMappedVstNode() : nullptr;
	if (Vst == nullptr)
	{
		return FString();
	}

	// A class maps to the macro on the right of `name := class:`, which leaves the name out, so print from
	// the enclosing definition instead. The value usually sits in a clause, but accept a direct child too.
	const Verse::Vst::Node* Parent = Vst->GetParent();
	if (Parent != nullptr && Parent->IsA<Verse::Vst::Clause>())
	{
		Parent = Parent->GetParent();
	}
	if (Parent != nullptr && Parent->IsA<Verse::Vst::Definition>())
	{
		Vst = Parent;
	}

	TStringBuilder<4096> Text;
	UE::VerseCodeModel::Private::AppendVstTreeText(*Vst, nullptr, 0, Text);
	return FString(Text.ToString());
}

void FVerseCodeModelProgramReader::AppendMemoryReport(FVerseCodeModelMemoryReport& OutReport) const
{
	using namespace UE::VerseCodeModel::Private;

	SIZE_T CachesSize = 0;
	auto AddCache = [&OutReport, &CachesSize](FName Name, int32 Num, SIZE_T AllocatedSize)
	{
		OutReport.Caches.Add({ Name, Num, AllocatedSize });
		CachesSize += AllocatedSize;
	};

	// The only row that holds path text: every other cache names a path by its id in this one.
	AddCache(FName("Reader.PathCache"), Caches.Paths.Num(), GetVersePathKeyedAllocatedSize(Caches.Paths));
	AddCache(FName("Reader.ClassCache"), Caches.ClassIds.Num(), Caches.ClassIds.GetAllocatedSize());
	AddCache(FName("Reader.DirectSubtypeCache"), Caches.DirectSubtypes.Num(), GetPathIdListsAllocatedSize(Caches.DirectSubtypes));
	AddCache(FName("Reader.DirectSupertypeCache"), Caches.DirectSupertypes.Num(), GetPathIdListsAllocatedSize(Caches.DirectSupertypes));

	SIZE_T ModuleChildrenSize = Caches.ModuleChildren.GetAllocatedSize();
	for (const TPair<int32, FModuleChildren>& Entry : Caches.ModuleChildren)
	{
		ModuleChildrenSize += Entry.Value.Submodules.GetAllocatedSize() + Entry.Value.Classes.GetAllocatedSize();
	}
	AddCache(FName("Reader.ModuleChildrenCache"), Caches.ModuleChildren.Num(), ModuleChildrenSize);

	SIZE_T ClassesByFileSize = Caches.ClassesByFile.GetAllocatedSize();
	for (const TPair<FString, TArray<int32>>& Entry : Caches.ClassesByFile)
	{
		ClassesByFileSize += Entry.Key.GetAllocatedSize() + Entry.Value.GetAllocatedSize();
	}
	AddCache(FName("Reader.ClassesByFileCache"), Caches.ClassesByFile.Num(), ClassesByFileSize);

	OutReport.ReaderSize = sizeof(FVerseCodeModelProgramReader) + CachesSize;
	OutReport.LastCacheBuildSeconds = Caches.LastBuildSeconds;
	OutReport.bLastCacheBuildOffGameThread = Caches.bLastBuildOffGameThread;
	OutReport.LastCacheBuildTime = Caches.LastBuildTime;

	if (const TSharedPtr<IVerseCodeModelProgram> ProgramRead = GetProgramRead())
	{
		const UE::VerseCodeModel::FCompiledProgram& CompiledProgram = UE::VerseCodeModel::FCompiledProgram::Get(*ProgramRead);
		if (CompiledProgram.GetBuild().OwnsSourceProject())
		{
			OutReport.ProgramSourceProject = UE::VerseCodeModel::MeasureSourceProject(*CompiledProgram.GetSourceProject());
		}
	}
}
