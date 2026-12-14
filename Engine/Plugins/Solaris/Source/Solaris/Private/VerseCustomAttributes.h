// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_VERSE_COMPILER

#include "CoreMinimal.h"
#include "ULangCustomAttributes.h"
#include "VVMBuildDiagnostic.h"
#include "VerseVM/VVMCustomAttributeHandler.h"
#include "uLang/Semantics/Attributable.h"
#include "uLang/Semantics/SemanticProgram.h"

// Forward declarations
namespace uLang
{
class CExpressionBase;
} // namespace uLang

namespace Verse
{
struct AUTORTFM_DISABLE FApplyCustomAttribute
{
	using TProcessAttribute = bool (ICustomAttributeHandler* Handler, const CAttributeValue& Payload, const void* Definition, TArray<FString>& OutErrorMessages);

	template<typename VerseDefinitionType>
	FApplyCustomAttribute(const FDiagnosticLocus& InLocus, TSharedPtr<CAttributeValue>&& InAttributePayload, TSharedPtr<const VerseDefinitionType> InDefinitionPayload, TProcessAttribute* InProcessAttribute)
		: Locus(InLocus)
		, AttributePayload(MoveTemp(InAttributePayload))
		, DefinitionPayload(MoveTemp(InDefinitionPayload))
		, ProcessAttribute(InProcessAttribute)
	{
	}

	bool Apply(TArray<FDiagnostic>& OutDiagnostics);

private:
	FDiagnosticLocus Locus;
	TSharedPtr<CAttributeValue> AttributePayload;
	TSharedPtr<const void> DefinitionPayload;
	TProcessAttribute* ProcessAttribute;
};

struct AUTORTFM_DISABLE CustomAttributes
{
	template <typename UeDefinitionType>
	static TArray<FApplyCustomAttribute> Collect(const uLang::CSemanticProgram* SemanticProgram, const uLang::CDefinition* Definition, UeDefinitionType* UeDefinition);

private:

	static TSharedPtr<FClassDefinition>    MakeVerseDefinition(const uLang::CDefinition* Definition, UStruct* UeStruct);
	static TSharedPtr<FDataDefinition>     MakeVerseDefinition(const uLang::CDefinition* Definition, FProperty* UeProperty);
	static TSharedPtr<FFunctionDefinition> MakeVerseDefinition(const uLang::CDefinition* Definition, UFunction* UeFunction);
	static TSharedPtr<FEnumDefinition>     MakeVerseDefinition(const uLang::CDefinition* Definition, UEnum* UeEnum);
};

template <typename UeDefinitionType>
inline TArray<FApplyCustomAttribute> CustomAttributes::Collect(const uLang::CSemanticProgram* SemanticProgram, const uLang::CDefinition* Definition, UeDefinitionType* UeDefinition)
{
	uLang::TArray<const uLang::CExpressionBase*> CustomAttribs = Definition->GetPrototypeDefinition()->GetAttributes().GetAttributesWithAttribute(SemanticProgram->_customAttributeHandler, *SemanticProgram);
	if (CustomAttribs.Num() == 0)
	{
		return {};
	}

	TArray<FApplyCustomAttribute> Out;
	Out.Reserve(CustomAttribs.Num());

	auto VerseDefinition = MakeVerseDefinition(Definition, UeDefinition);

	using VerseDefinitionType = decltype(VerseDefinition)::ElementType;

	for (const uLang::CExpressionBase* Attrib : CustomAttribs)
	{
		TSharedPtr<CAttributeValue> Payload = ExtractCustomAttributeInfo(SemanticProgram, Attrib);

		auto ProcessAttribute = [](ICustomAttributeHandler* Handler, const CAttributeValue& Payload, const void* Definition, TArray<FString>& OutErrorMessages) {
			return Handler->ProcessAttribute(Payload, *static_cast<const VerseDefinitionType*>(Definition), OutErrorMessages);
		};
		Out.Add(FApplyCustomAttribute(MakeDiagnosticLocus(Attrib), MoveTemp(Payload), StaticCastSharedPtr<const void>(VerseDefinition), ProcessAttribute));
	}
	return Out;
}

} // namespace Verse

#endif // WITH_VERSE_COMPILER
