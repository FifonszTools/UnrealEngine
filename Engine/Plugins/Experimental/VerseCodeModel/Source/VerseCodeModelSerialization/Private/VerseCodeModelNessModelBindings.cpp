// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelNessModelBindings.h"

#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Misc/AssertionMacros.h"
#include "NessInternalPrivateMemberPtr.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelLoadedNodes.h"
#include "Templates/Tuple.h"
#include "Templates/TypeCompatibleBytes.h"
#include "Templates/UnrealTemplate.h"
#include "VerseCodeModelNessBindings.h"
#include "VerseCodeModelNessRuntime.h"

namespace UE::VerseCodeModel::Serialization::Private
{

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(ModulePathMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelModulePath, Spelling, FString);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

static_assert(sizeof(FVerseCodeModelModulePath) == 16 && alignof(FVerseCodeModelModulePath) == 8, "FVerseCodeModelModulePath changed layout: save any member it gained in FModulePathBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(AccessSpecifierMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelAccessSpecifier, Level, EVerseCodeModelAccess);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelAccessSpecifier, Scopes, TArray<FVerseCodeModelModulePath>);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

static_assert(sizeof(FVerseCodeModelAccessSpecifier) == 24 && alignof(FVerseCodeModelAccessSpecifier) == 8, "FVerseCodeModelAccessSpecifier changed layout: save any member it gained in FAccessSpecifierBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(EffectSetMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelEffectSet, Effects, TArray<EVerseCodeModelEffect>);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

static_assert(sizeof(FVerseCodeModelEffectSet) == 16 && alignof(FVerseCodeModelEffectSet) == 8, "FVerseCodeModelEffectSet changed layout: save any member it gained in FEffectSetBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(AccessMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelAccess, Specifier, FVerseCodeModelAccessSpecifier);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelAccess, SourceSpecifier, FVerseCodeModelAccessSpecifier);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelAccess, bExplicit, bool);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelAccess, bSourceExplicit, bool);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

static_assert(sizeof(FVerseCodeModelAccess) == 56 && alignof(FVerseCodeModelAccess) == 8, "FVerseCodeModelAccess changed layout: save any member it gained in FAccessBinding, then update this size and bump Framing::Version.");

// Parent is not saved: it is the back-link of whatever holds the node, and that holder's Load sets it again.
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(NodeMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelNode, Parent, const FVerseCodeModelNode*);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

// CodeModel is not saved: it is the model that made the class, a reference fixed at construction. Ness never creates an
// FVerseCodeModelClass, which has no constructor it could call; it only loads into an instance the live model already
// holds, as undo and redo do, and that instance keeps its model.
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(ClassMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, VersePath, UE::Core::FVersePath);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, Fields, TArray<TSharedRef<FVerseCodeModelField>>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, SourceFieldNum, int32);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, Supertypes, TArray<FVerseCodeModelSupertype>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, ClassKind, EVerseCodeModelClassKind);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, Specifiers, TArray<EVerseCodeModelClassSpecifier>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, SourceSpecifiers, TArray<EVerseCodeModelClassSpecifier>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, WriteIntent, EVerseCodeModelWriteIntent);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, Functions, TArray<TSharedRef<FVerseCodeModelFunction>>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, SourceFunctionNum, int32);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, Access, FVerseCodeModelAccess);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, ConstructorAccess, FVerseCodeModelAccess);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, Authorship, EVerseCodeModelClassAuthorship);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, AttributeList, FVerseCodeModelAttributeList);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, SourceVersePath, UE::Core::FVersePath);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, RenamedReferences, TArray<UE::Core::FVersePath>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, BlockClauses, TArray<TSharedRef<FVerseCodeModelBlockClause>>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, SourceBlockClauseNum, int32);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, Effects, FVerseCodeModelEffectSet);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelClass, SourceEffects, FVerseCodeModelEffectSet);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelClass) == 384 && alignof(FVerseCodeModelClass) == 8, "FVerseCodeModelClass changed layout: save any member it gained in FClassBinding, then update this size and bump Framing::Version.");

// bEditable is not saved: it is what the last build says of the module's source, and a save never outlives a build.
// CodeModel is not either, as for a class.
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(ModuleMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelVerseModule, VersePath, UE::Core::FVersePath);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelVerseModule, Fields, TArray<TSharedRef<FVerseCodeModelField>>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelVerseModule, SourceFieldNum, int32);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelVerseModule, Functions, TArray<TSharedRef<FVerseCodeModelFunction>>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelVerseModule, SourceFunctionNum, int32);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelVerseModule, WriteIntent, EVerseCodeModelWriteIntent);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(MemberMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelMember, Name, FName);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelMember, SourceName, FName);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelMember, VersePath, UE::Core::FVersePath);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelMember, Origin, EVerseCodeModelMemberOrigin);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelMember, Access, FVerseCodeModelAccess);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelMember, AttributeList, FVerseCodeModelAttributeList);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelMember, Specifiers, TArray<EVerseCodeModelMemberSpecifier>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelMember, SourceSpecifiers, TArray<EVerseCodeModelMemberSpecifier>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelMember, OverriddenVersePath, UE::Core::FVersePath);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelMember, WriteIntent, EVerseCodeModelWriteIntent);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelMember) == 200 && alignof(FVerseCodeModelMember) == 8, "FVerseCodeModelMember changed layout: save any member it gained in FFieldBinding and FFunctionBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(FieldMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelField, Value, TSharedRef<FVerseCodeModelValue>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelField, Storage, EVerseCodeModelFieldStorage);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelField, SourceStorage, EVerseCodeModelFieldStorage);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelField, VarAccess, FVerseCodeModelAccess);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelField, Initializer, EVerseCodeModelFieldInitializer);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelField, bHasAccessors, bool);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelField, SourceInitializer, EVerseCodeModelFieldInitializer);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelField, OverriddenValue, TSharedPtr<FVerseCodeModelValue>);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelField) == 296 && alignof(FVerseCodeModelField) == 8, "FVerseCodeModelField changed layout: save any member it gained in FFieldBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(FunctionMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelFunction, DeclarationText, FString);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelFunction, Parsed, FVerseCodeModelParsedDeclaration);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelFunction, Implementation, EVerseCodeModelFunctionImplementation);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelFunction, Signature, FString);
// FVerseCodeModelBodyOwner's Body and BodyTextOfTree are not saved: the tree is read again from Parsed.BodyText whenever
// that text differs from the one the tree was read from, which is how a restored declaration gets its tree back.
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelBodyOwner) == 40 && alignof(FVerseCodeModelBodyOwner) == 8, "FVerseCodeModelBodyOwner changed layout: save any member it gained in the bindings of the nodes that derive from it, then update this size and bump Framing::Version.");
static_assert(sizeof(FVerseCodeModelFunction) == 360 && alignof(FVerseCodeModelFunction) == 8, "FVerseCodeModelFunction changed layout: save any member it gained in FFunctionBinding, then update this size and bump Framing::Version.");

