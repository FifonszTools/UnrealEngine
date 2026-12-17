// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AutoRTFM/Defines.h"
#include "CoreMinimal.h" // To define DLLIMPORT/DLLEXPORT before uLang Common is included
#include "uLang/CompilerPasses/IAssemblerPass.h"

class FSolarisRuntime;

namespace Verse
{
struct FDiagnostic;
}
using FSolDiagnostic = Verse::FDiagnostic;

class AUTORTFM_DISABLE FSolarisBlueprintAssembler : public uLang::IAssemblerPass
{
public:
	explicit FSolarisBlueprintAssembler(TSharedPtr<FSolarisRuntime> InTargetRuntime);
	virtual ~FSolarisBlueprintAssembler() = default;

	//~ Begin uLang::IAssemblerPass interface
	virtual void TranslateExpressions(const uLang::TSRef<uLang::CSemanticProgram>& SemanticResult, const uLang::SBuildContext& BuildContext, const uLang::SProgramContext& ProgramContext) const override;
	virtual uLang::ELinkerResult Link(const uLang::SBuildContext& BuildContext, const uLang::SProgramContext& ProgramContext) const override;
	//~ End uLang::IAssemblerPass interface

protected:

	TSharedPtr<FSolarisRuntime> TargetRuntime;

private:
	void AppendGlitch(const uLang::SBuildContext& BuildContext, const FSolDiagnostic&) const;
	void AppendGlitch(const uLang::SBuildContext& BuildContext, uLang::SGlitchResult&&, const FSolDiagnostic&) const;

	void TranslateExpressions_JustDigest(const uLang::TSRef<uLang::CSemanticProgram>& SemanticResult, const uLang::SBuildContext& BuildContext, const uLang::SProgramContext& ProgramContext) const;
	void TranslateExpressions_GenerateCode(const uLang::TSRef<uLang::CSemanticProgram>& SemanticResult, const uLang::SBuildContext& BuildContext, const uLang::SProgramContext& ProgramContext) const;
	void GenerateDigestForPackage(uLang::CSemanticProgram& SemanticResult, const uLang::CAstPackage& Package, const uLang::SBuildContext& BuildContext) const;
};
