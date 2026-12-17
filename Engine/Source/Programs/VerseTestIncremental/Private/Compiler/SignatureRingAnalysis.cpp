// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/SignatureRingAnalysis.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/TypeExpressionQueries.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

bool ReportFunctionUseThatClosesRing(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Function, bool& bOutCloses)
{
	bOutCloses = false;
	if (Analysis.TypeRoot == nullptr || !IsSourceMember(*Function.Get()))
	{
		// No other root is read to know a signature
		return true;
	}
	switch (GetRingUse(Analysis.Context, Analysis.Project, *Analysis.TypeRoot, Function))
	{
	case ERingUse::Closes:
		break;
	case ERingUse::None:
	case ERingUse::HasData:
	case ERingUse::ThroughBody:
	default:
		// TODO: a ring with data and one through the body of a function with no return type
		return true;
	}

	const FDefinition& Declaration = *Function.Get();
	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	const VerseInc::CExpressionBase* Definee = Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition
		? static_cast<const VerseInc::CExprDefinition&>(*Node).Element().Get() : nullptr;
	if (Definee == nullptr || Definee->GetMappedVstNode().Member.IsNullOrEmpty())
	{
		// TODO: a definee with no Vst node of its own
		return false;
	}
	ReportGlitch(Analysis.Glitches, *Definee, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
		uLang::CUTF8String("The signature of function `%s` depends on itself.", Declaration.Name.AsCString()));
	bOutCloses = true;
	return true;
}