// The body tree is not saved, as a function's is not: it is read again from BodyText when that text moved on from it.
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(BlockClauseMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelBlockClause, BodyText, FString);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelBlockClause, SourceIndex, int32);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelBlockClause, WriteIntent, EVerseCodeModelWriteIntent);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelBlockClause) == 80 && alignof(FVerseCodeModelBlockClause) == 8, "FVerseCodeModelBlockClause changed layout: save any member it gained in FBlockClauseBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(TypeMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelType, Formers, TArray<EVerseCodeModelTypeFormer>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelType, Kind, EVerseCodeModelTypeKind);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelType, VersePath, UE::Core::FVersePath);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelType, Text, FString);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelType, Operands, TArray<FVerseCodeModelType>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelType, SubtypeConstraint, EVerseCodeModelSubtypeConstraint);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelType) == 72 && alignof(FVerseCodeModelType) == 8, "FVerseCodeModelType changed layout: save any member it gained in FTypeBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(ValueBaseMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelValue, Original, TSharedPtr<const FVerseCodeModelValue>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelValue, DeclaredType, FVerseCodeModelType);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelValue) == 104 && alignof(FVerseCodeModelValue) == 8, "FVerseCodeModelValue changed layout: save any member it gained in FValueBaseBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(DefaultValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelDefaultValue, Value, TSharedRef<const FVerseCodeModelValue>);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelDefaultValue) == 16 && alignof(FVerseCodeModelDefaultValue) == 8, "FVerseCodeModelDefaultValue changed layout: save any member it gained in FDefaultValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(LogicValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelLogicValue, Value, bool);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelLogicValue) == 112 && alignof(FVerseCodeModelLogicValue) == 8, "FVerseCodeModelLogicValue changed layout: save any member it gained in TLiteralValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(IntValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelIntValue, Value, int64);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelIntValue) == 112 && alignof(FVerseCodeModelIntValue) == 8, "FVerseCodeModelIntValue changed layout: save any member it gained in TLiteralValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(FloatValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelFloatValue, Value, double);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelFloatValue) == 112 && alignof(FVerseCodeModelFloatValue) == 8, "FVerseCodeModelFloatValue changed layout: save any member it gained in TLiteralValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(RationalValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelRationalValue, Value, FVerseCodeModelRational);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelRationalValue) == 120 && alignof(FVerseCodeModelRationalValue) == 8, "FVerseCodeModelRationalValue changed layout: save any member it gained in TLiteralValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(StringValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelStringValue, Value, FString);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelStringValue) == 120 && alignof(FVerseCodeModelStringValue) == 8, "FVerseCodeModelStringValue changed layout: save any member it gained in TLiteralValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(Char8ValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelChar8Value, Value, uint8);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelChar8Value) == 112 && alignof(FVerseCodeModelChar8Value) == 8, "FVerseCodeModelChar8Value changed layout: save any member it gained in TLiteralValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(Char32ValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelChar32Value, Value, uint32);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelChar32Value) == 112 && alignof(FVerseCodeModelChar32Value) == 8, "FVerseCodeModelChar32Value changed layout: save any member it gained in TLiteralValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(ArchetypeValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelArchetypeValue, InstantiatedType, FVerseCodeModelType);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelArchetypeValue, bCanInstantiate, bool);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelArchetypeValue, Children, TArray<FVerseCodeModelArchetypeValue::FChild>);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelArchetypeValue) == 200 && alignof(FVerseCodeModelArchetypeValue) == 8, "FVerseCodeModelArchetypeValue changed layout: save any member it gained in FArchetypeValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(ArrayValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelArrayValue, Elements, TArray<FVerseCodeModelArrayValue::FElement>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelArrayValue, DefaultElement, FVerseCodeModelDefaultValue);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelArrayValue, SourceElementNum, int32);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelArrayValue) == 144 && alignof(FVerseCodeModelArrayValue) == 8, "FVerseCodeModelArrayValue changed layout: save any member it gained in FArrayValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(OptionValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelOptionValue, Held, TSharedPtr<FVerseCodeModelValue>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelOptionValue, DefaultValue, FVerseCodeModelDefaultValue);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelOptionValue, bHeldSinceConstruction, bool);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelOptionValue) == 144 && alignof(FVerseCodeModelOptionValue) == 8, "FVerseCodeModelOptionValue changed layout: save any member it gained in FOptionValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(MapValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelMapValue, Entries, TArray<FVerseCodeModelMapValue::FEntry>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelMapValue, DefaultEntry, FVerseCodeModelDefaultValue);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelMapValue, SourceEntryNum, int32);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelMapValue) == 144 && alignof(FVerseCodeModelMapValue) == 8, "FVerseCodeModelMapValue changed layout: save any member it gained in FMapValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(TupleValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelTupleValue, Elements, TArray<TSharedRef<FVerseCodeModelValue>>);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelTupleValue) == 120 && alignof(FVerseCodeModelTupleValue) == 8, "FVerseCodeModelTupleValue changed layout: save any member it gained in FTupleValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(AssetValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelAssetValue, TypeVersePath, UE::Core::FVersePath);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelAssetValue, ObjectPath, FString);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelAssetValue) == 136 && alignof(FVerseCodeModelAssetValue) == 8, "FVerseCodeModelAssetValue changed layout: save any member it gained in FAssetValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(ReferenceValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelReferenceValue, ReferencedVersePath, UE::Core::FVersePath);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelReferenceValue) == 120 && alignof(FVerseCodeModelReferenceValue) == 8, "FVerseCodeModelReferenceValue changed layout: save any member it gained in FReferenceValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(ExpressionValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelExpressionValue, Expression, TSharedRef<FVerseCodeModelExpr>);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelExpressionValue) == 120 && alignof(FVerseCodeModelExpressionValue) == 8, "FVerseCodeModelExpressionValue changed layout: save any member it gained in FExpressionValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(ExprMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelExpr, Original, TSharedPtr<const FVerseCodeModelExpr>);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(UnsupportedValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelUnsupportedValue, AstNodeName, FString);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelUnsupportedValue) == 120 && alignof(FVerseCodeModelUnsupportedValue) == 8, "FVerseCodeModelUnsupportedValue changed layout: save any member it gained in FUnsupportedValueBinding, then update this size and bump Framing::Version.");

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(UnknownDefaultValueMembers)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseCodeModelUnknownDefaultValue, TypeDefault, FVerseCodeModelDefaultValue);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
static_assert(sizeof(FVerseCodeModelUnknownDefaultValue) == 120 && alignof(FVerseCodeModelUnknownDefaultValue) == 8, "FVerseCodeModelUnknownDefaultValue changed layout: save any member it gained in FUnknownDefaultValueBinding, then update this size and bump Framing::Version.");

// The model's SetParentNode is protected; the holder bindings set the back-link themselves.
static void Hold(const FVerseCodeModelNode& Holder, FVerseCodeModelNode& Held)
{
	Held.*NodeMembers::_Parent = &Holder;
}

static void Unhold(const FVerseCodeModelNode& Holder, FVerseCodeModelNode& Held)
{
	if (Held.*NodeMembers::_Parent == &Holder)
	{
		Held.*NodeMembers::_Parent = nullptr;
	}
}

template <typename ItemType>
static void HoldAll(const FVerseCodeModelNode& Holder, const TArray<ItemType>& Items)
{
	for (const ItemType& Item : Items)
	{
		Hold(Holder, Item.Value.Get());
	}
}

template <typename ItemType>
static void UnholdAll(const FVerseCodeModelNode& Holder, const TArray<ItemType>& Items)
{
	for (const ItemType& Item : Items)
	{
		Unhold(Holder, Item.Value.Get());
	}
}

/** The arguments of a holder's attributes are its child nodes, as its values are. */
static void HoldAttributeArguments(const FVerseCodeModelNode& Holder, const TArray<FVerseCodeModelAttribute>& Attributes)
{
	for (const FVerseCodeModelAttribute& Attribute : Attributes)
	{
		if (Attribute.Value.IsValid())
		{
			Hold(Holder, *Attribute.Value);
		}
	}
}

static void UnholdAttributeArguments(const FVerseCodeModelNode& Holder, const TArray<FVerseCodeModelAttribute>& Attributes)
{
	for (const FVerseCodeModelAttribute& Attribute : Attributes)
	{
		if (Attribute.Value.IsValid())
		{
			Unhold(Holder, *Attribute.Value);
		}
	}
}

/** What the binding of a value's class makes the value of and for, while a saved class is loaded. */
static FValueConstruction& GetValueConstruction()
{
	const FLoadState* Loading = GetRuntime().Loading;
	checkf(Loading != nullptr && Loading->ValueConstruction != nullptr, TEXT("A value is made only while a saved class is loaded."));
	return *Loading->ValueConstruction;
}

/** The next member, a struct of a type that has no default constructor, read into an object of its own. */
template <typename ObjectType>
static ObjectType LoadConstructed(Ness::FMemberLoader& Members)
{
	TTypeCompatibleBytes<ObjectType> Storage;
	Ness::ConstructAndLoadStruct(Storage.GetTypedPtr(), Members.GrabStruct());
	ObjectType Loaded = MoveTemp(*Storage.GetTypedPtr());
	Storage.GetTypedPtr()->~ObjectType();
	return Loaded;
}

void FModulePathBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelModulePath& Src,
	const FVerseCodeModelModulePath* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace ModulePathMembers;

	Dst.Add(MemberIds[0], Spelling.SaveMember(Src.*_Spelling, Ctx));
}

void FModulePathBinding::Load(FVerseCodeModelModulePath& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace ModulePathMembers;

	check(Method == Ness::ECustomLoadMethod::Assign);
	Ness::FMemberLoader Members(Src);
	Spelling.LoadMember(Dst.*_Spelling, Members);
}

void FEffectSetBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelEffectSet& Src,
	const FVerseCodeModelEffectSet* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace EffectSetMembers;

	Dst.Add(MemberIds[0], Effects.SaveMember(Src.*_Effects, Ctx));
}

void FEffectSetBinding::Load(FVerseCodeModelEffectSet& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace EffectSetMembers;

	check(Method == Ness::ECustomLoadMethod::Assign);
	Ness::FMemberLoader Members(Src);
	Effects.LoadMember(Dst.*_Effects, Members);
}

void FAccessSpecifierBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelAccessSpecifier& Src,
	const FVerseCodeModelAccessSpecifier* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace AccessSpecifierMembers;

	Dst.Add(MemberIds[0], Level.SaveMember(Src.*_Level, Ctx));
	Dst.Add(MemberIds[1], Scopes.SaveMember(Src.*_Scopes, Ctx));
}

void FAccessSpecifierBinding::Load(FVerseCodeModelAccessSpecifier& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace AccessSpecifierMembers;

	check(Method == Ness::ECustomLoadMethod::Assign);
	Ness::FMemberLoader Members(Src);
	Level.LoadMember(Dst.*_Level, Members);
	Scopes.LoadMember(Dst.*_Scopes, Members);
}

void FAccessBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelAccess& Src,
	const FVerseCodeModelAccess* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace AccessMembers;

	Dst.Add(MemberIds[0], Specifier.SaveMember(Src.*_Specifier, Ctx));
	Dst.Add(MemberIds[1], SourceSpecifier.SaveMember(Src.*_SourceSpecifier, Ctx));
	Dst.Add(MemberIds[2], bExplicit.SaveMember(Src.*_bExplicit, Ctx));
	Dst.Add(MemberIds[3], bSourceExplicit.SaveMember(Src.*_bSourceExplicit, Ctx));
}

void FAccessBinding::Load(FVerseCodeModelAccess& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace AccessMembers;

	check(Method == Ness::ECustomLoadMethod::Assign);
	Ness::FMemberLoader Members(Src);
	Specifier.LoadMember(Dst.*_Specifier, Members);
	SourceSpecifier.LoadMember(Dst.*_SourceSpecifier, Members);
	bExplicit.LoadMember(Dst.*_bExplicit, Members);
	bSourceExplicit.LoadMember(Dst.*_bSourceExplicit, Members);
}

bool FAccessBinding::Diff(const FVerseCodeModelAccess& A, const FVerseCodeModelAccess& B, const Ness::FBindContext& Ctx) const
{
	using namespace AccessMembers;

	return Specifier.DiffMember(A.*_Specifier, B.*_Specifier, MemberIds[0], Ctx)
		|| SourceSpecifier.DiffMember(A.*_SourceSpecifier, B.*_SourceSpecifier, MemberIds[1], Ctx)
		|| bExplicit.DiffMember(A.*_bExplicit, B.*_bExplicit, MemberIds[2], Ctx)
		|| bSourceExplicit.DiffMember(A.*_bSourceExplicit, B.*_bSourceExplicit, MemberIds[3], Ctx);
}

void FClassBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelClass& Src,
	const FVerseCodeModelClass* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace ClassMembers;

	Dst.Add(MemberIds[0], VersePath.SaveMember(Src.*_VersePath, Ctx));
	Dst.Add(MemberIds[1], Fields.SaveMember(Src.*_Fields, Ctx));
	Dst.Add(MemberIds[2], SourceFieldNum.SaveMember(Src.*_SourceFieldNum, Ctx));
	Dst.Add(MemberIds[3], Supertypes.SaveMember(Src.*_Supertypes, Ctx));
	Dst.Add(MemberIds[4], ClassKind.SaveMember(Src.*_ClassKind, Ctx));
	Dst.Add(MemberIds[5], Specifiers.SaveMember(Src.*_Specifiers, Ctx));
	Dst.Add(MemberIds[6], SourceSpecifiers.SaveMember(Src.*_SourceSpecifiers, Ctx));
	Dst.Add(MemberIds[7], WriteIntent.SaveMember(Src.*_WriteIntent, Ctx));
	Dst.Add(MemberIds[8], Functions.SaveMember(Src.*_Functions, Ctx));
	Dst.Add(MemberIds[9], SourceFunctionNum.SaveMember(Src.*_SourceFunctionNum, Ctx));
	Dst.Add(MemberIds[10], Access.SaveMember(Src.*_Access, Ctx));
	Dst.Add(MemberIds[11], ConstructorAccess.SaveMember(Src.*_ConstructorAccess, Ctx));
	Dst.Add(MemberIds[12], Authorship.SaveMember(Src.*_Authorship, Ctx));
	Dst.Add(MemberIds[13], Attributes.SaveMember((Src.*_AttributeList).Attributes, Ctx));
	Dst.Add(MemberIds[14], SourceAttributes.SaveMember((Src.*_AttributeList).SourceAttributes, Ctx));
	Dst.Add(MemberIds[15], SourceVersePath.SaveMember(Src.*_SourceVersePath, Ctx));
	Dst.Add(MemberIds[16], RenamedReferences.SaveMember(Src.*_RenamedReferences, Ctx));
	Dst.Add(MemberIds[17], BlockClauses.SaveMember(Src.*_BlockClauses, Ctx));
	Dst.Add(MemberIds[18], SourceBlockClauseNum.SaveMember(Src.*_SourceBlockClauseNum, Ctx));
	Dst.Add(MemberIds[19], Effects.SaveMember(Src.*_Effects, Ctx));
	Dst.Add(MemberIds[20], SourceEffects.SaveMember(Src.*_SourceEffects, Ctx));
}

void FClassBinding::Load(FVerseCodeModelClass& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace ClassMembers;

	check(Method == Ness::ECustomLoadMethod::Assign);
	Ness::FMemberLoader Members(Src);
	VersePath.LoadMember(Dst.*_VersePath, Members);
	for (const TSharedRef<FVerseCodeModelField>& Field : Dst.*_Fields)
	{
		Unhold(Dst, Field.Get());
	}
	Fields.LoadMember(Dst.*_Fields, Members);
	for (const TSharedRef<FVerseCodeModelField>& Field : Dst.*_Fields)
	{
		Hold(Dst, Field.Get());
	}
	SourceFieldNum.LoadMember(Dst.*_SourceFieldNum, Members);
	Supertypes.LoadMember(Dst.*_Supertypes, Members);
	ClassKind.LoadMember(Dst.*_ClassKind, Members);
	Specifiers.LoadMember(Dst.*_Specifiers, Members);
	SourceSpecifiers.LoadMember(Dst.*_SourceSpecifiers, Members);
	WriteIntent.LoadMember(Dst.*_WriteIntent, Members);
	for (const TSharedRef<FVerseCodeModelFunction>& Function : Dst.*_Functions)
	{
		Unhold(Dst, Function.Get());
	}
	Functions.LoadMember(Dst.*_Functions, Members);
	for (const TSharedRef<FVerseCodeModelFunction>& Function : Dst.*_Functions)
	{
		Hold(Dst, Function.Get());
	}
	SourceFunctionNum.LoadMember(Dst.*_SourceFunctionNum, Members);
	Access.LoadMember(Dst.*_Access, Members);
	ConstructorAccess.LoadMember(Dst.*_ConstructorAccess, Members);
	Authorship.LoadMember(Dst.*_Authorship, Members);
	UnholdAttributeArguments(Dst, (Dst.*_AttributeList).Attributes);
	Attributes.LoadMember((Dst.*_AttributeList).Attributes, Members);
	HoldAttributeArguments(Dst, (Dst.*_AttributeList).Attributes);
	SourceAttributes.LoadMember((Dst.*_AttributeList).SourceAttributes, Members);
	SourceVersePath.LoadMember(Dst.*_SourceVersePath, Members);
	RenamedReferences.LoadMember(Dst.*_RenamedReferences, Members);
	for (const TSharedRef<FVerseCodeModelBlockClause>& BlockClause : Dst.*_BlockClauses)
	{
		Unhold(Dst, BlockClause.Get());
	}
	BlockClauses.LoadMember(Dst.*_BlockClauses, Members);
	for (const TSharedRef<FVerseCodeModelBlockClause>& BlockClause : Dst.*_BlockClauses)
	{
		Hold(Dst, BlockClause.Get());
	}
	SourceBlockClauseNum.LoadMember(Dst.*_SourceBlockClauseNum, Members);
	Effects.LoadMember(Dst.*_Effects, Members);
	SourceEffects.LoadMember(Dst.*_SourceEffects, Members);
}

bool FClassBinding::Diff(const FVerseCodeModelClass& A, const FVerseCodeModelClass& B, const Ness::FBindContext& Ctx) const
{
	using namespace ClassMembers;

	return VersePath.DiffMember(A.*_VersePath, B.*_VersePath, MemberIds[0], Ctx)
		|| Fields.DiffMember(A.*_Fields, B.*_Fields, MemberIds[1], Ctx)
		|| SourceFieldNum.DiffMember(A.*_SourceFieldNum, B.*_SourceFieldNum, MemberIds[2], Ctx)
		|| Supertypes.DiffMember(A.*_Supertypes, B.*_Supertypes, MemberIds[3], Ctx)
		|| ClassKind.DiffMember(A.*_ClassKind, B.*_ClassKind, MemberIds[4], Ctx)
		|| Specifiers.DiffMember(A.*_Specifiers, B.*_Specifiers, MemberIds[5], Ctx)
		|| SourceSpecifiers.DiffMember(A.*_SourceSpecifiers, B.*_SourceSpecifiers, MemberIds[6], Ctx)
		|| WriteIntent.DiffMember(A.*_WriteIntent, B.*_WriteIntent, MemberIds[7], Ctx)
		|| Functions.DiffMember(A.*_Functions, B.*_Functions, MemberIds[8], Ctx)
		|| SourceFunctionNum.DiffMember(A.*_SourceFunctionNum, B.*_SourceFunctionNum, MemberIds[9], Ctx)
		|| Access.DiffMember(A.*_Access, B.*_Access, MemberIds[10], Ctx)
		|| ConstructorAccess.DiffMember(A.*_ConstructorAccess, B.*_ConstructorAccess, MemberIds[11], Ctx)
		|| Authorship.DiffMember(A.*_Authorship, B.*_Authorship, MemberIds[12], Ctx)
		|| Attributes.DiffMember((A.*_AttributeList).Attributes, (B.*_AttributeList).Attributes, MemberIds[13], Ctx)
		|| SourceAttributes.DiffMember((A.*_AttributeList).SourceAttributes, (B.*_AttributeList).SourceAttributes, MemberIds[14], Ctx)
		|| SourceVersePath.DiffMember(A.*_SourceVersePath, B.*_SourceVersePath, MemberIds[15], Ctx)
		|| RenamedReferences.DiffMember(A.*_RenamedReferences, B.*_RenamedReferences, MemberIds[16], Ctx)
		|| BlockClauses.DiffMember(A.*_BlockClauses, B.*_BlockClauses, MemberIds[17], Ctx)
		|| SourceBlockClauseNum.DiffMember(A.*_SourceBlockClauseNum, B.*_SourceBlockClauseNum, MemberIds[18], Ctx)
		|| Effects.DiffMember(A.*_Effects, B.*_Effects, MemberIds[19], Ctx)
		|| SourceEffects.DiffMember(A.*_SourceEffects, B.*_SourceEffects, MemberIds[20], Ctx);
}

void FModuleBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelVerseModule& Src,
	const FVerseCodeModelVerseModule* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace ModuleMembers;

	Dst.Add(MemberIds[0], VersePath.SaveMember(Src.*_VersePath, Ctx));
	Dst.Add(MemberIds[1], Fields.SaveMember(Src.*_Fields, Ctx));
	Dst.Add(MemberIds[2], SourceFieldNum.SaveMember(Src.*_SourceFieldNum, Ctx));
	Dst.Add(MemberIds[3], Functions.SaveMember(Src.*_Functions, Ctx));
	Dst.Add(MemberIds[4], SourceFunctionNum.SaveMember(Src.*_SourceFunctionNum, Ctx));
	Dst.Add(MemberIds[5], WriteIntent.SaveMember(Src.*_WriteIntent, Ctx));
}

