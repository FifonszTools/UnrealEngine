// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#if WITH_VERSE_COMPILER

#include "SolBuildDiagnostic.h"
#include "SolBuildDiagnostic_Internal.h"
#include "HAL/IConsoleManager.h"
#include "ISolarisIde.h"
#include "ULangUEUtils.h"

#include "Logging/StructuredLog.h"

#include "uLang/Diagnostics/Glitch.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Syntax/VstNode.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseBuild, Log, All);

namespace AssetLocusUtils
{
	bool CVar_Verse_EnableAssetLocus = true;
	static FAutoConsoleVariableRef CVarVerseEnableAssetLocus(TEXT("Verse.EnableAssetLocus"), CVar_Verse_EnableAssetLocus, TEXT(""), ECVF_Default);

	AUTORTFM_DISABLE const uLang::CUTF8String& FindAssetLocus(const Verse::Vst::Definition& Definition)
	{
		// Prepended @attributes are in the Aux data
		if (Verse::Vst::TNodePtr<Verse::Vst::Clause> Aux = Definition.GetAux())
		{
			for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& AuxChild : Aux->GetChildren())
			{
				// Two child nodes, name and body
				// Clause:                           @asset_locus { Whence := "MyPlugin/MyAsset.MyAsset" } breaks down into
				//     Macro:
				//         [0]Identifier:             asset_locus
				//         [1]Clause:
				//             [0]Definition:         Whence := "MyPlugin/MyAsset.MyAsset"
				//                 [0]Identifier:     Whence
				//                 [1]Clause:
				//                     [0]StringLiteral: MyPlugin/MyAsset.MyAsset

				if (const Verse::Vst::Clause* ChildClause = AuxChild->AsNullable<Verse::Vst::Clause>())
				{
					if (!ChildClause->IsEmpty())
					{
						if (const Verse::Vst::Macro* MacroAttribute = ChildClause->GetChild(0)->AsNullable<Verse::Vst::Macro>())
						{
							// Check that Identifier == "asset_locus"
							const Verse::Vst::Identifier* MacroName = MacroAttribute->GetName()->AsNullable<Verse::Vst::Identifier>();
							if (MacroName && MacroName->GetSourceText() == "asset_locus")
							{
								ULANG_ASSERTF(MacroAttribute->GetChildCount() == 2, "asset_locus attribute expects a macro with a single clause");

								const Verse::Vst::TNodeRef<Verse::Vst::Clause> MacroClause = MacroAttribute->GetClause(0);

								ULANG_ASSERTF(MacroClause->GetChildCount() == 1, "asset_locus's macro clause should have a single child");

								const Verse::Vst::Definition* MacroDefinition = MacroClause->GetChild(0)->AsNullable<Verse::Vst::Definition>();
								const Verse::Vst::Clause* MacroDefinitionClause = MacroDefinition ? MacroDefinition->GetOperandRight()->AsNullable<Verse::Vst::Clause>() : nullptr;

								ULANG_ASSERTF(MacroDefinition && MacroDefinitionClause && MacroDefinitionClause->GetChildCount() == 1, "asset_locus's definition clause should have a single child");

								const Verse::Vst::StringLiteral* StringLiteral = MacroDefinitionClause->GetChild(0)->AsNullable<Verse::Vst::StringLiteral>();

								ULANG_ASSERTF(StringLiteral, "asset_locus's macro clause should contain a definition with a clause and a string literal");

								return StringLiteral->GetSourceText();
							}
						}
					}
				}
			}
		}

		return uLang::CUTF8String::GetEmpty();
	}


	AUTORTFM_DISABLE void BuildAssetLocus(const Verse::Vst::Node& Node, uLang::CUTF8StringBuilder& OutStringBuilder)
	{
		if (const Verse::Vst::Node* Parent = Node.GetParent())
		{
			BuildAssetLocus(*Parent, OutStringBuilder);
		}

		if (Node.GetElementType() == Verse::Vst::NodeType::Definition)
		{
			const uLang::CUTF8String& AssetLocusString = FindAssetLocus(Node.As<Verse::Vst::Definition>());
			if (AssetLocusString.IsFilled())
			{
				if (!OutStringBuilder.IsEmpty())
				{
					OutStringBuilder.Append(":");
				}
				OutStringBuilder.Append(AssetLocusString);
			}
		}
	}
}


