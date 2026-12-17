// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseExportMetadataInjection.h"
#include "HAL/PlatformTime.h"
#include "ISolarisModule.h"
#include "ISolarisRuntime.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SolarisCVars.h"
#include "ULangUEUtils.h"
#include "VerseExportMetadataLogging.h"
#include "uLang/CompilerPasses/CompilerTypes.h"
#include "uLang/CompilerPasses/SemanticAnalyzerPassUtils.h"
#include "uLang/Diagnostics/Diagnostics.h"
#include "uLang/Semantics/TypeAlias.h"
#include "uLang/SourceProject/PackageRole.h"
#include "uLang/Syntax/VstNode.h"

DEFINE_LOG_CATEGORY(LogVerseExportMetadata);

namespace
{
	AUTORTFM_DISABLE uLang::CSymbol GetFieldName(const uLang::CExprDefinition& Def)
	{
		using namespace uLang;
		const TSPtr<CExpressionBase>& Element = Def.Element();
		if (TSPtr<CExprIdentifierData> IdData = AsNullable<CExprIdentifierData>(Element))
		{
			return IdData->GetName();
		}
		if (TSPtr<CExprIdentifierUnresolved> IdUnresolved = AsNullable<CExprIdentifierUnresolved>(Element))
		{
			return IdUnresolved->_Symbol;
		}
		return uLang::CSymbol();
	}

	// Returns the field's string literal value, or empty TOptional if the RHS is not
	// a string literal. Distinguishes "not a string literal" (empty TOptional) from
	// "empty string literal" (set TOptional with empty value -- valid for Value).
	// The value may be wrapped in CExprInvokeType when the field type is a coercion target.
	AUTORTFM_DISABLE uLang::TOptional<uLang::CUTF8String> GetStringFieldValue(const uLang::CExprDefinition& Def)
	{
		using namespace uLang;
		TSPtr<CExpressionBase> ValueExpr = Def.Value();
		if (TSPtr<CExprInvokeType> InvokeType = AsNullable<CExprInvokeType>(ValueExpr))
		{
			ValueExpr = InvokeType->_Argument;
		}
		if (TSPtr<CExprString> StrExpr = AsNullable<CExprString>(ValueExpr))
		{
			return StrExpr->_String;
		}
		return {};
	}
}

FVerseExportMetadataVisitor::FVerseExportMetadataVisitor(
	const uLang::TSRef<uLang::CSemanticProgram>& InProgram,
	uLang::CDiagnostics& InDiagnostics,
	const uLang::CClass* InExportMetadataClass,
	uLang::TArray<uLang::SExportedMetadata>& OutEntries)
	: _Program(InProgram)
	, _Diagnostics(InDiagnostics)
	, _ExportMetadataClass(InExportMetadataClass)
	, _OutEntries(OutEntries)
{
}

void FVerseExportMetadataVisitor::VisitElement(uLang::CAstNode& AstNode)
{
	using namespace uLang;

	const uint32 Hash = GetTypeHash(&AstNode);
	if (_VisitedNodes.ContainsByHash(Hash, &AstNode))
	{
		return;
	}
	_VisitedNodes.AddByHash(Hash, &AstNode);
	++NodesVisited;

	// Covers existing definition types where @export_metadata is supported.
	const EAstNodeType NodeType = AstNode.GetNodeType();
	switch (NodeType)
	{
	case EAstNodeType::Identifier_Class:
	{
		const CExprIdentifierClass& ClassId = static_cast<const CExprIdentifierClass&>(AstNode);
		// Interfaces are modeled as CClass with _ClassKind == EClassKind::Interface,
		// so this case covers interface references too -- no separate Identifier_Interface.
		if (const CClass* Class = ClassId.GetClass(*_Program); Class && Class->_Generalized)
		{
			CheckDefinitionForExportMetadata(*Class->_Generalized, AstNode);
		}
		break;
	}
	case EAstNodeType::Identifier_Data:
	{
		const CExprIdentifierData& DataId = static_cast<const CExprIdentifierData&>(AstNode);
		CheckDefinitionForExportMetadata(DataId._DataDefinition, AstNode);
		break;
	}
	case EAstNodeType::Identifier_Function:
	{
		const CExprIdentifierFunction& FuncId = static_cast<const CExprIdentifierFunction&>(AstNode);
		CheckDefinitionForExportMetadata(FuncId._Function, AstNode);
		break;
	}
	default:
		break;
	}

	AstNode.VisitChildren(*this);
}

