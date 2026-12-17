// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/PlaceholderAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryHandle.h"

#include "HAL/Platform.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

bool AnalyzePlaceholder(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Placeholder, int32& OutNode)
{
	if (!IsMapped(Placeholder))
	{
		// TODO: the legacy analyzer reports a node with no mapping at no location (AppendGlitch, LSA:24165-24182)
		return false;
	}
	ReportGlitch(Analysis.Glitches, Placeholder, VerseLegacy::EDiagnostic::ErrSemantic_Placeholder);

	// As CExprPlaceholder::GetResultType: the unknown type, as of an error
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Placeholder_, GetSourceId(Analysis, Placeholder), true, TQueryHandle<FType>());
	return true;
}