void FModuleBinding::Load(FVerseCodeModelVerseModule& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace ModuleMembers;

	check(Method == Ness::ECustomLoadMethod::Assign);
	Ness::FMemberLoader Members(Src);
	VersePath.LoadMember(Dst.*_VersePath, Members);
	for (const TSharedRef<FVerseCodeModelField>& Field : Dst.*_Fields)
	{
		Unhold(Dst, Field.Get());
	}
	Fields.LoadMember(Dst.*_Fields, Members);
	for (const TSharedRef<FVerseCodeModelField>& Field : Dst.*_Fields)
	{
		Hold(Dst, Field.Get());
	}
	SourceFieldNum.LoadMember(Dst.*_SourceFieldNum, Members);
	for (const TSharedRef<FVerseCodeModelFunction>& Function : Dst.*_Functions)
	{
		Unhold(Dst, Function.Get());
	}
	Functions.LoadMember(Dst.*_Functions, Members);
	for (const TSharedRef<FVerseCodeModelFunction>& Function : Dst.*_Functions)
	{
		Hold(Dst, Function.Get());
	}
	SourceFunctionNum.LoadMember(Dst.*_SourceFunctionNum, Members);
	WriteIntent.LoadMember(Dst.*_WriteIntent, Members);
}

bool FModuleBinding::Diff(const FVerseCodeModelVerseModule& A, const FVerseCodeModelVerseModule& B, const Ness::FBindContext& Ctx) const
{
	using namespace ModuleMembers;

	return VersePath.DiffMember(A.*_VersePath, B.*_VersePath, MemberIds[0], Ctx)
		|| Fields.DiffMember(A.*_Fields, B.*_Fields, MemberIds[1], Ctx)
		|| SourceFieldNum.DiffMember(A.*_SourceFieldNum, B.*_SourceFieldNum, MemberIds[2], Ctx)
		|| Functions.DiffMember(A.*_Functions, B.*_Functions, MemberIds[3], Ctx)
		|| SourceFunctionNum.DiffMember(A.*_SourceFunctionNum, B.*_SourceFunctionNum, MemberIds[4], Ctx)
		|| WriteIntent.DiffMember(A.*_WriteIntent, B.*_WriteIntent, MemberIds[5], Ctx);
}

void FBlockClauseRefBinding::Save(
	Ness::FMemberBuilder& Dst,
	const TSharedRef<FVerseCodeModelBlockClause>& Src,
	const TSharedRef<FVerseCodeModelBlockClause>* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace BlockClauseMembers;

	Dst.Add(MemberIds[0], FAccess::AddBlockClause(Src));
	Dst.Add(MemberIds[1], BodyText.SaveMember(Src.Get().*_BodyText, Ctx));
	Dst.Add(MemberIds[2], SourceIndex.SaveMember(Src.Get().*_SourceIndex, Ctx));
	Dst.AddStruct(MemberIds[3], BlockClauseId.BindId, Ness::SaveStruct(&Src.Get(), BlockClauseId.BindId, Ctx));
}

void FBlockClauseRefBinding::Load(TSharedRef<FVerseCodeModelBlockClause>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace BlockClauseMembers;

	Ness::FMemberLoader Members(Src);
	const int32 Id = Members.GrabLeaf().AsS32();
	FString LoadedBodyText;
	BodyText.LoadMember(LoadedBodyText, Members);
	int32 LoadedSourceIndex = INDEX_NONE;
	SourceIndex.LoadMember(LoadedSourceIndex, Members);
	const TSharedRef<FVerseCodeModelBlockClause> BlockClause = FAccess::FindBlockClause(Id, LoadedBodyText, LoadedSourceIndex);

	// Choice: set on every load, as FFieldRefBinding::Load does and for the same reason.
	BlockClause.Get().*_BodyText = MoveTemp(LoadedBodyText);
	BlockClause.Get().*_SourceIndex = LoadedSourceIndex;

	Ness::LoadStruct(&BlockClause.Get(), Members.GrabStruct());
	ConstructOrAssign(Dst, BlockClause, Method);
}

void FBlockClauseBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelBlockClause& Src,
	const FVerseCodeModelBlockClause* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace BlockClauseMembers;

	Dst.Add(MemberIds[0], WriteIntent.SaveMember(Src.*_WriteIntent, Ctx));
}

void FBlockClauseBinding::Load(FVerseCodeModelBlockClause& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace BlockClauseMembers;

	check(Method == Ness::ECustomLoadMethod::Assign);
	Ness::FMemberLoader Members(Src);
	WriteIntent.LoadMember(Dst.*_WriteIntent, Members);
}

bool FBlockClauseBinding::Diff(const FVerseCodeModelBlockClause& A, const FVerseCodeModelBlockClause& B, const Ness::FBindContext& Ctx) const
{
	using namespace BlockClauseMembers;

	return !(A.*_BodyText).Equals(B.*_BodyText, ESearchCase::CaseSensitive)
		|| A.*_SourceIndex != B.*_SourceIndex
		|| WriteIntent.DiffMember(A.*_WriteIntent, B.*_WriteIntent, MemberIds[0], Ctx);
}

void FFunctionRefBinding::Save(
	Ness::FMemberBuilder& Dst,
	const TSharedRef<FVerseCodeModelFunction>& Src,
	const TSharedRef<FVerseCodeModelFunction>* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace MemberMembers;

	Dst.Add(MemberIds[0], FAccess::AddFunction(Src));
	Dst.Add(MemberIds[1], Name.SaveMember(Src.Get().*_Name, Ctx));
	Dst.Add(MemberIds[2], VersePath.SaveMember(Src.Get().*_VersePath, Ctx));
	Dst.AddStruct(MemberIds[3], FunctionId.BindId, Ness::SaveStruct(&Src.Get(), FunctionId.BindId, Ctx));
}

void FFunctionRefBinding::Load(TSharedRef<FVerseCodeModelFunction>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace MemberMembers;

	Ness::FMemberLoader Members(Src);
	const int32 Id = Members.GrabLeaf().AsS32();
	FName LoadedName;
	Name.LoadMember(LoadedName, Members);
	UE::Core::FVersePath LoadedVersePath;
	VersePath.LoadMember(LoadedVersePath, Members);
	const TSharedRef<FVerseCodeModelFunction> Function = FAccess::FindFunction(Id, LoadedName, LoadedVersePath);

	// Choice: set on every load, as FFieldRefBinding::Load does and for the same reason.
	Function.Get().*_Name = LoadedName;
	Function.Get().*_VersePath = MoveTemp(LoadedVersePath);

	Ness::LoadStruct(&Function.Get(), Members.GrabStruct());
	ConstructOrAssign(Dst, Function, Method);
}

void FFunctionBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelFunction& Src,
	const FVerseCodeModelFunction* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace FunctionMembers;
	using namespace MemberMembers;

	Dst.Add(MemberIds[0], SourceName.SaveMember(Src.*_SourceName, Ctx));
	Dst.Add(MemberIds[1], WriteIntent.SaveMember(Src.*_WriteIntent, Ctx));
	Dst.Add(MemberIds[2], Origin.SaveMember(Src.*_Origin, Ctx));
	Dst.Add(MemberIds[3], Access.SaveMember(Src.*_Access, Ctx));
	Dst.Add(MemberIds[4], Attributes.SaveMember((Src.*_AttributeList).Attributes, Ctx));
	Dst.Add(MemberIds[5], DeclarationText.SaveMember(Src.*_DeclarationText, Ctx));
	Dst.Add(MemberIds[6], Parsed.SaveMember(Src.*_Parsed, Ctx));
	Dst.Add(MemberIds[7], Implementation.SaveMember(Src.*_Implementation, Ctx));
	Dst.Add(MemberIds[8], OverriddenVersePath.SaveMember(Src.*_OverriddenVersePath, Ctx));
	Dst.Add(MemberIds[9], Specifiers.SaveMember(Src.*_Specifiers, Ctx));
	Dst.Add(MemberIds[10], Signature.SaveMember(Src.*_Signature, Ctx));
	Dst.Add(MemberIds[11], SourceAttributes.SaveMember((Src.*_AttributeList).SourceAttributes, Ctx));
	Dst.Add(MemberIds[12], SourceSpecifiers.SaveMember(Src.*_SourceSpecifiers, Ctx));
}

void FFunctionBinding::Load(FVerseCodeModelFunction& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace FunctionMembers;
	using namespace MemberMembers;

	check(Method == Ness::ECustomLoadMethod::Assign);
	Ness::FMemberLoader Members(Src);
	SourceName.LoadMember(Dst.*_SourceName, Members);
	WriteIntent.LoadMember(Dst.*_WriteIntent, Members);
	Origin.LoadMember(Dst.*_Origin, Members);
	Access.LoadMember(Dst.*_Access, Members);
	UnholdAttributeArguments(Dst, (Dst.*_AttributeList).Attributes);
	Attributes.LoadMember((Dst.*_AttributeList).Attributes, Members);
	HoldAttributeArguments(Dst, (Dst.*_AttributeList).Attributes);
	DeclarationText.LoadMember(Dst.*_DeclarationText, Members);
	Parsed.LoadMember(Dst.*_Parsed, Members);
	Implementation.LoadMember(Dst.*_Implementation, Members);
	OverriddenVersePath.LoadMember(Dst.*_OverriddenVersePath, Members);
	Specifiers.LoadMember(Dst.*_Specifiers, Members);
	Signature.LoadMember(Dst.*_Signature, Members);
	SourceAttributes.LoadMember((Dst.*_AttributeList).SourceAttributes, Members);
	SourceSpecifiers.LoadMember(Dst.*_SourceSpecifiers, Members);
}

