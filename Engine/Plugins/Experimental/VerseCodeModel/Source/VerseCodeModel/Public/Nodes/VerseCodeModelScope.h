// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "VerseCodeModelResult.h"

#include "VerseCodeModelScope.generated.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModel;
class FVerseCodeModelValue;

namespace UE::VerseCodeModel
{
struct FModelBuilder;
}

UENUM(BlueprintType)
enum class EVerseCodeModelFieldFilter : uint8
{
	/** Not a filter; reflection requires a zero entry. */
	None = 0 UMETA(Hidden),
	Own = 1 << 0,
	Inherited = 1 << 1,
	All = Own | Inherited
};
ENUM_CLASS_FLAGS(EVerseCodeModelFieldFilter)

/**
 * A named scope the model holds as a root: a module or a class. It is addressed by its own Verse path, and found as a
 * parent by that path through the model rather than held by one. It holds the data members (fields) and functions it
 * declares itself, and what works on them without knowing about inheritance; a class adds what it inherits.
 *
 * Only named scopes are nodes. A file, a part of a module and the control scopes of a function body are scopes to the
 * compiler but have no Verse path, and a function is a member, not a scope node.
 */
class FVerseCodeModelScope : public FVerseCodeModelNode
{
public:
	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return IsScopeKind(InTestedKind); }

	UE_API virtual ~FVerseCodeModelScope() override;

	UE_API const UE::Core::FVersePath& GetVersePath() const;

	/**
	 * The module declaring this scope, found through the model by Verse path; null for a package, and while the model
	 * cannot answer. Not a stored parent: a build may evict a module node nobody holds, so a pointer could dangle.
	 */
	UE_API virtual const FVerseCodeModelNode* GetParentNode() const override;

	/** Own fields, then own functions. */
	UE_API virtual void GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const override;

	/**
	 * A member step: the member's name, owned by the scope declaring it, with the signature when the scope declares the
	 * name more than once. Unset for anything that is not one of this scope's own members.
	 */
	UE_API virtual TOptional<FVerseCodeModelNodeStep> GetStepTo(const FVerseCodeModelNode& Child) const override;

	/** A member by name, as GetField and GetFunction read them; null for any other step. */
	UE_API virtual const FVerseCodeModelNode* FindChild(const FVerseCodeModelNodeStep& Step) const override;

	/**
	 * Whether an access edit (SetAccess and the like) may give Level to a declaration of this scope, its own or a
	 * member's, or replace it there. Every level but epic_internal for a scope a source file declares; a class a
	 * generator declares takes that one too. Text that is imported keeps the level it spells either way.
	 * See FVerseCodeModelClass.
	 */
	UE_API virtual bool CanStateAccessLevel(EVerseCodeModelAccess Level) const;

	/** The fields the filter asks for: a scope's own; a class adds what it inherits. */
	UE_API virtual TArray<TSharedRef<const FVerseCodeModelField>> GetFields(EVerseCodeModelFieldFilter Filter = EVerseCodeModelFieldFilter::Own) const;

	UE_API const TArray<TSharedRef<FVerseCodeModelField>>& GetMutableFields();

	/** By name, among every field GetFields(All) lists. */
	UE_API TWeakPtr<const FVerseCodeModelField> GetField(FName FieldName) const;

	/** By name, among the scope's own fields. */
	UE_API TWeakPtr<FVerseCodeModelField> GetMutableField(FName FieldName);

	UE_API bool IsNameAmbiguous(FName FieldName) const;

	UE_API bool IsNameDeclared(FName Name, EVerseCodeModelFieldFilter Filter = EVerseCodeModelFieldFilter::All) const;

	UE_API TVerseCodeModelNodeResult<FVerseCodeModelField> AddField(FName FieldName, TSharedRef<FVerseCodeModelValue> InitialValue);

	UE_API FVerseCodeModelResult RemoveField(FName FieldName);

	UE_API FVerseCodeModelResult RenameField(FName FieldName, FName NewFieldName);

	UE_API FName MakeUniqueFieldName(FName BaseName) const;

	/** The functions the filter asks for: a scope's own; a class adds what it inherits. */
	UE_API virtual TArray<TSharedRef<const FVerseCodeModelFunction>> GetFunctions(EVerseCodeModelFieldFilter Filter = EVerseCodeModelFieldFilter::Own) const;

	UE_API const TArray<TSharedRef<FVerseCodeModelFunction>>& GetMutableFunctions();

	UE_API TWeakPtr<const FVerseCodeModelFunction> GetFunction(FName FunctionName, const FString& Signature = FString()) const;

	UE_API TWeakPtr<FVerseCodeModelFunction> GetMutableFunction(FName FunctionName, const FString& Signature = FString());

	UE_API FVerseCodeModelResult RemoveFunction(FName FunctionName);

	UE_API FVerseCodeModelResult RemoveFunction(const FVerseCodeModelFunction& Function);

	UE_API FVerseCodeModelResult RenameFunction(FName FunctionName, FName NewFunctionName);

	UE_API FVerseCodeModelResult RenameFunction(const FVerseCodeModelFunction& Function, FName NewFunctionName);

	/**
	 * Adds the data member Verse text declares, with its initializer. Its type is resolved through the program in this
	 * scope and any `using` in the text, and a name the scope already has gets a numeric suffix. Refused for text that
	 * is not one member declaration with an initializer, a class text included, for a member that does not fit the
	 * scope (a module takes no var and no override), and for a scope the model no longer holds.
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelField> ImportFieldVerseText(const FString& Text);

	/** What ImportFieldVerseText would answer for Text, with nothing changed. */
	UE_API FVerseCodeModelResult CanImportFieldVerseText(const FString& Text) const;

	/**
	 * Adds the function Verse text declares, body included, resolved through the program in this scope and any `using`
	 * in the text. Refused for text that is not one function declaration, for a function that does not fit the scope,
	 * and for a scope the model no longer holds.
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelFunction> ImportFunctionVerseText(const FString& Text);

	/** What ImportFunctionVerseText would answer for Text, with nothing changed. */
	UE_API FVerseCodeModelResult CanImportFunctionVerseText(const FString& Text) const;

protected:
	UE_API FVerseCodeModelScope(FVerseCodeModel& InCodeModel, UE::Core::FVersePath InVersePath);

	virtual const UE::Core::FVersePath* GetRootVersePath() const override final { return &VersePath; }

	virtual FVerseCodeModel* GetRootCodeModel() const override final { return &CodeModel; }

	/** Whether a save has anything to do for the scope's own members: one edited, added, taken out or removed. */
	UE_API bool AreMembersModified() const;

	/** Whether a member may be added here, refused with the reason otherwise: a module needs a file to declare it in. */
	virtual FVerseCodeModelResult CanDeclareNewMember() const { return FVerseCodeModelResult::Ok(); }

	/** Refused for a scope the model no longer holds: text imported into it would reach no file and no listener. */
	virtual FVerseCodeModelResult CheckHeldForImport() const = 0;

	/** The model that made this instance. Never outlived: only the model's cache owns a scope for longer than a call. */
	FVerseCodeModel& CodeModel;

	UE::Core::FVersePath VersePath;

	TArray<TSharedRef<FVerseCodeModelField>> Fields;

	TArray<TSharedRef<FVerseCodeModelFunction>> Functions;

	/** How many fields the scope's own source declares, which a removal is measured against. */
	int32 SourceFieldNum = 0;

	int32 SourceFunctionNum = 0;

private:
	friend struct UE::VerseCodeModel::FModelBuilder;
};

#undef UE_API