const TSharedRef<ISolarisIdeDiagnostics> MakeNoLoggingIdeDiagnostics()
{
	return MakeIdeDiagnostics([](const FSolDiagnostic& Diagnostic) {});
}

const TSharedRef<ISolarisIdeDiagnostics> MakeDefaultLoggingIdeDiagnostics()
{
	return MakeIdeDiagnostics([](const FSolDiagnostic& Diagnostic) { LogDefaultDiagnosticMessage(Diagnostic); });
}

FSolDiagnostic SolBuildDiagnosticUtils::MakeSolDiagnosticFromGlitch(const uLang::SGlitch& Glitch)
{
	const uLang::SDiagnosticInfo& GlitchInfo = Glitch._Result.GetInfo();

	ELogVerbosity::Type Severity;
	switch (GlitchInfo.Severity)
	{
	case uLang::EDiagnosticSeverity::Warning:
		Severity = ELogVerbosity::Warning;
		break;
	case uLang::EDiagnosticSeverity::Error:
		Severity = ELogVerbosity::Error;
		break;
	case uLang::EDiagnosticSeverity::Info:
	case uLang::EDiagnosticSeverity::Ok:
		Severity = ELogVerbosity::Display;
		break;

	default:
		ULANG_UNREACHABLE();
	};

	uLang::CUTF8String AssetLocus;
	if (AssetLocusUtils::CVar_Verse_EnableAssetLocus)
	{
		if (Glitch._Locus._VstIdentifier.IsValid())
		{
			uLang::CUTF8StringBuilder StringBuilder;
			AssetLocusUtils::BuildAssetLocus(*Glitch._Locus._VstIdentifier, StringBuilder);

			AssetLocus = StringBuilder.MoveToString();
		}
	}

	return {
		.Info = {
			.ReferenceCode = Glitch._Result.GetInfo().ReferenceCode,
			.Severity = Severity,
			.Message = FULangConversionUtils::ULangStrToFString(Glitch._Result._Message)
		},
		.Location = {
			.FilePath = FULangConversionUtils::ULangStrToFString(Glitch._Locus._SnippetPath),
			.RowSpan = FIntPoint(Glitch._Locus._Range.BeginRow() + 1, Glitch._Locus._Range.EndRow() + 1),
			.ColSpan = FIntPoint(Glitch._Locus._Range.BeginColumn() + 1, Glitch._Locus._Range.EndColumn() + 1),
			.OptionalAssetLocus = FULangConversionUtils::ULangStrToFString(AssetLocus)
		}
	};
}

void LogDefaultDiagnosticMessage(const FSolDiagnostic& BuildDiagnostic)
{
	if (BuildDiagnostic.Info.Severity == ELogVerbosity::Error)
	{
		FString SeverityStr = ::ToString(BuildDiagnostic.Info.Severity);
		UE_LOGFMT_NSLOC(LogVerseBuild, Error, "VerseBuild", "ScriptError", "{DiagnosticFile}({DiagnosticRowSpanX},{DiagnosticColSpanX}, {DiagnosticRowSpanY},{DiagnosticColSpanY}): Script {DiagnosticSeverity} {DiagnosticReferenceCode}: {DiagnosticMessage}",
			("DiagnosticFile", BuildDiagnostic.Location.FilePath), ("DiagnosticRowSpanX", *FString::FromInt(BuildDiagnostic.Location.RowSpan.X)), ("DiagnosticColSpanX", *FString::FromInt(BuildDiagnostic.Location.ColSpan.X)),
			("DiagnosticRowSpanY", *FString::FromInt(BuildDiagnostic.Location.RowSpan.Y)), ("DiagnosticColSpanY", *FString::FromInt(BuildDiagnostic.Location.ColSpan.Y)),
			("DiagnosticSeverity", SeverityStr), ("DiagnosticReferenceCode", *FString::FromInt(BuildDiagnostic.Info.ReferenceCode)),
			("DiagnosticMessage", BuildDiagnostic.Info.Message));
	}
	else if (BuildDiagnostic.Info.Severity == ELogVerbosity::Warning)
	{
		LogWarningDiagnosticMessage(BuildDiagnostic);
	}
	else
	{
		LogDisplayDiagnosticMessage(BuildDiagnostic);
	}
}

