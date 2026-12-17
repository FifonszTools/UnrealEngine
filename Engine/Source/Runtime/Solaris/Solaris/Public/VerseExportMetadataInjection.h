// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AutoRTFM/Defines.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "uLang/CompilerPasses/ApiLayerInjections.h"
#include "uLang/Diagnostics/Diagnostics.h"
#include "uLang/Semantics/Expression.h"
#include "UObject/NameTypes.h"

namespace uLang { class CDiagnostics; class CClass; class CDefinition; }

struct AUTORTFM_DISABLE FVerseExportMetadataVisitor : public uLang::SAstVisitor
{
	virtual ~FVerseExportMetadataVisitor() = default;

	FVerseExportMetadataVisitor(
		const uLang::TSRef<uLang::CSemanticProgram>& InProgram,
		uLang::CDiagnostics& InDiagnostics,
		const uLang::CClass* InExportMetadataClass,
		uLang::TArray<uLang::SExportedMetadata>& OutEntries);

	//~ Begin SAstVisitor interface
	virtual void Visit(const char* FieldName, uLang::CAstNode& AstNode) override
	{
		VisitElement(AstNode);
	}
	virtual void VisitElement(uLang::CAstNode& AstNode) override;
	//~ End SAstVisitor interface

	int32 NodesVisited = 0;
	int32 AttributesExtracted = 0;

private:
	void CheckDefinitionForExportMetadata(const uLang::CDefinition& Definition, const uLang::CAstNode& UseNode);

	uLang::TSRef<uLang::CSemanticProgram> _Program;
	uLang::CDiagnostics& _Diagnostics;
	const uLang::CClass* _ExportMetadataClass;
	uLang::TArray<uLang::SExportedMetadata>& _OutEntries;
	::TSet<const uLang::CAstNode*> _VisitedNodes;
};

/**
 * Detects references to @export_metadata-annotated definitions in user code.
 */
class AUTORTFM_DISABLE FVerseExportMetadataInjection : public uLang::IIntraSemAnalysisInjection
{
public:
	//~ Begin IIntraSemAnalysisInjection interface
	SOLARIS_API virtual bool Ingest(
		const uLang::SIntraSemInjectArgs& Args,
		const uLang::SProgramContext& ProgramContext,
		const uLang::SBuildContext& BuildContext) override;
	//~ End IIntraSemAnalysisInjection interface

private:
	void Reset();

	/// Map of package names to items that reference any definitions with the `@export_metadata` attribute.
	/// This cache is local-per-build.
	TMap<FName, uLang::TArray<uLang::SExportedMetadata>> PackageToExportedMetadata;

	friend class FSolarisIde;
};
