// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseMarketplaceInjection.h"

#include "VerseMarketplace.h"

#include "uLang/CompilerPasses/CompilerTypes.h"

bool FVerseMarketplaceInjection::Ingest(
	const uLang::SProgramContext& ProgramContext,
	const uLang::SBuildContext& BuildContext)
{
	FVerseMarketplace Marketplace;
	Marketplace(*ProgramContext._Program, *BuildContext._Diagnostics);
	return false;
}