bool FFunctionBinding::Diff(const FVerseCodeModelFunction& A, const FVerseCodeModelFunction& B, const Ness::FBindContext& Ctx) const
{
	using namespace FunctionMembers;
	using namespace MemberMembers;

	return !(A.*_Name).IsEqual(B.*_Name, ENameCase::CaseSensitive)
		|| A.*_VersePath != B.*_VersePath
		|| SourceName.DiffMember(A.*_SourceName, B.*_SourceName, MemberIds[0], Ctx)
		|| WriteIntent.DiffMember(A.*_WriteIntent, B.*_WriteIntent, MemberIds[1], Ctx)
		|| Origin.DiffMember(A.*_Origin, B.*_Origin, MemberIds[2], Ctx)
		|| Access.DiffMember(A.*_Access, B.*_Access, MemberIds[3], Ctx)
		|| Attributes.DiffMember((A.*_AttributeList).Attributes, (B.*_AttributeList).Attributes, MemberIds[4], Ctx)
		|| DeclarationText.DiffMember(A.*_DeclarationText, B.*_DeclarationText, MemberIds[5], Ctx)
		|| Parsed.DiffMember(A.*_Parsed, B.*_Parsed, MemberIds[6], Ctx)
		|| Implementation.DiffMember(A.*_Implementation, B.*_Implementation, MemberIds[7], Ctx)
		|| OverriddenVersePath.DiffMember(A.*_OverriddenVersePath, B.*_OverriddenVersePath, MemberIds[8], Ctx)
		|| Specifiers.DiffMember(A.*_Specifiers, B.*_Specifiers, MemberIds[9], Ctx)
		|| Signature.DiffMember(A.*_Signature, B.*_Signature, MemberIds[10], Ctx)
		|| SourceAttributes.DiffMember((A.*_AttributeList).SourceAttributes, (B.*_AttributeList).SourceAttributes, MemberIds[11], Ctx)
		|| SourceSpecifiers.DiffMember(A.*_SourceSpecifiers, B.*_SourceSpecifiers, MemberIds[12], Ctx);
}

void FFieldRefBinding::Save(
	Ness::FMemberBuilder& Dst,
	const TSharedRef<FVerseCodeModelField>& Src,
	const TSharedRef<FVerseCodeModelField>* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace FieldMembers;
	using namespace MemberMembers;

	Dst.Add(MemberIds[0], FAccess::AddField(Src));
	Dst.Add(MemberIds[1], Name.SaveMember(Src.Get().*_Name, Ctx));
	Dst.Add(MemberIds[2], VersePath.SaveMember(Src.Get().*_VersePath, Ctx));
	Dst.Add(MemberIds[3], Value.SaveMember(Src.Get().*_Value, Ctx));
	Dst.AddStruct(MemberIds[4], FieldId.BindId, Ness::SaveStruct(&Src.Get(), FieldId.BindId, Ctx));
}

void FFieldRefBinding::Load(TSharedRef<FVerseCodeModelField>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace FieldMembers;
	using namespace MemberMembers;

	Ness::FMemberLoader Members(Src);
	const int32 Id = Members.GrabLeaf().AsS32();
	FName LoadedName;
	Name.LoadMember(LoadedName, Members);
	UE::Core::FVersePath LoadedVersePath;
	VersePath.LoadMember(LoadedVersePath, Members);
	const TSharedRef<FVerseCodeModelValue> LoadedValue = FValueRefBinding::LoadValue(Members.GrabStruct());
	const TSharedRef<FVerseCodeModelField> Field = FAccess::FindField(Id, LoadedName, LoadedVersePath, LoadedValue);

	// Choice: set on every load. A field the saved class kept may have been renamed or given another value since; one
	// made by this load already holds the three.
	Field.Get().*_Name = LoadedName;
	Field.Get().*_VersePath = MoveTemp(LoadedVersePath);
	Unhold(Field.Get(), (Field.Get().*_Value).Get());
	Field.Get().*_Value = LoadedValue;
	Hold(Field.Get(), LoadedValue.Get());

	Ness::LoadStruct(&Field.Get(), Members.GrabStruct());
	ConstructOrAssign(Dst, Field, Method);
}

void FFieldBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelField& Src,
	const FVerseCodeModelField* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace FieldMembers;
	using namespace MemberMembers;

	Dst.Add(MemberIds[0], SourceName.SaveMember(Src.*_SourceName, Ctx));
	Dst.Add(MemberIds[1], WriteIntent.SaveMember(Src.*_WriteIntent, Ctx));
	Dst.Add(MemberIds[2], Origin.SaveMember(Src.*_Origin, Ctx));
	Dst.Add(MemberIds[3], Storage.SaveMember(Src.*_Storage, Ctx));
	Dst.Add(MemberIds[4], SourceStorage.SaveMember(Src.*_SourceStorage, Ctx));
	Dst.Add(MemberIds[5], Initializer.SaveMember(Src.*_Initializer, Ctx));
	Dst.Add(MemberIds[6], Attributes.SaveMember((Src.*_AttributeList).Attributes, Ctx));
	Dst.Add(MemberIds[7], bHasAccessors.SaveMember(Src.*_bHasAccessors, Ctx));
	Dst.Add(MemberIds[8], Access.SaveMember(Src.*_Access, Ctx));
	Dst.Add(MemberIds[9], OverriddenVersePath.SaveMember(Src.*_OverriddenVersePath, Ctx));
	Dst.Add(MemberIds[10], OverriddenValue.SaveMember(Src.*_OverriddenValue, Ctx));
	Dst.Add(MemberIds[11], SourceAttributes.SaveMember((Src.*_AttributeList).SourceAttributes, Ctx));
	Dst.Add(MemberIds[12], VarAccess.SaveMember(Src.*_VarAccess, Ctx));
	Dst.Add(MemberIds[13], Specifiers.SaveMember(Src.*_Specifiers, Ctx));
	Dst.Add(MemberIds[14], SourceSpecifiers.SaveMember(Src.*_SourceSpecifiers, Ctx));
	Dst.Add(MemberIds[15], SourceInitializer.SaveMember(Src.*_SourceInitializer, Ctx));
}

void FFieldBinding::Load(FVerseCodeModelField& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace FieldMembers;
	using namespace MemberMembers;

	check(Method == Ness::ECustomLoadMethod::Assign);
	Ness::FMemberLoader Members(Src);
	SourceName.LoadMember(Dst.*_SourceName, Members);
	WriteIntent.LoadMember(Dst.*_WriteIntent, Members);
	Origin.LoadMember(Dst.*_Origin, Members);
	Storage.LoadMember(Dst.*_Storage, Members);
	SourceStorage.LoadMember(Dst.*_SourceStorage, Members);
	Initializer.LoadMember(Dst.*_Initializer, Members);
	UnholdAttributeArguments(Dst, (Dst.*_AttributeList).Attributes);
	Attributes.LoadMember((Dst.*_AttributeList).Attributes, Members);
	HoldAttributeArguments(Dst, (Dst.*_AttributeList).Attributes);
	bHasAccessors.LoadMember(Dst.*_bHasAccessors, Members);
	Access.LoadMember(Dst.*_Access, Members);
	OverriddenVersePath.LoadMember(Dst.*_OverriddenVersePath, Members);
	OverriddenValue.LoadMember(Dst.*_OverriddenValue, Members);
	SourceAttributes.LoadMember((Dst.*_AttributeList).SourceAttributes, Members);
	VarAccess.LoadMember(Dst.*_VarAccess, Members);
	Specifiers.LoadMember(Dst.*_Specifiers, Members);
	SourceSpecifiers.LoadMember(Dst.*_SourceSpecifiers, Members);
	SourceInitializer.LoadMember(Dst.*_SourceInitializer, Members);
}

bool FFieldBinding::Diff(const FVerseCodeModelField& A, const FVerseCodeModelField& B, const Ness::FBindContext& Ctx) const
{
	using namespace FieldMembers;
	using namespace MemberMembers;

	return !(A.*_Name).IsEqual(B.*_Name, ENameCase::CaseSensitive)
		|| A.*_VersePath != B.*_VersePath
		|| &(A.*_Value).Get() != &(B.*_Value).Get()
		|| SourceName.DiffMember(A.*_SourceName, B.*_SourceName, MemberIds[0], Ctx)
		|| WriteIntent.DiffMember(A.*_WriteIntent, B.*_WriteIntent, MemberIds[1], Ctx)
		|| Origin.DiffMember(A.*_Origin, B.*_Origin, MemberIds[2], Ctx)
		|| Storage.DiffMember(A.*_Storage, B.*_Storage, MemberIds[3], Ctx)
		|| SourceStorage.DiffMember(A.*_SourceStorage, B.*_SourceStorage, MemberIds[4], Ctx)
		|| Initializer.DiffMember(A.*_Initializer, B.*_Initializer, MemberIds[5], Ctx)
		|| Attributes.DiffMember((A.*_AttributeList).Attributes, (B.*_AttributeList).Attributes, MemberIds[6], Ctx)
		|| bHasAccessors.DiffMember(A.*_bHasAccessors, B.*_bHasAccessors, MemberIds[7], Ctx)
		|| Access.DiffMember(A.*_Access, B.*_Access, MemberIds[8], Ctx)
		|| OverriddenVersePath.DiffMember(A.*_OverriddenVersePath, B.*_OverriddenVersePath, MemberIds[9], Ctx)
		|| OverriddenValue.DiffMember(A.*_OverriddenValue, B.*_OverriddenValue, MemberIds[10], Ctx)
		|| SourceAttributes.DiffMember((A.*_AttributeList).SourceAttributes, (B.*_AttributeList).SourceAttributes, MemberIds[11], Ctx)
		|| VarAccess.DiffMember(A.*_VarAccess, B.*_VarAccess, MemberIds[12], Ctx)
		|| Specifiers.DiffMember(A.*_Specifiers, B.*_Specifiers, MemberIds[13], Ctx)
		|| SourceSpecifiers.DiffMember(A.*_SourceSpecifiers, B.*_SourceSpecifiers, MemberIds[14], Ctx)
		|| SourceInitializer.DiffMember(A.*_SourceInitializer, B.*_SourceInitializer, MemberIds[15], Ctx);
}

void FTypeBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelType& Src,
	const FVerseCodeModelType* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace TypeMembers;

	Dst.Add(MemberIds[0], Formers.SaveMember(Src.*_Formers, Ctx));
	Dst.Add(MemberIds[1], Kind.SaveMember(Src.*_Kind, Ctx));
	Dst.Add(MemberIds[2], VersePath.SaveMember(Src.*_VersePath, Ctx));
	Dst.Add(MemberIds[3], Text.SaveMember(Src.*_Text, Ctx));
	Dst.Add(MemberIds[4], Operands.SaveMember(Src.*_Operands, Ctx));
	Dst.Add(MemberIds[5], SubtypeConstraint.SaveMember(Src.*_SubtypeConstraint, Ctx));
}

void FTypeBinding::Load(FVerseCodeModelType& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace TypeMembers;

	check(Method == Ness::ECustomLoadMethod::Assign);
	Ness::FMemberLoader Members(Src);
	Formers.LoadMember(Dst.*_Formers, Members);
	Kind.LoadMember(Dst.*_Kind, Members);
	VersePath.LoadMember(Dst.*_VersePath, Members);
	Text.LoadMember(Dst.*_Text, Members);
	Operands.LoadMember(Dst.*_Operands, Members);
	SubtypeConstraint.LoadMember(Dst.*_SubtypeConstraint, Members);
}

bool FTypeBinding::Diff(const FVerseCodeModelType& A, const FVerseCodeModelType& B, const Ness::FBindContext& Ctx) const
{
	using namespace TypeMembers;

	return Formers.DiffMember(A.*_Formers, B.*_Formers, MemberIds[0], Ctx)
		|| Kind.DiffMember(A.*_Kind, B.*_Kind, MemberIds[1], Ctx)
		|| VersePath.DiffMember(A.*_VersePath, B.*_VersePath, MemberIds[2], Ctx)
		|| Text.DiffMember(A.*_Text, B.*_Text, MemberIds[3], Ctx)
		|| Operands.DiffMember(A.*_Operands, B.*_Operands, MemberIds[4], Ctx)
		|| SubtypeConstraint.DiffMember(A.*_SubtypeConstraint, B.*_SubtypeConstraint, MemberIds[5], Ctx);
}

void FValueBaseBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelValue& Src,
	const FVerseCodeModelValue* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace ValueBaseMembers;

	Dst.Add(MemberIds[0], Original.SaveMember(Src.*_Original, Ctx));
	Dst.Add(MemberIds[1], DeclaredType.SaveMember(Src.*_DeclaredType, Ctx));
}

void FValueBaseBinding::Load(FVerseCodeModelValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace ValueBaseMembers;

	check(Method == Ness::ECustomLoadMethod::Assign);
	Ness::FMemberLoader Members(Src);
	Original.LoadMember(Dst.*_Original, Members);
	DeclaredType.LoadMember(Dst.*_DeclaredType, Members);
}

bool FValueBaseBinding::Diff(const FVerseCodeModelValue& A, const FVerseCodeModelValue& B, const Ness::FBindContext& Ctx) const
{
	using namespace ValueBaseMembers;

	return Original.DiffMember(A.*_Original, B.*_Original, MemberIds[0], Ctx)
		|| DeclaredType.DiffMember(A.*_DeclaredType, B.*_DeclaredType, MemberIds[1], Ctx);
}

void FDefaultValueBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelDefaultValue& Src,
	const FVerseCodeModelDefaultValue* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace DefaultValueMembers;

	Dst.Add(MemberIds[0], Value.SaveMember(Src.*_Value, Ctx));
}

void FDefaultValueBinding::Load(FVerseCodeModelDefaultValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace DefaultValueMembers;

	Ness::FMemberLoader Members(Src);
	if (Method == Ness::ECustomLoadMethod::Construct)
	{
		::new ((void*)&Dst) FVerseCodeModelDefaultValue(LoadConstructed<TSharedRef<const FVerseCodeModelValue>>(Members));
		return;
	}

	Value.LoadMember(Dst.*_Value, Members);
}

bool FDefaultValueBinding::Diff(const FVerseCodeModelDefaultValue& A, const FVerseCodeModelDefaultValue& B, const Ness::FBindContext& Ctx) const
{
	using namespace DefaultValueMembers;

	return Value.DiffMember(A.*_Value, B.*_Value, MemberIds[0], Ctx);
}

template <typename LiteralValueClass>
using TLiteralValueMember = typename LiteralValueClass::FValueType LiteralValueClass::*;

template <typename LiteralValueClass>
static TLiteralValueMember<LiteralValueClass> GetLiteralValueMember();

template <> TLiteralValueMember<FVerseCodeModelLogicValue> GetLiteralValueMember<FVerseCodeModelLogicValue>() { return LogicValueMembers::_Value; }
template <> TLiteralValueMember<FVerseCodeModelIntValue> GetLiteralValueMember<FVerseCodeModelIntValue>() { return IntValueMembers::_Value; }
template <> TLiteralValueMember<FVerseCodeModelFloatValue> GetLiteralValueMember<FVerseCodeModelFloatValue>() { return FloatValueMembers::_Value; }
template <> TLiteralValueMember<FVerseCodeModelRationalValue> GetLiteralValueMember<FVerseCodeModelRationalValue>() { return RationalValueMembers::_Value; }
template <> TLiteralValueMember<FVerseCodeModelStringValue> GetLiteralValueMember<FVerseCodeModelStringValue>() { return StringValueMembers::_Value; }
template <> TLiteralValueMember<FVerseCodeModelChar8Value> GetLiteralValueMember<FVerseCodeModelChar8Value>() { return Char8ValueMembers::_Value; }
template <> TLiteralValueMember<FVerseCodeModelChar32Value> GetLiteralValueMember<FVerseCodeModelChar32Value>() { return Char32ValueMembers::_Value; }

template <typename LiteralValueClass>
void TLiteralValueBinding<LiteralValueClass>::Save(
	Ness::FMemberBuilder& Dst,
	const LiteralValueClass& Src,
	const LiteralValueClass* Default,
	const Ness::FSaveContext& Ctx) const
{
	Dst.Add(MemberIds[0], Value.SaveMember(Src.*GetLiteralValueMember<LiteralValueClass>(), Ctx));
}

template <typename LiteralValueClass>
void TLiteralValueBinding<LiteralValueClass>::Load(LiteralValueClass& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	Ness::FMemberLoader Members(Src);
	typename LiteralValueClass::FValueType LoadedValue{};
	Value.LoadMember(LoadedValue, Members);

	if (Method == Ness::ECustomLoadMethod::Construct)
	{
		FValueConstruction& Construction = GetValueConstruction();
		Construction.Made = FVerseCodeModelValue::Make<LiteralValueClass>(MoveTemp(LoadedValue), MoveTemp(Construction.DeclaredType));
		return;
	}

	Dst.*GetLiteralValueMember<LiteralValueClass>() = MoveTemp(LoadedValue);
}

template <typename LiteralValueClass>
bool TLiteralValueBinding<LiteralValueClass>::Diff(const LiteralValueClass& A, const LiteralValueClass& B, const Ness::FBindContext& Ctx) const
{
	return Value.DiffMember(A.*GetLiteralValueMember<LiteralValueClass>(), B.*GetLiteralValueMember<LiteralValueClass>(), MemberIds[0], Ctx);
}

template struct TLiteralValueBinding<FVerseCodeModelLogicValue>;
template struct TLiteralValueBinding<FVerseCodeModelIntValue>;
template struct TLiteralValueBinding<FVerseCodeModelFloatValue>;
template struct TLiteralValueBinding<FVerseCodeModelRationalValue>;
template struct TLiteralValueBinding<FVerseCodeModelStringValue>;
template struct TLiteralValueBinding<FVerseCodeModelChar8Value>;
template struct TLiteralValueBinding<FVerseCodeModelChar32Value>;

void FArchetypeValueBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelArchetypeValue& Src,
	const FVerseCodeModelArchetypeValue* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace ArchetypeValueMembers;

	Dst.Add(MemberIds[0], InstantiatedType.SaveMember(Src.*_InstantiatedType, Ctx));
	Dst.Add(MemberIds[1], bCanInstantiate.SaveMember(Src.*_bCanInstantiate, Ctx));
	Dst.Add(MemberIds[2], Children.SaveMember(Src.*_Children, Ctx));
}

void FArchetypeValueBinding::Load(FVerseCodeModelArchetypeValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace ArchetypeValueMembers;

	Ness::FMemberLoader Members(Src);
	FVerseCodeModelType LoadedInstantiatedType;
	InstantiatedType.LoadMember(LoadedInstantiatedType, Members);
	bool bLoadedCanInstantiate = false;
	bCanInstantiate.LoadMember(bLoadedCanInstantiate, Members);
	TArray<FVerseCodeModelArchetypeValue::FChild> LoadedChildren;
	Children.LoadMember(LoadedChildren, Members);

	if (Method == Ness::ECustomLoadMethod::Construct)
	{
		FValueConstruction& Construction = GetValueConstruction();
		Construction.Made = UE::VerseCodeModel::LoadedNodes::MakeArchetypeValue(
			MoveTemp(LoadedInstantiatedType), MoveTemp(LoadedChildren), bLoadedCanInstantiate, MoveTemp(Construction.DeclaredType));
		return;
	}

	Dst.*_InstantiatedType = MoveTemp(LoadedInstantiatedType);
	Dst.*_bCanInstantiate = bLoadedCanInstantiate;
	UnholdAll(Dst, Dst.*_Children);
	Dst.*_Children = MoveTemp(LoadedChildren);
	HoldAll(Dst, Dst.*_Children);
}