void LogDiagnosticMessageAsSuccess(const FSolDiagnostic& BuildDiagnostic)
{
	if (BuildDiagnostic.Info.Severity == uLang::Cases<ELogVerbosity::Error, ELogVerbosity::Warning>)
	{
		LogWarningDiagnosticMessage(BuildDiagnostic);
	}
	else
	{
		LogDisplayDiagnosticMessage(BuildDiagnostic);
	}
}

void LogWarningDiagnosticMessage(const FSolDiagnostic& BuildDiagnostic)
{
	FString SeverityStr = ::ToString(BuildDiagnostic.Info.Severity);
	UE_LOGFMT_NSLOC(LogVerseBuild, Warning, "VerseBuild", "ScriptError", "{DiagnosticFile}({DiagnosticRowSpanX},{DiagnosticColSpanX}, {DiagnosticRowSpanY},{DiagnosticColSpanY}): Script {DiagnosticSeverity} {DiagnosticReferenceCode}: {DiagnosticMessage}",
		("DiagnosticFile", BuildDiagnostic.Location.FilePath), ("DiagnosticRowSpanX", *FString::FromInt(BuildDiagnostic.Location.RowSpan.X)), ("DiagnosticColSpanX", *FString::FromInt(BuildDiagnostic.Location.ColSpan.X)),
		("DiagnosticRowSpanY", *FString::FromInt(BuildDiagnostic.Location.RowSpan.Y)), ("DiagnosticColSpanY", *FString::FromInt(BuildDiagnostic.Location.ColSpan.Y)),
		("DiagnosticSeverity", SeverityStr), ("DiagnosticReferenceCode", *FString::FromInt(BuildDiagnostic.Info.ReferenceCode)),
		("DiagnosticMessage", BuildDiagnostic.Info.Message));
}

void LogDisplayDiagnosticMessage(const FSolDiagnostic& BuildDiagnostic)
{
	FString SeverityStr = ::ToString(BuildDiagnostic.Info.Severity);
	UE_LOGFMT_NSLOC(LogVerseBuild, Display, "VerseBuild", "ScriptError", "{DiagnosticFile}({DiagnosticRowSpanX},{DiagnosticColSpanX}, {DiagnosticRowSpanY},{DiagnosticColSpanY}): Script {DiagnosticSeverity} {DiagnosticReferenceCode}: {DiagnosticMessage}",
		("DiagnosticFile", BuildDiagnostic.Location.FilePath), ("DiagnosticRowSpanX", *FString::FromInt(BuildDiagnostic.Location.RowSpan.X)), ("DiagnosticColSpanX", *FString::FromInt(BuildDiagnostic.Location.ColSpan.X)),
		("DiagnosticRowSpanY", *FString::FromInt(BuildDiagnostic.Location.RowSpan.Y)), ("DiagnosticColSpanY", *FString::FromInt(BuildDiagnostic.Location.ColSpan.Y)),
		("DiagnosticSeverity", SeverityStr), ("DiagnosticReferenceCode", *FString::FromInt(BuildDiagnostic.Info.ReferenceCode)),
		("DiagnosticMessage", BuildDiagnostic.Info.Message));
}

#endif // WITH_VERSE_COMPILER