void FVerseExportMetadataVisitor::CheckDefinitionForExportMetadata(
	const uLang::CDefinition& Definition,
	const uLang::CAstNode& UseNode)
{
	using namespace uLang;

	const CDefinition& DefinitionAccessibilityRoot = Definition.GetDefinitionAccessibilityRoot();
	const uLang::TArray<SAttribute> Attrs = DefinitionAccessibilityRoot.GetAttributes().FindAttributes(_ExportMetadataClass, *_Program);

	// Resolved once and reused for both diagnostic locus and SnippetPath. May be
	// null; SGlitchLocus handles that as "no location" and we substitute an empty
	// SnippetPath on the emit path.
	const Verse::Vst::Node* MappedVstNode = UseNode.GetMappedVstNode();

	for (const SAttribute& Attr : Attrs)
	{
		// Archetype instantiation is enforced -- <computes> invocations have their RHS
		// args evaluated away at this point so the literals would be unreachable.
		const CExprArchetypeInstantiation* Arch = AsNullable<CExprArchetypeInstantiation>(Attr._Expression);
		if (!Arch)
		{
			continue;
		}
		++AttributesExtracted;

		uLang::TOptional<CUTF8String> CategoryOpt;
		uLang::TOptional<CUTF8String> KeyOpt;
		uLang::TOptional<CUTF8String> ValueOpt;

		auto ExtractFromExpr = [&](const CExpressionBase& Expr)
		{
			const CExprDefinition* Def = AsNullable<CExprDefinition>(&Expr);
			if (!Def)
			{
				return;
			}
			const CSymbol FieldName = GetFieldName(*Def);
			const CUTF8StringView FieldNameView = FieldName.AsStringView();
			if      (FieldNameView == "Category") { CategoryOpt = GetStringFieldValue(*Def); }
			else if (FieldNameView == "Key")      { KeyOpt      = GetStringFieldValue(*Def); }
			else if (FieldNameView == "Value")    { ValueOpt    = GetStringFieldValue(*Def); }
		};

		for (const TSRef<CExpressionBase>& Arg : Arch->Arguments())
		{
			ExtractFromExpr(*Arg);
		}
		for (const TSRef<CExpressionBase>& BodyExpr : Arch->_BodyAst.Exprs())
		{
			ExtractFromExpr(*BodyExpr);
		}

		// Validate the attribute and its arguments.
		bool bMalformed = false;
		auto ReportMalformed = [&](const char* Msg)
		{
			_Diagnostics.AppendGlitch(
				SGlitchResult(EDiagnostic::ErrSemantic_ExportMetadataMalformed, Msg),
				SGlitchLocus(MappedVstNode));
			bMalformed = true;
		};
		if (!CategoryOpt.IsSet() || CategoryOpt->IsEmpty())
		{
			ReportMalformed("@export_metadata Category must be a valid string literal.");
		}
		if (!KeyOpt.IsSet() || KeyOpt->IsEmpty())
		{
			ReportMalformed("@export_metadata Key must be a valid string literal.");
		}
		if (!ValueOpt.IsSet())
		{
			ReportMalformed("@export_metadata Value must be a valid/empty string literal.");
		}
		if (bMalformed)
		{
			continue;
		}

		CUTF8String Category = MoveTemp(*CategoryOpt);
		CUTF8String Key      = MoveTemp(*KeyOpt);
		CUTF8String Value    = MoveTemp(*ValueOpt);

		auto ValidatePayloadField = [&](const char* FieldName, const CUTF8String& FieldValue) -> bool
		{
			const CUTF8StringView View = FieldValue.ToStringView();
			const int32 Len = View.ByteLen();
			for (int32 I = 0; I < Len; ++I)
			{
				if (View[I] == '|')
				{
					_Diagnostics.AppendGlitch(
						SGlitchResult(
							EDiagnostic::ErrSemantic_ExportMetadataFieldContainsDelimiter,
							CUTF8String("@export_metadata field `%s` must not contain `|`. Value: '%s'.", FieldName, FieldValue.AsCString())),
						SGlitchLocus(MappedVstNode));
					return false;
				}
			}
			return true;
		};
		if (!ValidatePayloadField("Category", Category)) { continue; }
		if (!ValidatePayloadField("Key",      Key))      { continue; }
		if (!ValidatePayloadField("Value",    Value))    { continue; }

		const CUTF8String SnippetPath = MappedVstNode ? CUTF8StringView(MappedVstNode->GetSnippetPath()) : CUTF8StringView();
		_OutEntries.Add(SExportedMetadata{MoveTemp(Category), MoveTemp(Key), MoveTemp(Value), SnippetPath});
	}
}

