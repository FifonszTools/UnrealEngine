// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_COMPILER

#include "VerseCustomAttributes.h"

#include "AutoRTFM/Defines.h"
#include "ULangUEUtils.h" // for FULangConversionUtils::FStringToULangStr()
#include "VerseVM/VVMCustomAttributeHandler.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Semantics/SemanticScope.h"
#include "uLang/Semantics/TypeVariable.h"

namespace Verse
{

bool FApplyCustomAttribute::Apply(TArray<FDiagnostic>& OutDiagnostics)
{
	FName AttributeName;
	if (AttributePayload->Type == EAttributeValueType::Type)
	{
		AttributeName = FName(static_cast<CAttributeTypeValue*>(AttributePayload.Get())->TypeName);
	}
	else if (AttributePayload->Type == EAttributeValueType::Class)
	{
		AttributeName = FName(static_cast<CAttributeClassValue*>(AttributePayload.Get())->ClassType->TypeName);
	}

	// Return `true` to indicate this task may be removed and dependent tasks may
	// run.  Such tasks should query the metadata to ensure this task completed
	// successfully.
	ICustomAttributeHandler* Handler = ICustomAttributeHandler::FindHandlerForAttribute(AttributeName);
	if (!Handler)
	{
		OutDiagnostics.Add(FDiagnostic{
			FDiagnosticInfo{
							uLang::GetDiagnosticInfo(uLang::EDiagnostic::ErrAssembler_Internal).ReferenceCode,
							ELogVerbosity::Error,
							FString::Printf(TEXT("No custom handler for attribute: %s"), *AttributeName.ToString())},
			Locus
        });
		return true;
	}

	TArray<FString> ErrorMessages;
	if (!ProcessAttribute(Handler, *AttributePayload, DefinitionPayload.Get(), ErrorMessages))
	{
		for (FString& ErrorMessage : ErrorMessages)
		{
			OutDiagnostics.Add(FDiagnostic{
				FDiagnosticInfo{
								uLang::GetDiagnosticInfo(uLang::EDiagnostic::ErrAssembler_AttributeError).ReferenceCode,
								ELogVerbosity::Error,
								MoveTemp(ErrorMessage)},
				Locus
            });
		}
		return true;
	}

	return true;
}

TSharedPtr<FClassDefinition> CustomAttributes::MakeVerseDefinition(const uLang::CDefinition* Definition, UStruct* UeStruct)
{
	return MakeShared<FClassDefinition>(UeStruct, Definition->IsNative());
}

TSharedPtr<FDataDefinition> CustomAttributes::MakeVerseDefinition(const uLang::CDefinition* Definition, FProperty* UeProperty)
{
	using namespace uLang;

	const CDataDefinition& DataDefinition = Definition->AsChecked<CDataDefinition>();

	const FDataDefinition::EKind Kind = DataDefinition.IsVar()
		? FDataDefinition::EKind::Variable
		: FDataDefinition::EKind::Constant;

	FVerseAccessSpecifier AccessSpecifier;
	const SAccessLevel& AccessLevel = DataDefinition.DerivedAccessLevel();
	AccessSpecifier.Kind = static_cast<EVerseAccessLevel>(AccessLevel._Kind);
	if (AccessSpecifier.Kind == EVerseAccessLevel::Scoped)
	{
		const int32 NumScopes = AccessLevel._Scopes.Num();
		AccessSpecifier.ScopeModulePaths.Reserve(NumScopes);
		for (int32 ScopeIdx = 0; ScopeIdx < NumScopes; ++ScopeIdx)
		{
			AccessSpecifier.ScopeModulePaths.Add(FULangConversionUtils::ULangStrToFString(AccessLevel._Scopes[ScopeIdx]->GetScopePath()));
		}
	}

	return MakeShared<FDataDefinition>(UeProperty, Kind, Definition->DerivedAccessLevel()._Kind == SAccessLevel::EKind::Public, Definition->IsNative(), Definition->_EnclosingScope.CanAccessEpicInternal(), MoveTemp(AccessSpecifier));
}

TSharedPtr<FFunctionDefinition> CustomAttributes::MakeVerseDefinition(const uLang::CDefinition* Definition, UFunction* UeFunction)
{
	return MakeShared<FFunctionDefinition>(UeFunction);
}

TSharedPtr<FEnumDefinition> CustomAttributes::MakeVerseDefinition(const uLang::CDefinition* Definition, UEnum* UeEnum)
{
	return MakeShared<FEnumDefinition>(UeEnum);
}

} // namespace Verse

#endif // WITH_VERSE_COMPILER
