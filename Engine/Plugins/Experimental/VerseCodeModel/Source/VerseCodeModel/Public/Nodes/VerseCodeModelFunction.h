// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelBodyOwner.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelType.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "VerseCodeModelFunction.generated.h"

#define UE_API VERSECODEMODEL_API

namespace UE::VerseCodeModel
{
struct FModelBuilder;
}

UENUM(BlueprintType)
enum class EVerseCodeModelFunctionImplementation : uint8
{
	Declared,
	/** A signature alone, as an interface or an abstract class declares it. */
	Missing,
	/** Declared <native>: the body is in C++. */
	Native
};

struct FVerseCodeModelFunctionParameter
{
	FString Name;

	FVerseCodeModelType Type;
};

struct FVerseCodeModelParsedDeclaration
{
	FString ParametersText;

	TArray<FVerseCodeModelFunctionParameter> Parameters;

	FString ReturnTypeText;

	TArray<FString> CallSpecifiers;

	FString BodyText;
};

/** What the text of a function declaration spells, read by the parser alone: no name is resolved. */
struct FVerseCodeModelFunctionDeclarationText
{
	FString Name;

	/** The words on the name, without their brackets, in source order: `public`, `override`, `final`. */
	TArray<FString> NameSpecifiers;

	/** The parameter list with its parentheses, as the printer spells it. */
	FString ParametersText;

	/** The words on the parameter list, without their brackets, in source order: `transacts`, `decides`. */
	TArray<FString> CallSpecifiers;

	/** Empty for a declaration that states no return type. */
	FString ReturnTypeText;

	/** The body's statements, each printed on its own; empty for a declaration without a body. */
	FString BodyText;
};

/** A function of a class or of a module. Its body, and the scope the body's expressions resolve in, are FVerseCodeModelBodyOwner's. */
class FVerseCodeModelFunction : public FVerseCodeModelMember, public FVerseCodeModelBodyOwner
{
private:
	struct FPrivateToken
	{
		explicit FPrivateToken() = default;
	};

public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::Function;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	FVerseCodeModelFunction(FPrivateToken, FName InName, UE::Core::FVersePath InVersePath);

	UE_API virtual ~FVerseCodeModelFunction() override;

	UE_NONCOPYABLE(FVerseCodeModelFunction)

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	UE_API virtual bool IsModified() const override;

	const FString& GetDeclarationText() const { return DeclarationText; }

	UE_API bool SetDeclarationText(const FString& Text);

	/**
	 * The function's declaration and body as Verse text, spelled in the scope of its class or module, under the
	 * `using` lines it needs. Unset for a function no open class or module holds, and for one that cannot be written.
	 */
	UE_API TOptional<FString> ExportVerseText() const;

	const FString& GetParametersText() const { return Parsed.ParametersText; }

	const TArray<FVerseCodeModelFunctionParameter>& GetParameters() const { return Parsed.Parameters; }

	UE_API bool RenameParameter(int32 Index, const FString& NewName);

	UE_API bool AddParameter(const FString& ParameterText);

	UE_API bool RemoveParameter(int32 Index);

	UE_API bool SetParameterType(int32 Index, const FString& TypeText);

	UE_API bool SetReturnType(const FString& TypeText);

	const FString& GetBodyText() const { return Parsed.BodyText; }

	/**
	 * Replaces the body as text. The tree GetBody hands out afterwards is read from this text, so a client that held
	 * nodes of the previous tree finds them again by path. Text equal to the body already there changes nothing, and
	 * text that makes the declaration read as the source's does leaves the function with nothing to write.
	 */
	UE_API bool SetBodyText(const FString& NewBodyText);

	/**
	 * Text as the one function declaration it spells, `Name<public>(Count:int)<transacts>:int = Count + 1`, with no
	 * function or class to ask.
	 *
	 * @return Unset, with the reason logged, for text the parser refuses, and for text that spells anything but one
	 *         function declaration named by an identifier
	 */
	UE_API static TOptional<FVerseCodeModelFunctionDeclarationText> ParseDeclarationText(const FString& Text);

	/**
	 * The overload as the last build compiled it: the parameter types as uLang spells them, `(:int,:[]char)`. What tells
	 * same-named functions apart, in GetFunction and in node paths, so it stays put while the declaration is edited and
	 * changes at the build that sees the edit: GetParameters reads the parameters as edited.
	 */
	const FString& GetSignature() const { return Signature; }

	UE_API bool Matches(FName FunctionName, const FString& InSignature = FString()) const;

	UE_API virtual bool IsOverrideOf(const FVerseCodeModelMember& Overridden) const override;

	const FString& GetReturnTypeText() const { return Parsed.ReturnTypeText; }

	const TArray<FString>& GetCallSpecifiers() const { return Parsed.CallSpecifiers; }

	EVerseCodeModelFunctionImplementation GetImplementation() const { return Implementation; }

	/** The body, then the arguments of each attribute that has some. */
	UE_API virtual void GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const override;

	/** The implied Body slot, for the body; `@name` for the arguments of an attribute (FVerseCodeModelAttributeList::GetStepToArgument); unset for anything else. */
	UE_API virtual TOptional<FVerseCodeModelNodeStep> GetStepTo(const FVerseCodeModelNode& Child) const override;

private:
	friend struct UE::VerseCodeModel::FModelBuilder;

	void Reset(FName InName, UE::Core::FVersePath InVersePath);

	virtual const FVerseCodeModelNode& GetOwnerNode() const override { return *this; }

	virtual FString GetOwnerDisplayName() const override;

	virtual UE::Core::FVersePath GetAccessContextProgramVersePath() const override;

	virtual const FString& GetOwnedBodyText() const override { return Parsed.BodyText; }

	virtual bool IsOwnerRemoved() const override { return IsDeclarationRemoved(); }

	virtual bool DeclaresBody() const override { return Implementation == EVerseCodeModelFunctionImplementation::Declared; }

	virtual TSharedPtr<FVerseCodeModelBlockExpr> ReadBodyFromText() const override;

	virtual bool ApplyRenderedBodyText(const FString& RenderedBodyText) override;

	/** Refused for a function no scope holds and for a declaration the change cannot be written into. */
	virtual FVerseCodeModelResult CanChangeSpecifier(EVerseCodeModelMemberSpecifier Specifier, bool bAdd) const override;

	/** Writes the specifier into the declaration text, which the specifiers are read back from. */
	virtual FVerseCodeModelResult ApplySpecifier(EVerseCodeModelMemberSpecifier Specifier, bool bAdd) override;

	virtual TSharedPtr<const FVerseCodeModelMember> FindCounterpartIn(FVerseCodeModelClass& Class) const override;

	FString DeclarationText;

	FString Signature;

	FVerseCodeModelParsedDeclaration Parsed;

	EVerseCodeModelFunctionImplementation Implementation = EVerseCodeModelFunctionImplementation::Declared;
};

#undef UE_API