void FVerseExportMetadataInjection::Reset()
{
	PackageToExportedMetadata.Empty();
}

bool FVerseExportMetadataInjection::Ingest(
	const uLang::SIntraSemInjectArgs& Args,
	const uLang::SProgramContext& ProgramContext,
	const uLang::SBuildContext& BuildContext)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FVerseExportMetadataInjection::Ingest);
	Reset();

	using namespace uLang;
	const TSharedRef<ISolarisRuntime> Runtime = ISolarisModule::Get().GetRuntime();

	if (!Verse::CVarUseExportMetadata.GetValueOnAnyThread())
	{
		// NOTE: (yiliang.siew) If the cvar is hotfixed off while it was previously on we still want to clear the cache to
		// avoid having incorrect information persist.
		Runtime->ClearAllPackagesExportedMetadata();
		return /*bHaltCompilation=*/false;
	}

	// Only run after all attributes are resolved, since we're looking for `export_metadata` attributes.
	if (Args._InjectionPass != ESemanticPass::SemanticPass_Code)
	{
		return /*bHaltCompilation=*/false;
	}

	const TSRef<CSemanticProgram>& SemanticProgram = Args._Program;

	// NOTE: (yiliang.siew) We're only interested in references to annotated definitions from user code.
	// Additionally, we must scan user sources for these references, not their digests, since things like
	// function bodies can be the ones making such references.
	uLang::TArray<const CAstPackage*> SourceUserPackages;
	uLang::TArray<const CAstPackage*> ExternalUserPackages;
	for (const CAstCompilationUnit* CompilationUnit : SemanticProgram->_AstProject->OrderedCompilationUnits())
	{
		for (const CAstPackage* Package : CompilationUnit->Packages())
		{
			const bool bIsUserPackage = Package->_VerseScope == uLang::Cases<uLang::EVerseScope::PublicUser, uLang::EVerseScope::InternalUser>;
			if (!bIsUserPackage)
			{
				continue;
			}
			if (Package->_Role == uLang::EPackageRole::Source)
			{
				SourceUserPackages.Add(Package);
			}
			else if (Package->_Role == uLang::EPackageRole::External)
			{
				ExternalUserPackages.Add(Package);
			}
			// NOTE: (yiliang.siew) we don't care about capturing the references or storing them for other types of packages.
		}
	}

	if (SourceUserPackages.IsEmpty() && ExternalUserPackages.IsEmpty())
	{
		return /*bHaltCompilation=*/false;
	}

	for (const CAstPackage* Package : ExternalUserPackages)
	{
		uLang::TArray<SExportedMetadata> CachedEntries;
		const FName PackageName = FULangConversionUtils::ULangStrToFName(Package->_Name);
		if (Runtime->GetPackageExportedMetadata(PackageName, CachedEntries))
		{
			PackageToExportedMetadata.Add(PackageName, MoveTemp(CachedEntries));
		}
	}

	if (!SourceUserPackages.IsEmpty())
	{
		CClass* ExportMetadataClass = SemanticProgram->FindDefinitionByVersePath<CClass>("/Verse.org/Diagnostics/export_metadata");
		if (!ensureMsgf(ExportMetadataClass, TEXT("The `export_metadata` definition was not found even though the injection for it was enabled!")))
		{
			BuildContext._Diagnostics->AppendGlitch(SGlitchResult(
				EDiagnostic::ErrSemantic_Internal,
				"Unable to find `/Verse.org/Diagnostics/export_metadata`. The Verse standard library may not have loaded correctly."));
			return /*bHaltCompilation=*/false;
		}

		for (const CAstPackage* Package : SourceUserPackages)
		{
			uLang::TArray<SExportedMetadata> PackageEntries;
			FVerseExportMetadataVisitor Visitor(SemanticProgram, *BuildContext._Diagnostics, ExportMetadataClass, PackageEntries);
			Package->VisitChildren(Visitor);

			const FName PackageName = FULangConversionUtils::ULangStrToFName(Package->_Name);
			PackageToExportedMetadata.Add(PackageName, MoveTemp(PackageEntries));
		}
	}

	return /*bHaltCompilation=*/false;
}
