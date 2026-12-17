// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_VERSE_COMPILER

#include "AutoRTFM/Defines.h"
#include "Templates/SharedPointer.h"
#include "uLang/CompilerPasses/ApiLayerInjections.h" // for IPostSemAnalysisInjection

class FSolarisIde;
class FSolarisRuntime;

namespace UE::VersePackage
{

/**
 * Stages the asset usage of every source package in a build (see VerseAssetUsage.h) in the given runtime's compiled
 * package registry. The owning IDE commits it if the build succeeds and discards it otherwise.
 */
class AUTORTFM_DISABLE FAssetUsageInjection : public uLang::IPostSemAnalysisInjection
{
public:
	// The owning IDE owns this injection, so it outlives it.
	FAssetUsageInjection(TSharedRef<FSolarisRuntime> InRuntime, const FSolarisIde& InOwner);

private:
	//~ Begin IPostSemAnalysisInjection interface
	virtual bool Ingest(const uLang::TSRef<uLang::CSemanticProgram>& SemanticResult, const uLang::SProgramContext& ProgramContext, const uLang::SBuildContext& BuildContext) override;
	//~ End IPostSemAnalysisInjection interface

	TSharedRef<FSolarisRuntime> Runtime;
	const FSolarisIde* Owner;
};

}

#endif // WITH_VERSE_COMPILER