bool FArchetypeValueBinding::Diff(const FVerseCodeModelArchetypeValue& A, const FVerseCodeModelArchetypeValue& B, const Ness::FBindContext& Ctx) const
{
	using namespace ArchetypeValueMembers;

	return InstantiatedType.DiffMember(A.*_InstantiatedType, B.*_InstantiatedType, MemberIds[0], Ctx)
		|| bCanInstantiate.DiffMember(A.*_bCanInstantiate, B.*_bCanInstantiate, MemberIds[1], Ctx)
		|| Children.DiffMember(A.*_Children, B.*_Children, MemberIds[2], Ctx);
}

void FArrayValueBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelArrayValue& Src,
	const FVerseCodeModelArrayValue* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace ArrayValueMembers;

	Dst.Add(MemberIds[0], Elements.SaveMember(Src.*_Elements, Ctx));
	Dst.Add(MemberIds[1], DefaultElement.SaveMember(Src.*_DefaultElement, Ctx));
	Dst.Add(MemberIds[2], SourceElementNum.SaveMember(Src.*_SourceElementNum, Ctx));
}

void FArrayValueBinding::Load(FVerseCodeModelArrayValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace ArrayValueMembers;

	Ness::FMemberLoader Members(Src);
	TArray<FVerseCodeModelArrayValue::FElement> LoadedElements;
	Elements.LoadMember(LoadedElements, Members);
	FVerseCodeModelDefaultValue LoadedDefaultElement = LoadConstructed<FVerseCodeModelDefaultValue>(Members);
	int32 LoadedSourceElementNum = 0;
	SourceElementNum.LoadMember(LoadedSourceElementNum, Members);

	if (Method == Ness::ECustomLoadMethod::Construct)
	{
		FValueConstruction& Construction = GetValueConstruction();
		Construction.Made = UE::VerseCodeModel::LoadedNodes::MakeArrayValue(
			MoveTemp(LoadedElements), MoveTemp(LoadedDefaultElement), LoadedSourceElementNum, MoveTemp(Construction.DeclaredType));
		return;
	}

	UnholdAll(Dst, Dst.*_Elements);
	Dst.*_Elements = MoveTemp(LoadedElements);
	HoldAll(Dst, Dst.*_Elements);
	Dst.*_DefaultElement = MoveTemp(LoadedDefaultElement);
	Dst.*_SourceElementNum = LoadedSourceElementNum;
}

bool FArrayValueBinding::Diff(const FVerseCodeModelArrayValue& A, const FVerseCodeModelArrayValue& B, const Ness::FBindContext& Ctx) const
{
	using namespace ArrayValueMembers;

	return Elements.DiffMember(A.*_Elements, B.*_Elements, MemberIds[0], Ctx)
		|| DefaultElement.DiffMember(A.*_DefaultElement, B.*_DefaultElement, MemberIds[1], Ctx)
		|| SourceElementNum.DiffMember(A.*_SourceElementNum, B.*_SourceElementNum, MemberIds[2], Ctx);
}

void FOptionValueBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelOptionValue& Src,
	const FVerseCodeModelOptionValue* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace OptionValueMembers;

	Dst.Add(MemberIds[0], Held.SaveMember(Src.*_Held, Ctx));
	Dst.Add(MemberIds[1], DefaultValue.SaveMember(Src.*_DefaultValue, Ctx));
	Dst.Add(MemberIds[2], bHeldSinceConstruction.SaveMember(Src.*_bHeldSinceConstruction, Ctx));
}

void FOptionValueBinding::Load(FVerseCodeModelOptionValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace OptionValueMembers;

	Ness::FMemberLoader Members(Src);
	TSharedPtr<FVerseCodeModelValue> LoadedHeld;
	Held.LoadMember(LoadedHeld, Members);
	FVerseCodeModelDefaultValue LoadedDefaultValue = LoadConstructed<FVerseCodeModelDefaultValue>(Members);
	bool bLoadedHeldSinceConstruction = false;
	bHeldSinceConstruction.LoadMember(bLoadedHeldSinceConstruction, Members);

	if (Method == Ness::ECustomLoadMethod::Construct)
	{
		FValueConstruction& Construction = GetValueConstruction();
		Construction.Made = UE::VerseCodeModel::LoadedNodes::MakeOptionValue(
			MoveTemp(LoadedHeld), MoveTemp(LoadedDefaultValue), bLoadedHeldSinceConstruction, MoveTemp(Construction.DeclaredType));
		return;
	}

	if (const TSharedPtr<FVerseCodeModelValue>& Previous = Dst.*_Held)
	{
		Unhold(Dst, *Previous);
	}
	Dst.*_Held = MoveTemp(LoadedHeld);
	if (const TSharedPtr<FVerseCodeModelValue>& Loaded = Dst.*_Held)
	{
		Hold(Dst, *Loaded);
	}
	Dst.*_DefaultValue = MoveTemp(LoadedDefaultValue);
	Dst.*_bHeldSinceConstruction = bLoadedHeldSinceConstruction;
}

bool FOptionValueBinding::Diff(const FVerseCodeModelOptionValue& A, const FVerseCodeModelOptionValue& B, const Ness::FBindContext& Ctx) const
{
	using namespace OptionValueMembers;

	return Held.DiffMember(A.*_Held, B.*_Held, MemberIds[0], Ctx)
		|| DefaultValue.DiffMember(A.*_DefaultValue, B.*_DefaultValue, MemberIds[1], Ctx)
		|| bHeldSinceConstruction.DiffMember(A.*_bHeldSinceConstruction, B.*_bHeldSinceConstruction, MemberIds[2], Ctx);
}

void FMapValueBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelMapValue& Src,
	const FVerseCodeModelMapValue* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace MapValueMembers;

	Dst.Add(MemberIds[0], Entries.SaveMember(Src.*_Entries, Ctx));
	Dst.Add(MemberIds[1], DefaultEntry.SaveMember(Src.*_DefaultEntry, Ctx));
	Dst.Add(MemberIds[2], SourceEntryNum.SaveMember(Src.*_SourceEntryNum, Ctx));
}

void FMapValueBinding::Load(FVerseCodeModelMapValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace MapValueMembers;

	Ness::FMemberLoader Members(Src);
	TArray<FVerseCodeModelMapValue::FEntry> LoadedEntries;
	Entries.LoadMember(LoadedEntries, Members);
	FVerseCodeModelDefaultValue LoadedDefaultEntry = LoadConstructed<FVerseCodeModelDefaultValue>(Members);
	int32 LoadedSourceEntryNum = 0;
	SourceEntryNum.LoadMember(LoadedSourceEntryNum, Members);

	if (Method == Ness::ECustomLoadMethod::Construct)
	{
		FValueConstruction& Construction = GetValueConstruction();
		Construction.Made = UE::VerseCodeModel::LoadedNodes::MakeMapValue(
			MoveTemp(LoadedEntries), MoveTemp(LoadedDefaultEntry), LoadedSourceEntryNum, MoveTemp(Construction.DeclaredType));
		return;
	}

	for (const FVerseCodeModelMapValue::FEntry& Entry : Dst.*_Entries)
	{
		Unhold(Dst, *Entry.Pair);
	}
	Dst.*_Entries = MoveTemp(LoadedEntries);
	for (const FVerseCodeModelMapValue::FEntry& Entry : Dst.*_Entries)
	{
		Hold(Dst, *Entry.Pair);
	}
	Dst.*_DefaultEntry = MoveTemp(LoadedDefaultEntry);
	Dst.*_SourceEntryNum = LoadedSourceEntryNum;
}

bool FMapValueBinding::Diff(const FVerseCodeModelMapValue& A, const FVerseCodeModelMapValue& B, const Ness::FBindContext& Ctx) const
{
	using namespace MapValueMembers;

	return Entries.DiffMember(A.*_Entries, B.*_Entries, MemberIds[0], Ctx)
		|| DefaultEntry.DiffMember(A.*_DefaultEntry, B.*_DefaultEntry, MemberIds[1], Ctx)
		|| SourceEntryNum.DiffMember(A.*_SourceEntryNum, B.*_SourceEntryNum, MemberIds[2], Ctx);
}

void FTupleValueBinding::Save(	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelTupleValue& Src,
	const FVerseCodeModelTupleValue* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace TupleValueMembers;

	Dst.Add(MemberIds[0], Elements.SaveMember(Src.*_Elements, Ctx));
}

void FTupleValueBinding::Load(FVerseCodeModelTupleValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace TupleValueMembers;

	Ness::FMemberLoader Members(Src);
	TArray<TSharedRef<FVerseCodeModelValue>> LoadedElements;
	Elements.LoadMember(LoadedElements, Members);

	if (Method == Ness::ECustomLoadMethod::Construct)
	{
		FValueConstruction& Construction = GetValueConstruction();
		Construction.Made = FVerseCodeModelValue::Make<FVerseCodeModelTupleValue>(MoveTemp(LoadedElements), MoveTemp(Construction.DeclaredType));
		return;
	}

	for (const TSharedRef<FVerseCodeModelValue>& Element : Dst.*_Elements)
	{
		Unhold(Dst, *Element);
	}
	Dst.*_Elements = MoveTemp(LoadedElements);
	for (const TSharedRef<FVerseCodeModelValue>& Element : Dst.*_Elements)
	{
		Hold(Dst, *Element);
	}
}

bool FTupleValueBinding::Diff(const FVerseCodeModelTupleValue& A, const FVerseCodeModelTupleValue& B, const Ness::FBindContext& Ctx) const
{
	using namespace TupleValueMembers;

	return Elements.DiffMember(A.*_Elements, B.*_Elements, MemberIds[0], Ctx);
}

void FAssetValueBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelAssetValue& Src,
	const FVerseCodeModelAssetValue* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace AssetValueMembers;

	Dst.Add(MemberIds[0], TypeVersePath.SaveMember(Src.*_TypeVersePath, Ctx));
	Dst.Add(MemberIds[1], ObjectPath.SaveMember(Src.*_ObjectPath, Ctx));
}

void FAssetValueBinding::Load(FVerseCodeModelAssetValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace AssetValueMembers;

	Ness::FMemberLoader Members(Src);
	UE::Core::FVersePath LoadedTypeVersePath;
	TypeVersePath.LoadMember(LoadedTypeVersePath, Members);
	FString LoadedObjectPath;
	ObjectPath.LoadMember(LoadedObjectPath, Members);

	if (Method == Ness::ECustomLoadMethod::Construct)
	{
		FValueConstruction& Construction = GetValueConstruction();
		Construction.Made = FVerseCodeModelValue::Make<FVerseCodeModelAssetValue>(MoveTemp(LoadedTypeVersePath), MoveTemp(LoadedObjectPath), MoveTemp(Construction.DeclaredType));
		return;
	}

	Dst.*_TypeVersePath = MoveTemp(LoadedTypeVersePath);
	Dst.*_ObjectPath = MoveTemp(LoadedObjectPath);
}

bool FAssetValueBinding::Diff(const FVerseCodeModelAssetValue& A, const FVerseCodeModelAssetValue& B, const Ness::FBindContext& Ctx) const
{
	using namespace AssetValueMembers;

	return TypeVersePath.DiffMember(A.*_TypeVersePath, B.*_TypeVersePath, MemberIds[0], Ctx)
		|| ObjectPath.DiffMember(A.*_ObjectPath, B.*_ObjectPath, MemberIds[1], Ctx);
}

void FReferenceValueBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelReferenceValue& Src,
	const FVerseCodeModelReferenceValue* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace ReferenceValueMembers;

	Dst.Add(MemberIds[0], ReferencedVersePath.SaveMember(Src.*_ReferencedVersePath, Ctx));
}

void FReferenceValueBinding::Load(FVerseCodeModelReferenceValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace ReferenceValueMembers;

	Ness::FMemberLoader Members(Src);
	UE::Core::FVersePath LoadedReferencedVersePath;
	ReferencedVersePath.LoadMember(LoadedReferencedVersePath, Members);

	if (Method == Ness::ECustomLoadMethod::Construct)
	{
		FValueConstruction& Construction = GetValueConstruction();
		Construction.Made = FVerseCodeModelValue::Make<FVerseCodeModelReferenceValue>(MoveTemp(LoadedReferencedVersePath), MoveTemp(Construction.DeclaredType));
		return;
	}

	Dst.*_ReferencedVersePath = MoveTemp(LoadedReferencedVersePath);
}

bool FReferenceValueBinding::Diff(const FVerseCodeModelReferenceValue& A, const FVerseCodeModelReferenceValue& B, const Ness::FBindContext& Ctx) const
{
	using namespace ReferenceValueMembers;

	return ReferencedVersePath.DiffMember(A.*_ReferencedVersePath, B.*_ReferencedVersePath, MemberIds[0], Ctx);
}

void FExpressionValueBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelExpressionValue& Src,
	const FVerseCodeModelExpressionValue* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace ExpressionValueMembers;

	const FVerseCodeModelExpr& Expression = (Src.*_Expression).Get();
	Dst.Add(MemberIds[0], Text.SaveMember(Expression.ToVerseText(), Ctx));
	Dst.Add(MemberIds[1], bModified.SaveMember(Expression.IsModified(), Ctx));
}

void FExpressionValueBinding::Load(FVerseCodeModelExpressionValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace ExpressionValueMembers;

	Ness::FMemberLoader Members(Src);
	FString LoadedText;
	bool bLoadedModified = false;
	Text.LoadMember(LoadedText, Members);
	bModified.LoadMember(bLoadedModified, Members);

	if (Method == Ness::ECustomLoadMethod::Construct)
	{
		TSharedPtr<FVerseCodeModelExpr> Made = FVerseCodeModelExpr::ParseExprText(LoadedText);
		if (ensureMsgf(Made.IsValid(), TEXT("A saved initializer no longer parses: %s"), *LoadedText))
		{
			// An edited tree keeps an original of itself, which is all that tells it from one the source spells.
			if (bLoadedModified)
			{
				(*Made).*ExprMembers::_Original = Made->Clone();
			}
		}
		else
		{
			// Choice: an initializer that no longer parses reads as `0`, which is what the load left in its place
			// before a value was made of what was saved.
			Made = FVerseCodeModelExpr::ParseExprText(TEXT("0"));
			checkf(Made.IsValid(), TEXT("`0` no longer parses as an expression."));
		}
		FValueConstruction& Construction = GetValueConstruction();
		Construction.Made = FVerseCodeModelValue::Make<FVerseCodeModelExpressionValue>(Made.ToSharedRef(), MoveTemp(Construction.DeclaredType));
		return;
	}

	// The tree held already spells the state loaded, its referents included, as after an undo of an edit elsewhere.
	TSharedRef<FVerseCodeModelExpr>& Held = Dst.*_Expression;
	if (Held->ToVerseText().Equals(LoadedText, ESearchCase::CaseSensitive) && Held->IsModified() == bLoadedModified)
	{
		return;
	}

	const TSharedPtr<FVerseCodeModelExpr> Read = FVerseCodeModelExpr::ParseExprText(LoadedText);
	if (!ensureMsgf(Read.IsValid(), TEXT("A saved initializer no longer parses: %s"), *LoadedText))
	{
		return;
	}

	// An edited tree keeps an original of itself, which is all that tells it from one the source spells.
	if (bLoadedModified)
	{
		(*Read).*ExprMembers::_Original = Read->Clone();
	}

	Unhold(Dst, *Held);
	Held = Read.ToSharedRef();
	Hold(Dst, *Held);
}

bool FExpressionValueBinding::Diff(const FVerseCodeModelExpressionValue& A, const FVerseCodeModelExpressionValue& B, const Ness::FBindContext& Ctx) const
{
	using namespace ExpressionValueMembers;

	const FVerseCodeModelExpr& ExpressionA = (A.*_Expression).Get();
	const FVerseCodeModelExpr& ExpressionB = (B.*_Expression).Get();
	return Text.DiffMember(ExpressionA.ToVerseText(), ExpressionB.ToVerseText(), MemberIds[0], Ctx)
		|| bModified.DiffMember(ExpressionA.IsModified(), ExpressionB.IsModified(), MemberIds[1], Ctx);
}

void FUnsupportedValueBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelUnsupportedValue& Src,
	const FVerseCodeModelUnsupportedValue* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace UnsupportedValueMembers;

	Dst.Add(MemberIds[0], AstNodeName.SaveMember(Src.*_AstNodeName, Ctx));
}

void FUnsupportedValueBinding::Load(FVerseCodeModelUnsupportedValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace UnsupportedValueMembers;

	Ness::FMemberLoader Members(Src);
	FString LoadedAstNodeName;
	AstNodeName.LoadMember(LoadedAstNodeName, Members);

	if (Method == Ness::ECustomLoadMethod::Construct)
	{
		FValueConstruction& Construction = GetValueConstruction();
		Construction.Made = FVerseCodeModelValue::Make<FVerseCodeModelUnsupportedValue>(MoveTemp(LoadedAstNodeName), MoveTemp(Construction.DeclaredType));
		return;
	}

	Dst.*_AstNodeName = MoveTemp(LoadedAstNodeName);
}

bool FUnsupportedValueBinding::Diff(const FVerseCodeModelUnsupportedValue& A, const FVerseCodeModelUnsupportedValue& B, const Ness::FBindContext& Ctx) const
{
	using namespace UnsupportedValueMembers;

	return AstNodeName.DiffMember(A.*_AstNodeName, B.*_AstNodeName, MemberIds[0], Ctx);
}

void FUnknownDefaultValueBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelUnknownDefaultValue& Src,
	const FVerseCodeModelUnknownDefaultValue* Default,
	const Ness::FSaveContext& Ctx) const
{
	using namespace UnknownDefaultValueMembers;

	Dst.Add(MemberIds[0], TypeDefault.SaveMember(Src.*_TypeDefault, Ctx));
}

void FUnknownDefaultValueBinding::Load(FVerseCodeModelUnknownDefaultValue& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	using namespace UnknownDefaultValueMembers;

	Ness::FMemberLoader Members(Src);
	FVerseCodeModelDefaultValue LoadedTypeDefault = LoadConstructed<FVerseCodeModelDefaultValue>(Members);

	if (Method == Ness::ECustomLoadMethod::Construct)
	{
		FValueConstruction& Construction = GetValueConstruction();
		Construction.Made = FVerseCodeModelValue::Make<FVerseCodeModelUnknownDefaultValue>(MoveTemp(LoadedTypeDefault), MoveTemp(Construction.DeclaredType));
		return;
	}

	Dst.*_TypeDefault = MoveTemp(LoadedTypeDefault);
}

bool FUnknownDefaultValueBinding::Diff(const FVerseCodeModelUnknownDefaultValue& A, const FVerseCodeModelUnknownDefaultValue& B, const Ness::FBindContext& Ctx) const
{
	using namespace UnknownDefaultValueMembers;

	return TypeDefault.DiffMember(A.*_TypeDefault, B.*_TypeDefault, MemberIds[0], Ctx);
}

} // namespace UE::VerseCodeModel::Serialization::Private
