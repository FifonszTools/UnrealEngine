// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessUObjectMetaBindingsInternal.h"
#include "NessCastUE.h"
#include "NessInternalPrivateMemberPtr.h"
#include "NessPropertyBindingFactories.h"
#include "NessThreadCheck.h"
#include "NessUObjectGlobals.h"
#include "Misc/DefinePrivateMemberPtr.h"
#include "StructUtils/UserDefinedStruct.h"
#include "UObject/Class.h"
#include "UObject/EnumProperty.h"
#include "UObject/FieldPathProperty.h"
#include "UObject/ObjectPtr.h"
#include "UObject/PropertyOptional.h"
#include "UObject/UnrealType.h"

#if WITH_EDITOR
#include "Blueprint/BlueprintSupport.h"
#include "StructUtils/UserDefinedStructEditorUtils.h"
#endif

// Temp hacks. Long-term either add FProperty getters for ctor/dtor/hash function pointers 
// and delegate APIs for non-intrusive serialization or integrate Ness::UE into Core/CoreUObject

UE_DEFINE_PRIVATE_MEMBER_PTR(TObjectPtr<UStruct>, GSuperStruct, UStruct, SuperStruct);

PRAGMA_DISABLE_DEPRECATION_WARNINGS
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(UClass_Private)
NESS_DEFINE_PRIVATE_MEMBER_PTR(UClass, ClassDefaultObjectPrivate, TObjectPtr<UObject>);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

#if WITH_METADATA
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(FField_Private)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FField,	MetaDataMap,					(TMap<FName, FString>*));
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()
#endif

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(FProperty_Private)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FProperty, ElementSize,					int32);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FProperty, BlueprintReplicationCondition,	TEnumAsByte<ELifetimeCondition>);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FProperty, Offset_Internal,				int32);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(FBoolProperty_Private)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FBoolProperty, FieldSize,	uint8);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FBoolProperty, ByteOffset,	uint8);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FBoolProperty, ByteMask,	uint8);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FBoolProperty, FieldMask,	uint8);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(FEnumProperty_Private)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FEnumProperty, UnderlyingProp, FNumericProperty*);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FEnumProperty, Enum, TObjectPtr<UEnum>);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(FVerseFunctionProperty_Private)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseFunctionProperty, SignatureFunction, TObjectPtr<UFunction>);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(FVerseClassProperty_Private)
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseClassProperty, bRequiresConcrete, bool);
NESS_DEFINE_PRIVATE_MEMBER_PTR(FVerseClassProperty, bRequiresCastable, bool);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(UUserDefinedStruct_Private)
NESS_DEFINE_PRIVATE_MEMBER_PTR(UUserDefinedStruct, DefaultStructInstance, FUserStructOnScopeIgnoreDefaults);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

PRAGMA_ENABLE_DEPRECATION_WARNINGS

namespace UE::Private::Serialization
{
COREUOBJECT_API void HashObject(UObjectBase* Object);
COREUOBJECT_API void UnhashObject(UObjectBase* Object);
} // namespace UE::Private::Serialization

////////////////////////////////////////////////////////////////////////////////////////////////

namespace Ness::UE
{

static constexpr uint64 ParametricMask = CASTFIELD_FEnumProperty |
	CASTFIELD_FArrayProperty | CASTFIELD_FSetProperty | CASTFIELD_FMapProperty  | CASTFIELD_FOptionalProperty;

static FDualStructId GetPrimitivePropertyBindId(const FField* Property)
{
	const uint32 Index = static_cast<uint32>(FMath::CountTrailingZeros64(Property->GetClass()->GetId()));
	checkf(FPlatformMath::CountBits64(Property->GetClass()->GetId()) == 1, TEXT("'%s' (Id=%llx) is invalid"),
		*Property->GetFullName(), Property->GetClass()->GetId());
	checkf(GIds.Properties.PrimitiveIds[Index], TEXT("'%s' (Index=%u) is unbound"), *Property->GetFullName(), Index);
	return FDualStructId(GIds.Properties.PrimitiveIds[Index].Get());
}

static FInnerPropertyId MakeInnerProperty(const FField* Property)
{
	return { Property->GetClass()->GetFName(), GetPrimitivePropertyBindId(Property) };
}

static FInnerPropertyId MakeInnerProperty(const FField* Property, FDualStructId Id)
{
	return { Property->GetClass()->GetFName(), Id };
}

static FDualStructId MakeParametricId(FDualStructId Id, TConstArrayView<FInnerPropertyId> Inners)
{
	FType Type = GIds.Indexer.Resolve(Id);
	TArray<FType, TInlineAllocator<2>> Params;
	for (const FInnerPropertyId& Inner : Inners)
	{
		Params.Add(GIds.Indexer.Resolve(Inner.Id));
	}
	return FDualStructId(GIds.Indexer.IndexStruct(GIds.Indexer.MakeParametricType(Type, Params)));
}

static FInnerPropertyId MakeInnerProperty(FType InnerType)
{
	const FConcreteTypenameId ConcreteName = InnerType.Name.IsParametric()
		? GIds.Indexer.Resolve(InnerType.Name.AsParametric()).Name.Get()
		: InnerType.Name.AsConcrete();

	return { GIds.Indexer.ResolveName(ConcreteName.Id).ToName(), FDualStructId(GIds.Indexer.IndexStruct(InnerType)) };
}

////////////////////////////////////////////////////////////////////////////////////////////////

FPropertyBinding::FPropertyBinding(TPropertySpecifier<NumMembers>& Spec)
	: PropertyFlagsId(GetEnumId<Ids, EPropertyFlags>())
	, LifetimeConditionId(Ids::IndexEnum(GIds.Scopes.CoreUObject, "ELifetimeCondition")) // too early for GUE.DynamicIds.GetEnum
#if WITH_METADATA
	, MetaDataMapSerializer(Spec, MakeArrayView(&MemberIds[M::MetaDataMap], 1))
#endif
{
	// All FFields are FProperties so we can fold all FField members here for simplicity and efficiency
	Spec.Members[M::NamePrivate] = GIds.Structs.Name;
	Spec.Members[M::ArrayDim] = Specify<int32>();
	Spec.Members[M::ElementSize] = Specify<int32>();
	Spec.Members[M::PropertyFlags] = Specify<EPropertyFlags>(PropertyFlagsId);
	Spec.Members[M::RepIndex] = Specify<uint16>();
	Spec.Members[M::BlueprintReplicationCondition] = Specify<TEnumAsByte<ELifetimeCondition>>(LifetimeConditionId);
#if WITH_METADATA
	Spec.Members[M::MetaDataMap] = MetaDataMapSerializer.SpecMember();
#endif
}

void FPropertyBinding::Save(FMemberBuilder& Dst, const FProperty& Src, const FProperty*, const FSaveContext& Ctx) const
{
	using namespace FProperty_Private;
	Dst.AddStruct(MemberIds[M::NamePrivate], GIds.Structs.Name, SaveStruct(&Src.NamePrivate, GIds.Structs.Name, Ctx));
	// Todo: Implement member-wise delta-serialization, depends on new SaveMemberDelta api
	Dst.Add(MemberIds[M::ArrayDim], Src.ArrayDim);
	Dst.Add(MemberIds[M::ElementSize], Src.*_ElementSize);
	EPropertyFlags SaveFlags = Src.PropertyFlags & ~CPF_ComputedFlags;
	Dst.AddEnum(MemberIds[M::PropertyFlags], PropertyFlagsId, SaveFlags);
	Dst.Add(MemberIds[M::RepIndex], Src.RepIndex);
	Dst.AddEnum(MemberIds[M::BlueprintReplicationCondition], LifetimeConditionId, Src.*_BlueprintReplicationCondition);
#if WITH_METADATA
	using namespace FField_Private;
	if (const TMap<FName, FString>* MetaDataMap = Src.*_MetaDataMap; MetaDataMap && MetaDataMap->Num())
	{
		Dst.Add(MemberIds[M::MetaDataMap], MetaDataMapSerializer.SaveMember(*MetaDataMap, Ctx));
	}
#endif
}

void FPropertyBinding::Load(FProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	using namespace FProperty_Private;
	FMemberLoader Members(Src);
	LoadStruct(&Dst.NamePrivate, Members.GrabStruct());
	Dst.ArrayDim = Members.GrabLeaf().As<int32>();
	Dst.*_ElementSize = Members.GrabLeaf().As<int32>();
	EPropertyFlags LoadFlags = Members.GrabLeaf().As<EPropertyFlags>();
	Dst.PropertyFlags = (LoadFlags & ~CPF_ComputedFlags) | (Dst.PropertyFlags & CPF_ComputedFlags);
	Dst.RepIndex = Members.GrabLeaf().As<uint16>();
	Dst.*_BlueprintReplicationCondition = Members.GrabLeaf().As<TEnumAsByte<ELifetimeCondition>>();
#if WITH_METADATA
	using namespace FField_Private;
	if (Members.HasMore() && Members.PeekName() == MemberIds[M::MetaDataMap])
	{
		TMap<FName, FString>*& MetaDataMap = Dst.*_MetaDataMap;
		if (!MetaDataMap)
		{
			MetaDataMap = new TMap<FName, FString>();
		}
		MetaDataMapSerializer.LoadMember(*MetaDataMap, Members);
	}
#endif
	Dst.*_Offset_Internal = 0;
	Dst.DestructorLinkNext = nullptr;
	check(!Members.HasMore());
}

FBoolPropertyBinding::FBoolPropertyBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Super = GIds.Properties.Property;
	Spec.Members[M::FieldSize] = Specify<uint8>();
	Spec.Members[M::ByteOffset] = Specify<uint8>();
	Spec.Members[M::ByteMask] = Specify<uint8>();
	Spec.Members[M::FieldMask] = Specify<uint8>();
}

void FBoolPropertyBinding::Save(FMemberBuilder& Dst, const FBoolProperty& Src, const FBoolProperty* Default, const FSaveContext& Ctx) const
{
	using namespace FBoolProperty_Private;
	SaveSuperDeltaIfDiff(Dst, &Src, FBaseline(Default), GIds.Properties.Property, Ctx);
	Dst.Add(MemberIds[M::FieldSize], Src.*_FieldSize);
	Dst.Add(MemberIds[M::ByteOffset], Src.*_ByteOffset);
	Dst.Add(MemberIds[M::ByteMask], Src.*_ByteMask);
	Dst.Add(MemberIds[M::FieldMask], Src.*_FieldMask);
}

void FBoolPropertyBinding::Load(FBoolProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	using namespace FBoolProperty_Private;
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	Dst.*_FieldSize = Members.GrabLeaf().As<uint8>();
	Dst.*_ByteOffset = Members.GrabLeaf().As<uint8>();
	Dst.*_ByteMask = Members.GrabLeaf().As<uint8>();
	Dst.*_FieldMask = Members.GrabLeaf().As<uint8>();
	check(!Members.HasMore());
}

FStructPropertyBinding::FStructPropertyBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Super = GIds.Properties.Property;
	Spec.Members[M::Struct] = GIds.Structs.ObjectPtr;
}

void FStructPropertyBinding::Save(FMemberBuilder& Dst, const FStructProperty& Src, const FStructProperty* Default, const FSaveContext& Ctx) const
{
	SaveSuperDeltaIfDiff(Dst, &Src, FBaseline(Default), GIds.Properties.Property, Ctx);
	Dst.AddStruct(MemberIds[M::Struct], GIds.Structs.ObjectPtr, SaveStruct(&Src.Struct, GIds.Structs.ObjectPtr, Ctx));
}

void FStructPropertyBinding::Load(FStructProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	LoadStruct(&Dst.Struct, Members.GrabStruct());
	check(!Members.HasMore());
}

FClassPropertyBinding::FClassPropertyBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Super = GIds.Properties.ObjectPropertyBase;
	Spec.Members[M::MetaClass] = GIds.Structs.ObjectPtr;
}

void FClassPropertyBinding::Save(FMemberBuilder& Dst, const FClassProperty& Src, const FClassProperty* Default, const FSaveContext& Ctx) const
{
	SaveSuperDeltaIfDiff(Dst, &Src, FBaseline(Default), GIds.Properties.ObjectPropertyBase, Ctx);
	Dst.AddStruct(MemberIds[M::MetaClass], GIds.Structs.ObjectPtr, SaveStruct(&Src.MetaClass, GIds.Structs.ObjectPtr, Ctx));
}

void FClassPropertyBinding::Load(FClassProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	TObjectPtr<UClass> MetaClass;
	LoadStruct(&MetaClass, Members.GrabStruct());
	Dst.SetMetaClass(MetaClass);
	check(!Members.HasMore());
}

FInterfacePropertyBinding::FInterfacePropertyBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Super = GIds.Properties.Property;
	Spec.Members[M::InterfaceClass] = GIds.Structs.ObjectPtr;
}

void FInterfacePropertyBinding::Save(FMemberBuilder& Dst, const FInterfaceProperty& Src, const FInterfaceProperty* Default, const FSaveContext& Ctx) const
{
	SaveSuperDeltaIfDiff(Dst, &Src, FBaseline(Default), GIds.Properties.Property, Ctx);
	Dst.AddStruct(MemberIds[M::InterfaceClass], GIds.Structs.ObjectPtr, SaveStruct(&Src.InterfaceClass, GIds.Structs.ObjectPtr, Ctx));
}

void FInterfacePropertyBinding::Load(FInterfaceProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	TObjectPtr<UClass> InterfaceClass;
	LoadStruct(&InterfaceClass, Members.GrabStruct());
	Dst.SetInterfaceClass(InterfaceClass);
	check(!Members.HasMore());
}

FObjectPropertyBaseBinding::FObjectPropertyBaseBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Super = GIds.Properties.Property;
	Spec.Members[M::PropertyClass] = GIds.Structs.ObjectPtr;
}

void FObjectPropertyBaseBinding::Save(FMemberBuilder& Dst, const FObjectPropertyBase& Src, const FObjectPropertyBase* Default, const FSaveContext& Ctx) const
{
	SaveSuperDeltaIfDiff(Dst, &Src, FBaseline(Default), GIds.Properties.Property, Ctx);
	Dst.AddStruct(MemberIds[M::PropertyClass], GIds.Structs.ObjectPtr, SaveStruct(&Src.PropertyClass, GIds.Structs.ObjectPtr, Ctx));
}

void FObjectPropertyBaseBinding::Load(FObjectPropertyBase& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	TObjectPtr<UClass> PropertyClass;
	LoadStruct(&PropertyClass, Members.GrabStruct());
	Dst.SetPropertyClass(PropertyClass);
	check(!Members.HasMore());
}

FSoftClassPropertyBinding::FSoftClassPropertyBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Super = GIds.Properties.SoftObjectProperty;
	Spec.Members[M::MetaClass] = GIds.Structs.ObjectPtr;
}

void FSoftClassPropertyBinding::Save(FMemberBuilder& Dst, const FSoftClassProperty& Src, const FSoftClassProperty* Default, const FSaveContext& Ctx) const
{
	SaveSuperDeltaIfDiff(Dst, &Src, FBaseline(Default), GIds.Properties.SoftObjectProperty, Ctx);
	Dst.AddStruct(MemberIds[M::MetaClass], GIds.Structs.ObjectPtr, SaveStruct(&Src.MetaClass, GIds.Structs.ObjectPtr, Ctx));
}

void FSoftClassPropertyBinding::Load(FSoftClassProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	TObjectPtr<UClass> MetaClass;
	LoadStruct(&MetaClass, Members.GrabStruct());
	Dst.SetMetaClass(MetaClass);
	check(!Members.HasMore());
}

FFieldPathPropertyBinding::FFieldPathPropertyBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Super = GIds.Properties.Property;
	Spec.Members[M::PropertyClass] = GIds.Structs.Name;
}

void FFieldPathPropertyBinding::Save(FMemberBuilder& Dst, const FFieldPathProperty& Src, const FFieldPathProperty*, const FSaveContext& Ctx) const
{
	SaveSuper(Dst, &Src, GIds.Properties.Property, Ctx);
	FName ClassName = Src.PropertyClass ? Src.PropertyClass->GetFName() : FName();
	Dst.AddStruct(MemberIds[M::PropertyClass], GIds.Structs.Name, SaveStruct(&ClassName, GIds.Structs.Name, Ctx));
}

void FFieldPathPropertyBinding::Load(FFieldPathProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	FName ClassName;
	LoadStruct(&ClassName, Members.GrabStruct());
	Dst.PropertyClass = ClassName.IsNone() ? nullptr : FFieldClass::GetNameToFieldClassMap().FindRef(ClassName);
	check(!Members.HasMore());
}

FDelegatePropertyBinding::FDelegatePropertyBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Super = GIds.Properties.Property;
	Spec.Members[M::SignatureFunction] = GIds.Structs.ObjectPtr;
}

void FDelegatePropertyBinding::Save(FMemberBuilder& Dst, const FDelegateProperty& Src, const FDelegateProperty*, const FSaveContext& Ctx) const
{
	SaveSuper(Dst, &Src, GIds.Properties.Property, Ctx);
	Dst.AddStruct(MemberIds[M::SignatureFunction], GIds.Structs.ObjectPtr, SaveStruct(&Src.SignatureFunction, GIds.Structs.ObjectPtr, Ctx));
}

void FDelegatePropertyBinding::Load(FDelegateProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	TObjectPtr<UFunction> SignatureFunction;
	LoadStruct(&SignatureFunction, Members.GrabStruct());
	Dst.SetSignatureFunction(SignatureFunction);
	check(!Members.HasMore());
}

FMulticastDelegatePropertyBinding::FMulticastDelegatePropertyBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Super = GIds.Properties.Property;
	Spec.Members[M::SignatureFunction] = GIds.Structs.ObjectPtr;
}

void FMulticastDelegatePropertyBinding::Save(FMemberBuilder& Dst, const FMulticastDelegateProperty& Src, const FMulticastDelegateProperty*, const FSaveContext& Ctx) const
{
	SaveSuper(Dst, &Src, GIds.Properties.Property, Ctx);
	Dst.AddStruct(MemberIds[M::SignatureFunction], GIds.Structs.ObjectPtr, SaveStruct(&Src.SignatureFunction, GIds.Structs.ObjectPtr, Ctx));
}

void FMulticastDelegatePropertyBinding::Load(FMulticastDelegateProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	TObjectPtr<UFunction> SignatureFunction;
	LoadStruct(&SignatureFunction, Members.GrabStruct());
	Dst.SetSignatureFunction(SignatureFunction);
	check(!Members.HasMore());
}

FVerseStringPropertyBinding::FVerseStringPropertyBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Super = GIds.Properties.Property;
	Spec.Members[M::InnerClass] = GIds.Structs.Name;
	Spec.Members[M::Inner] = SpecDynamicStruct; // Todo: Make FVerseStringPropertyBinding parametric too?
}

void FVerseStringPropertyBinding::Save(FMemberBuilder& Dst, const FVerseStringProperty& Src, const FVerseStringProperty* Default, const FSaveContext& Ctx) const
{
	SaveSuperDeltaIfDiff(Dst, &Src, FBaseline(Default), GIds.Properties.Property, Ctx);
	const FName InnerClass = Src.Inner->GetClass()->GetFName();
	Dst.AddStruct(MemberIds[M::InnerClass], GIds.Structs.Name, SaveStruct(&InnerClass, GIds.Structs.Name, Ctx));
	const FDualStructId InnerId = GUE.Factories->Fields.Get(Src.Inner);
	Dst.AddStruct(MemberIds[M::Inner], InnerId, SaveStruct(Src.Inner, InnerId, Ctx));
}

void FVerseStringPropertyBinding::Load(FVerseStringProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	check(Method == ECustomLoadMethod::Assign);
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);

	FName InnerClass;
	LoadStruct(&InnerClass, Members.GrabStruct());
	check(!Dst.Inner);
	Dst.Inner = CastField<FProperty>(FField::Construct(InnerClass, &Dst, FName()));
	LoadStruct(Dst.Inner, Members.GrabStruct());
	check(!Members.HasMore());
}

FVerseFunctionPropertyBinding::FVerseFunctionPropertyBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Super = GIds.Properties.Property;
	Spec.Members[M::SignatureFunction] = GIds.Structs.ObjectPtr;
}

void FVerseFunctionPropertyBinding::Save(FMemberBuilder& Dst, const FVerseFunctionProperty& Src, const FVerseFunctionProperty*, const FSaveContext& Ctx) const
{
	using namespace FVerseFunctionProperty_Private;
	SaveSuper(Dst, &Src, GIds.Properties.Property, Ctx);
	Dst.AddStruct(MemberIds[M::SignatureFunction], GIds.Structs.ObjectPtr, SaveStruct(&(Src.*_SignatureFunction), GIds.Structs.ObjectPtr, Ctx));
}

void FVerseFunctionPropertyBinding::Load(FVerseFunctionProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	using namespace FVerseFunctionProperty_Private;
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	LoadStruct(&(Dst.*_SignatureFunction), Members.GrabStruct());
	check(!Members.HasMore());
}

FVerseClassPropertyBinding::FVerseClassPropertyBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Super = GIds.Properties.ClassProperty;
	Spec.Members[M::bRequiresConcrete] = Specify<bool>();
	Spec.Members[M::bRequiresCastable] = Specify<bool>();
}

void FVerseClassPropertyBinding::Save(FMemberBuilder& Dst, const FVerseClassProperty& Src, const FVerseClassProperty* Default, const FSaveContext& Ctx) const
{
	using namespace FVerseClassProperty_Private;
	SaveSuperDeltaIfDiff(Dst, &Src, FBaseline(Default), GIds.Properties.ClassProperty, Ctx);
	Dst.Add(MemberIds[M::bRequiresConcrete], Src.*_bRequiresConcrete);
	Dst.Add(MemberIds[M::bRequiresCastable], Src.*_bRequiresCastable);
}

void FVerseClassPropertyBinding::Load(FVerseClassProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	using namespace FVerseClassProperty_Private;
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	Dst.*_bRequiresConcrete = Members.GrabLeaf().As<bool>();
	Dst.*_bRequiresCastable = Members.GrabLeaf().As<bool>();
	check(!Members.HasMore());
}

////////////////////////////////////////////////////////////////////////////////////////////////

////////////////////////////////////////////////////////////////////////////////////////////////

FArrayPropertyBinding::FArrayPropertyBinding(FInnerPropertyId InInner)
	: Inner(InInner)
	, MemberSpecs(Inner.Id)
{}

void FArrayPropertyBinding::SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const
{
	const FArrayProperty& Property = *static_cast<const FArrayProperty*>(Src);
	const FArrayProperty* Default = static_cast<const FArrayProperty*>(Base.Get());
	SaveSuperDeltaIfDiff(Dst, &Property, Base.Super(), GIds.Properties.Property, Ctx);
	// Todo: Replace with new SaveMemberDelta api
	Dst.AddStruct(MemberIds[M::Inner], Inner.Id,
		SaveStructDelta(Property.Inner, FBaseline{Default ? Default->Inner : nullptr}, Inner.Id, Ctx));
}

void FArrayPropertyBinding::LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	check(Method == ECustomLoadMethod::Assign);
	FArrayProperty& Property = *static_cast<FArrayProperty*>(Dst);
	FMemberLoader Members(Src);
	TryLoadSuper(&Property, Members);

	check(!Property.Inner);
	Property.Inner = CastField<FProperty>(FField::Construct(Inner.Name, &Property, FName()));
	LoadStruct(Property.Inner, Members.GrabStruct());

	check(!Members.HasMore());
}

////////////////////////////////////////////////////////////////////////////////////////////////

FSetPropertyBinding::FSetPropertyBinding(FInnerPropertyId InElement)
	: Element(InElement)
	, MemberSpecs(Element.Id)
{}

void FSetPropertyBinding::SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const
{
	const FSetProperty& Property = *static_cast<const FSetProperty*>(Src);
	const FSetProperty* Default = static_cast<const FSetProperty*>(Base.Get());
	SaveSuperDeltaIfDiff(Dst, &Property, Base.Super(), GIds.Properties.Property, Ctx);
	Dst.AddStruct(MemberIds[M::Element], Element.Id,
		SaveStructDelta(Property.ElementProp, FBaseline{Default ? Default->ElementProp : nullptr}, Element.Id, Ctx));
}

void FSetPropertyBinding::LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	check(Method == ECustomLoadMethod::Assign);
	FSetProperty& Property = *static_cast<FSetProperty*>(Dst);
	FMemberLoader Members(Src);
	TryLoadSuper(&Property, Members);

	check(!Property.ElementProp);
	Property.ElementProp = CastField<FProperty>(FField::Construct(Element.Name, &Property, FName()));
	LoadStruct(Property.ElementProp, Members.GrabStruct());

	check(!Members.HasMore());
}

////////////////////////////////////////////////////////////////////////////////////////////////

FMapPropertyBinding::FMapPropertyBinding(FInnerPropertyId InKey, FInnerPropertyId InValue)
	: Key(InKey)
	, Value(InValue)
	, MemberSpecs(Key.Id, Value.Id)
{}

void FMapPropertyBinding::SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const
{
	const FMapProperty& Property = *static_cast<const FMapProperty*>(Src);
	const FMapProperty* Default = static_cast<const FMapProperty*>(Base.Get());
	SaveSuperDeltaIfDiff(Dst, &Property, Base.Super(), GIds.Properties.Property, Ctx);
	Dst.AddStruct(MemberIds[M::Key], Key.Id,
		SaveStructDelta(Property.KeyProp, FBaseline{Default ? Default->KeyProp : nullptr}, Key.Id, Ctx));
	Dst.AddStruct(MemberIds[M::Value], Value.Id,
		SaveStructDelta(Property.ValueProp, FBaseline{Default ? Default->ValueProp : nullptr}, Value.Id, Ctx));
}

void FMapPropertyBinding::LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	check(Method == ECustomLoadMethod::Assign);
	FMapProperty& Property = *static_cast<FMapProperty*>(Dst);
	FMemberLoader Members(Src);
	TryLoadSuper(&Property, Members);

	check(!Property.KeyProp);
	Property.KeyProp = CastField<FProperty>(FField::Construct(Key.Name, &Property, FName()));
	LoadStruct(Property.KeyProp, Members.GrabStruct());

	check(!Property.ValueProp);
	Property.ValueProp = CastField<FProperty>(FField::Construct(Value.Name, &Property, FName()));
	LoadStruct(Property.ValueProp, Members.GrabStruct());

	check(!Members.HasMore());
}

////////////////////////////////////////////////////////////////////////////////////////////////

FOptionalPropertyBinding::FOptionalPropertyBinding(FInnerPropertyId InValue)
	: Value(InValue)
	, MemberSpecs(Value.Id)
{}

void FOptionalPropertyBinding::SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const
{
	const FOptionalProperty& Property = *static_cast<const FOptionalProperty*>(Src);
	const FOptionalProperty* Default = static_cast<const FOptionalProperty*>(Base.Get());
	SaveSuperDeltaIfDiff(Dst, &Property, Base.Super(), GIds.Properties.Property, Ctx);
	Dst.AddStruct(MemberIds[M::Value], Value.Id,
		SaveStructDelta(Property.GetValueProperty(), FBaseline{Default ? Default->GetValueProperty() : nullptr}, Value.Id, Ctx));
}

void FOptionalPropertyBinding::LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	check(Method == ECustomLoadMethod::Assign);
	FOptionalProperty& Property = *static_cast<FOptionalProperty*>(Dst);
	FMemberLoader Members(Src);
	TryLoadSuper(&Property, Members);

	FProperty* ValueProp = CastField<FProperty>(FField::Construct(Value.Name, &Property, FName()));
	LoadStruct(ValueProp, Members.GrabStruct());
	Property.SetValueProperty(ValueProp); // SetValueProperty checks that the optional was previously unset

	check(!Members.HasMore());
}

FBytePropertyBinding::FBytePropertyBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Super = GIds.Properties.Property;
	Spec.Members[M::Enum] = GIds.Structs.ObjectPtr;
}

void FBytePropertyBinding::Save(FMemberBuilder& Dst, const FByteProperty& Src, const FByteProperty* Default, const FSaveContext& Ctx) const
{
	SaveSuperDeltaIfDiff(Dst, &Src, FBaseline(Default), GIds.Properties.Property, Ctx);
	Dst.AddStruct(MemberIds[M::Enum], GIds.Structs.ObjectPtr, SaveStruct(&Src.Enum, GIds.Structs.ObjectPtr, Ctx));
}

void FBytePropertyBinding::Load(FByteProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	LoadStruct(&Dst.Enum, Members.GrabStruct());
	check(!Members.HasMore());
}

////////////////////////////////////////////////////////////////////////////////////////////////

FEnumPropertyBinding::FEnumPropertyBinding(FInnerPropertyId InUnderlying)
	: Underlying(InUnderlying)
	, MemberSpecs(Underlying.Id, GIds.Structs.ObjectPtr)
{}

void FEnumPropertyBinding::SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const
{
	using namespace FEnumProperty_Private;
	const FEnumProperty& Property = *static_cast<const FEnumProperty*>(Src);
	const FEnumProperty* Default = static_cast<const FEnumProperty*>(Base.Get());
	SaveSuper(Dst, &Property, GIds.Properties.Property, Ctx);
	Dst.AddStruct(MemberIds[M::Underlying], Underlying.Id,
		SaveStructDelta(Property.*_UnderlyingProp, FBaseline{Default ? Default->*_UnderlyingProp : nullptr}, Underlying.Id, Ctx));
	Dst.AddStruct(MemberIds[M::Enum], GIds.Structs.ObjectPtr, SaveStruct(&(Property.*_Enum), GIds.Structs.ObjectPtr, Ctx));
}

void FEnumPropertyBinding::LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	using namespace FEnumProperty_Private;
	check(Method == ECustomLoadMethod::Assign);
	FEnumProperty& Property = *static_cast<FEnumProperty*>(Dst);
	FMemberLoader Members(Src);
	TryLoadSuper(&Property, Members);

	check(!(Property.*_UnderlyingProp));
	Property.*_UnderlyingProp = CastField<FNumericProperty>(FField::Construct(Underlying.Name, &Property, FName()));
	LoadStruct(Property.*_UnderlyingProp, Members.GrabStruct());

	LoadStruct(&(Property.*_Enum), Members.GrabStruct());
	check(!Members.HasMore());
}

////////////////////////////////////////////////////////////////////////////////////////////////

UEnumBinding::UEnumBinding(TPropertySpecifier<NumMembers>& Spec)
: NamesSerializer(Spec, MakeArrayView(&MemberIds[M::Names], 1))
, CppFormId(GetEnumId<Ids, ECppForm>())
, UnderlyingTypeId(GetEnumId<Ids, EUnderlyingType>())
{
	Spec.Members[M::Names] = NamesSerializer.SpecMember();
	Spec.Members[M::CppForm] = Specify<ECppForm>(CppFormId);
	Spec.Members[M::UnderlyingType] = Specify<EUnderlyingType>(UnderlyingTypeId);
}


void UEnumBinding::Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const
{
	const int32 NumNames = Src.NumEnums();
	TArray<TPair<FName, int64>> NameValuePairs;
	NameValuePairs.Reserve(NumNames);
	for (int32 Index = 0; Index < NumNames; ++Index)
	{
		NameValuePairs.Emplace(Src.GetNameByIndex(Index), Src.GetValueByIndex(Index));
	}

	Dst.Add(MemberIds[M::Names], NamesSerializer.SaveMember(NameValuePairs, Ctx));
	Dst.AddEnum(MemberIds[M::CppForm], CppFormId, Src.GetCppForm());
	Dst.AddEnum(MemberIds[M::UnderlyingType], UnderlyingTypeId, Src.GetUnderlyingType());
}

void UEnumBinding::Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	check(Method == ECustomLoadMethod::Assign);
	FMemberLoader Members(Src);

	TArray<TPair<FName, int64>> NameValuePairs;
	NamesSerializer.LoadMember(NameValuePairs, Members);

	const ECppForm CppForm = Members.GrabLeaf().As<ECppForm>();
	const EUnderlyingType UnderlyingType = Members.GrabLeaf().As<EUnderlyingType>();
	check(!Members.HasMore());

	// Call the base UEnum::SetEnums so child class overrides are bypassed.
	NESS_ASSERT_UNLOCKED();
	Dst.UEnum::SetEnums(NameValuePairs, CppForm, UnderlyingType, EEnumFlags::None, UEnum::EAddMaxKeyIfMissing::No);
}

UStructBinding::UStructBinding(TPropertySpecifier<NumMembers>& Spec)
: StructChildPropertyId(GetStructId<Ids, FStructChildProperty>())
{
	Spec.Members[M::SuperStruct] = GIds.Structs.ObjectPtr;
	// Children is an array of UFields, these are always UFunction references
	Spec.Members[M::Children] = DefaultRangeOf(GIds.Structs.ObjectPtr);
	// ChildProperties is a linked list of FField, save as a range of FStructChildProperty
	Spec.Members[M::ChildProperties] = DefaultRangeOf(StructChildPropertyId);
}

FTypedRange UStructBinding::SaveChildrenStatic(FBindId Id, const UField* Children, const FSaveContext& Ctx)
{
	int32 Num = 0;
	for (const UField* Child = Children; Child; Child = Child->Next, ++Num);

	FStructRangeSaver Out(Ctx.Scratch, Num);
	for (const UField* Child = Children; Child; Child = Child->Next)
	{
		Out.AddItem(SaveStruct(&Child, Id, Ctx));
	}
	return Out.Finalize(MakeStructRangeType(DefaultRangeMax, Id));
}

FTypedRange UStructBinding::SaveChildPropertiesStatic(FBindId Id, FField* ChildProperties, const FSaveContext& Ctx)
{
	int32 Num = 0;
	for (const FField* Child = ChildProperties; Child; Child = Child->Next, ++Num);

	FStructRangeSaver Out(Ctx.Scratch, Num);
	for (FField* Child = ChildProperties; Child; Child = Child->Next)
	{
		const FStructChildProperty Item{ .Field = Child };
		Out.AddItem(SaveStruct(&Item, Id, Ctx));
	}
	return Out.Finalize(MakeStructRangeType(DefaultRangeMax, Id));
}

void UStructBinding::Save(FMemberBuilder& Dst, const UStruct& Src, const UStruct*, const FSaveContext& Ctx) const
{
	Dst.AddStruct(MemberIds[M::SuperStruct], GIds.Structs.ObjectPtr, SaveStruct(&(Src.*GSuperStruct), GIds.Structs.ObjectPtr, Ctx));
	if (Src.Children)
	{
		Dst.AddRange(MemberIds[M::Children], SaveChildrenStatic(GIds.Structs.ObjectPtr, Src.Children, Ctx));
	}
	if (Src.ChildProperties)
	{
		Dst.AddRange(MemberIds[M::ChildProperties], SaveChildPropertiesStatic(StructChildPropertyId, Src.ChildProperties, Ctx));
	}
}

void UStructBinding::LoadChildrenStatic(TObjectPtr<UField>& Children, FStructRangeLoadView Src)
{
	Children = nullptr;
	UField* Previous = nullptr;
	for (FStructLoadView SrcIt : Src)
	{
		TObjectPtr<UField> Current;
		LoadStruct(&Current, SrcIt);
		if (Current)
		{
			if (!Children)
			{
				Children = Current;
			}
			if (Previous)
			{
				Previous->Next = Current;
			}
			Previous = Current;
		}
	}
	if (Previous)
	{
		Previous->Next = nullptr;
	}
}

void UStructBinding::LoadChildPropertiesStatic(UStruct& Dst, FStructRangeLoadView Src)
{
	Dst.ChildProperties = nullptr;
	FField* Previous = nullptr;
	for (FStructLoadView SrcIt : Src)
	{
		FStructChildProperty Item{ .Owner = &Dst };
		LoadStruct(&Item, SrcIt);
		check(Item.Field);
		if (!Dst.ChildProperties)
		{
			Dst.ChildProperties = Item.Field;
		}
		if (Previous)
		{
			Previous->Next = Item.Field;
		}
		Previous = Item.Field;
	}
	if (Previous)
	{
		Previous->Next = nullptr;
	}
}

void UStructBinding::Load(UStruct& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	using namespace UClass_Private;

	FMemberLoader Members(Src);
	LoadStruct(&(Dst.*GSuperStruct), Members.GrabStruct());
#if USTRUCT_FAST_ISCHILDOF_IMPL == USTRUCT_ISCHILDOF_STRUCTARRAY
	((FStructBaseChain*)&Dst)->ReinitializeBaseChainArray();
#endif
	if (Members.HasMore())
	{
		check(Members.PeekKind() == EMemberKind::Range);
		if (Members.PeekName() == MemberIds[M::Children])
		{
			LoadChildrenStatic(Dst.Children, Members.GrabRange().AsStructs());
		}
	}
	if (Members.HasMore())
	{
		check(Members.PeekKind() == EMemberKind::Range);
		check(Members.PeekName() == MemberIds[M::ChildProperties]);
		LoadChildPropertiesStatic(Dst, Members.GrabRange().AsStructs());
	}
	// UStruct::Serialize links right after serializing all FProperties for types but UClasses. 
	// Link should be called from the loader
	check(!Members.HasMore());
}

UClassBinding::UClassBinding(TPropertySpecifier<NumMembers>& Spec)
: ClassFlagsId(GetEnumId<Ids, EClassFlags>())
, ImplementedInterfaceId(GetStructId<Ids, FImplementedInterface>())
{
	Spec.Super = GIds.Structs.Struct;
	Spec.Members[M::ClassFlags] = Specify<EClassFlags>(ClassFlagsId);
	Spec.Members[M::ClassWithin] = GIds.Structs.ObjectPtr;
	Spec.Members[M::ClassConfigName] = GIds.Structs.Name;
#if WITH_EDITORONLY_DATA
	Spec.Members[M::ClassGeneratedBy] = GIds.Structs.ObjectPtr;
#endif
	Spec.Members[M::Interfaces] = DefaultRangeOf(ImplementedInterfaceId);
}

FTypedRange UClassBinding::SaveInterfacesStatic(FBindId Id, TConstArrayView<FImplementedInterface> Interfaces, const FSaveContext& Ctx)
{
	FStructRangeSaver Out(Ctx.Scratch, Interfaces.Num());
	for (const FImplementedInterface& Interface : Interfaces)
	{
		Out.AddItem(SaveStruct(&Interface, Id, Ctx));
	}
	return Out.Finalize(MakeStructRangeType(DefaultRangeMax, Id));
}

void UClassBinding::LoadInterfacesStatic(TArray<FImplementedInterface>& Interfaces, FStructRangeLoadView Src)
{
	Interfaces.SetNum(static_cast<int32>(Src.Num()));
	FImplementedInterface* DstIt = Interfaces.GetData();
	for (FStructLoadView SrcIt : Src)
	{
		LoadStruct(DstIt++, SrcIt);
	}
}

void UClassBinding::Save(FMemberBuilder& Dst, const UClass& Src, const UClass* Default, const FSaveContext& Ctx) const
{
	SaveSuperDeltaIfDiff(Dst, &Src, FBaseline(Default), GIds.Structs.Struct, Ctx);
	EClassFlags SavedClassFlags = Src.ClassFlags & ~CLASS_ShouldNeverBeLoaded;
	Dst.AddEnum(MemberIds[M::ClassFlags], ClassFlagsId, SavedClassFlags);
	Dst.AddStruct(MemberIds[M::ClassWithin], GIds.Structs.ObjectPtr, SaveStruct(&Src.ClassWithin, GIds.Structs.ObjectPtr, Ctx));
	Dst.AddStruct(MemberIds[M::ClassConfigName], GIds.Structs.Name, SaveStruct(&Src.ClassConfigName, GIds.Structs.Name, Ctx));
#if WITH_EDITORONLY_DATA
	Dst.AddStruct(MemberIds[M::ClassGeneratedBy], GIds.Structs.ObjectPtr, SaveStruct(&Src.ClassGeneratedBy, GIds.Structs.ObjectPtr, Ctx));
#endif
	if (Src.Interfaces.Num())
	{
		Dst.AddRange(MemberIds[M::Interfaces], SaveInterfacesStatic(ImplementedInterfaceId, Src.Interfaces, Ctx));
	}
}

void UClassBinding::Load(UClass& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);

	::UE::Private::Serialization::UnhashObject(&Dst);
	TryLoadSuper(&Dst, Members);
	::UE::Private::Serialization::HashObject(&Dst);

	// UClass::Serialize calls Super::Serialize here to serialize all FProperties without yet calling Link

	EClassFlags LoadedClassFlags = Members.GrabLeaf().As<EClassFlags>();
	Dst.ClassFlags = LoadedClassFlags & ~CLASS_ShouldNeverBeLoaded;
	LoadStruct(&Dst.ClassWithin, Members.GrabStruct());
	LoadStruct(&Dst.ClassConfigName, Members.GrabStruct());
#if WITH_EDITORONLY_DATA
	LoadStruct(&Dst.ClassGeneratedBy, Members.GrabStruct());
#endif

	// Generate the FuncMap on load, its only dependencies are the already loaded UFunction children.
	// In UClass::Serialize the FuncMap is explicitly serialized before the class flags.
	for (UField* Child = Dst.Children; Child; Child = Child->Next)
	{
		UFunction* Function = CastChecked<UFunction>(Child);
		Dst.AddFunctionToFunctionMap(Function, Function->GetFName());
	}

	// UClass::Serialize calls Link here AFTER serializing all FProperties and class flags,
	// but BEFORE serializing the Interfaces and ClassDefaultObject.

	// Don't save and load ClassDefaultObject from this base custom binding.
	// It is explicitly loaded via LoadDefaultInstance right after Link has been called by the loader.

	// Todo: Since VER_UE4_UCLASS_SERIALIZE_INTERFACES_AFTER_LINKING UClass::Serialize very explicitly 
	// serializes the interfaces AFTER calling Link, maybe this can be moved to the DefaultInstance binding?
	// Loading them here in the base custom binding for now, it probably breaks in the case of circular dependencies.
	if (Members.HasMore())
	{
		check(Members.PeekKind() == EMemberKind::Range);
		if (Members.PeekName() == MemberIds[M::Interfaces])
		{
			LoadInterfacesStatic(Dst.Interfaces, Members.GrabRange().AsStructs());
		}
	}
	
	// Todo: Since VER_UE4_ADD_COOKED_TO_UCLASS the legacy system serializes a cooked bool,
	// this should already be known on the package level.
	Dst.bCooked = false;
}

UFunctionBinding::UFunctionBinding(TPropertySpecifier<NumMembers>& Spec)
: FunctionFlagsId(GetEnumId<Ids, EFunctionFlags>())
{
	Spec.Super = GIds.Structs.Struct;
	Spec.Members[M::FunctionFlags] = Specify<EFunctionFlags>(FunctionFlagsId);
	Spec.Members[M::EventGraphFunction] = GIds.Structs.ObjectPtr;
	Spec.Members[M::EventGraphCallOffset] = Specify<int32>();
}

void UFunctionBinding::Save(FMemberBuilder& Dst, const UFunction& Src, const UFunction* Default, const FSaveContext& Ctx) const
{
	SaveSuperDeltaIfDiff(Dst, &Src, FBaseline(Default), GIds.Structs.Struct, Ctx);
	Dst.AddEnum(MemberIds[M::FunctionFlags], FunctionFlagsId, Src.FunctionFlags);
	Dst.AddStruct(MemberIds[M::EventGraphFunction], GIds.Structs.ObjectPtr, SaveStruct(&Src.EventGraphFunction, GIds.Structs.ObjectPtr, Ctx));
	Dst.Add(MemberIds[M::EventGraphCallOffset], Src.EventGraphCallOffset);
}

void UFunctionBinding::Load(UFunction& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	Dst.FunctionFlags = Members.GrabLeaf().As<EFunctionFlags>();
	LoadStruct(&Dst.EventGraphFunction, Members.GrabStruct());
	Dst.EventGraphCallOffset = Members.GrabLeaf().As<int32>();
	// Link should be called from the loader
	check(!Members.HasMore());
}

UScriptStructBinding::UScriptStructBinding(TPropertySpecifier<NumMembers>& Spec)
: StructFlagsId(GetEnumId<Ids, EStructFlags>())
{
	Spec.Super = GIds.Structs.Struct;
	Spec.Members[M::StructFlags] = Specify<EStructFlags>(StructFlagsId);
}

void UScriptStructBinding::Save(FMemberBuilder& Dst, const UScriptStruct& Src, const UScriptStruct* Default, const FSaveContext& Ctx) const
{
	SaveSuperDeltaIfDiff(Dst, &Src, FBaseline(Default), GIds.Structs.Struct, Ctx);
	EStructFlags SavedStructFlags = EStructFlags(Src.StructFlags & ~STRUCT_ComputedFlags);
	Dst.AddEnum(MemberIds[M::StructFlags], StructFlagsId, SavedStructFlags);
}

void UScriptStructBinding::Load(UScriptStruct& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	TryLoadSuper(&Dst, Members);
	EStructFlags LoadedStructFlags = Members.GrabLeaf().As<EStructFlags>();
	Dst.StructFlags = EStructFlags((LoadedStructFlags & ~STRUCT_ComputedFlags) | (Dst.StructFlags & STRUCT_ComputedFlags));
	// Link should be called from the loader
	check(!Members.HasMore());
}

////////////////////////////////////////////////////////////////////////////////////////////////

static FProperty* ConstructDefaultProperty(FInnerPropertyId Inner, FFieldVariant Owner)
{
	FProperty* Property = CastField<FProperty>(FField::Construct(Inner.Name, Owner, FName()));
	const FType Type = GIds.Indexer.Resolve(Inner.Id);
	if (!Type.Name.IsParametric())
	{
		return Property;
	}

	// MakeInnerProperty may index new names and invalidate the parameter view
	const TArray<FType, TInlineAllocator<2>> Parameters(GIds.Indexer.Resolve(Type.Name.AsParametric()).GetParameters());
	const uint64 Flags = Property->GetCastFlags();
	if (HasAny<CASTFIELD_FEnumProperty>(Flags))
	{
		using namespace FEnumProperty_Private;
		(*static_cast<FEnumProperty*>(Property)).*_UnderlyingProp = CastField<FNumericProperty>(ConstructDefaultProperty(MakeInnerProperty(Parameters[0]), Property));
	}
	else if (HasAny<CASTFIELD_FArrayProperty>(Flags))
	{
		static_cast<FArrayProperty*>(Property)->Inner = ConstructDefaultProperty(MakeInnerProperty(Parameters[0]), Property);
	}
	else if (HasAny<CASTFIELD_FSetProperty>(Flags))
	{
		static_cast<FSetProperty*>(Property)->ElementProp = ConstructDefaultProperty(MakeInnerProperty(Parameters[0]), Property);
	}
	else if (HasAny<CASTFIELD_FMapProperty>(Flags))
	{
		FMapProperty* MapProperty = static_cast<FMapProperty*>(Property);
		MapProperty->KeyProp = ConstructDefaultProperty(MakeInnerProperty(Parameters[0]), Property);
		MapProperty->ValueProp = ConstructDefaultProperty(MakeInnerProperty(Parameters[1]), Property);
	}
	else
	{
		checkSlow(HasAny<CASTFIELD_FOptionalProperty>(Flags));
		static_cast<FOptionalProperty*>(Property)->SetValueProperty(ConstructDefaultProperty(MakeInnerProperty(Parameters[0]), Property));
	}
	return Property;
}

FDualStructId FFieldBindings::BindEnum(FInnerPropertyId Underlying)
{
	if (const FDualStructId* Cached = EnumBindings.Find(Underlying.Id))
	{
		return *Cached;
	}

	// Todo: Ownership / memory leak
	FEnumPropertyBinding& Binding = *new FEnumPropertyBinding(Underlying);
	FDualStructId ParametricId = MakeParametricId(GIds.Properties.EnumProperty, {&Underlying, 1});

	using namespace FEnumProperty_Private;
	TUniquePtr<FEnumProperty> DefaultProp(new FEnumProperty(FFieldVariant{}, FName{}));
	(*DefaultProp).*_UnderlyingProp = CastField<FNumericProperty>(ConstructDefaultProperty(Underlying, DefaultProp.Get()));

	GUE.Customs.BindStruct(ParametricId, Binding,
		{ ParametricId, GIds.Properties.Property, 0, EMemberPresence::AllowSparse, Binding.MemberIds, Binding.MemberSpecs }, {});
	GUE.Defaults.BindStatic(ParametricId, DefaultProp.Get());
	DefaultProperties.Emplace(DefaultProp.Release());
	EnumBindings.Add(Underlying.Id, ParametricId);
	return ParametricId;
}

FDualStructId FFieldBindings::BindArray(FInnerPropertyId Inner)
{
	if (const FDualStructId* Cached = ArrayBindings.Find(Inner.Id))
	{
		return *Cached;
	}

	// Todo: Ownership / memory leak
	FArrayPropertyBinding& Binding = *new FArrayPropertyBinding(Inner);
	FDualStructId ParametricId = MakeParametricId(GIds.Properties.ArrayProperty, {&Inner, 1});

	TUniquePtr<FArrayProperty> DefaultProp(new FArrayProperty(FFieldVariant{}, FName{}));
	DefaultProp->Inner = ConstructDefaultProperty(Inner, DefaultProp.Get());

	GUE.Customs.BindStruct(ParametricId, Binding,
		{ ParametricId, GIds.Properties.Property, 0, EMemberPresence::AllowSparse, Binding.MemberIds, Binding.MemberSpecs }, {});
	GUE.Defaults.BindStatic(ParametricId, DefaultProp.Get());
	DefaultProperties.Emplace(DefaultProp.Release());
	ArrayBindings.Add(Inner.Id, ParametricId);
	return ParametricId;
}

FDualStructId FFieldBindings::BindSet(FInnerPropertyId Element)
{
	if (const FDualStructId* Cached = SetBindings.Find(Element.Id))
	{
		return *Cached;
	}

	// Todo: Ownership / memory leak
	FSetPropertyBinding& Binding = *new FSetPropertyBinding(Element);
	FDualStructId ParametricId = MakeParametricId(GIds.Properties.SetProperty, {&Element, 1});

	TUniquePtr<FSetProperty> DefaultProp(new FSetProperty(FFieldVariant{}, FName{}));
	DefaultProp->ElementProp = ConstructDefaultProperty(Element, DefaultProp.Get());

	GUE.Customs.BindStruct(ParametricId, Binding,
		{ ParametricId, GIds.Properties.Property, 0, EMemberPresence::AllowSparse, Binding.MemberIds, Binding.MemberSpecs }, {});
	GUE.Defaults.BindStatic(ParametricId, DefaultProp.Get());
	DefaultProperties.Emplace(DefaultProp.Release());
	SetBindings.Add(Element.Id, ParametricId);
	return ParametricId;
}

static uint64 MakeMapBindingKey(FDualStructId Key, FDualStructId Value)
{
	return (static_cast<uint64>(FStructId(Key).Idx) << 32) | FStructId(Value).Idx;
}

FDualStructId FFieldBindings::BindMap(FInnerPropertyId Key, FInnerPropertyId Value)
{
	const uint64 CacheKey = MakeMapBindingKey(Key.Id, Value.Id);
	if (const FDualStructId* Cached = MapBindings.Find(CacheKey))
	{
		return *Cached;
	}

	// Todo: Ownership / memory leak
	FMapPropertyBinding& Binding = *new FMapPropertyBinding(Key, Value);
	FDualStructId ParametricId = MakeParametricId(GIds.Properties.MapProperty, {Key, Value});

	TUniquePtr<FMapProperty> DefaultProp(new FMapProperty(FFieldVariant{}, FName{}));
	DefaultProp->KeyProp = ConstructDefaultProperty(Key, DefaultProp.Get());
	DefaultProp->ValueProp = ConstructDefaultProperty(Value, DefaultProp.Get());

	GUE.Customs.BindStruct(ParametricId, Binding,
		{ ParametricId, GIds.Properties.Property, 0, EMemberPresence::AllowSparse, Binding.MemberIds, Binding.MemberSpecs }, {});
	GUE.Defaults.BindStatic(ParametricId, DefaultProp.Get());
	DefaultProperties.Emplace(DefaultProp.Release());
	MapBindings.Add(CacheKey, ParametricId);
	return ParametricId;
}

FDualStructId FFieldBindings::BindOptional(FInnerPropertyId Value)
{
	if (const FDualStructId* Cached = OptionalBindings.Find(Value.Id))
	{
		return *Cached;
	}

	// Todo: Ownership / memory leak
	FOptionalPropertyBinding& Binding = *new FOptionalPropertyBinding(Value);
	FDualStructId ParametricId = MakeParametricId(GIds.Properties.OptionalProperty, {&Value, 1});

	TUniquePtr<FOptionalProperty> DefaultProp(new FOptionalProperty(FFieldVariant{}, FName{}));
	DefaultProp->SetValueProperty(ConstructDefaultProperty(Value, DefaultProp.Get()));

	GUE.Customs.BindStruct(ParametricId, Binding,
		{ ParametricId, GIds.Properties.Property, 0, EMemberPresence::AllowSparse, Binding.MemberIds, Binding.MemberSpecs }, {});
	GUE.Defaults.BindStatic(ParametricId, DefaultProp.Get());
	DefaultProperties.Emplace(DefaultProp.Release());
	OptionalBindings.Add(Value.Id, ParametricId);
	return ParametricId;
}

FFieldBindings::FFieldBindings()
: NamedPropertyIds({
	{ "VerseFunctionProperty",		GIds.Properties.VerseFunctionProperty },
	{ "VerseDynamicProperty",		GIds.Properties.VerseDynamicProperty },
	{ "VerseClassProperty",			GIds.Properties.VerseClassProperty },
	{ "ReferenceProperty",			GIds.Properties.ReferenceProperty },		// Verse reference + FProperty*
	{ "VerseRuntimeTypeProperty",	GIds.Properties.Property },					// Adds no members to FProperty
	})
{}

FDualStructId FFieldBindings::Bind(const FField* Property)
{
	uint64 Flags = Property->GetCastFlags();
	if (HasAny<ParametricMask>(Flags))
	{
		if (HasAny<CASTFIELD_FEnumProperty>(Flags))
		{
			using namespace FEnumProperty_Private;
			const FEnumProperty* EnumProp = static_cast<const FEnumProperty*>(Property);
			return BindEnum(MakeInnerProperty(EnumProp->*_UnderlyingProp));
		}
		// All container properties can contain a parametric inner property (e.g an enum property)
		if (HasAny<CASTFIELD_FArrayProperty>(Flags))
		{
			const FArrayProperty* ArrayProp = static_cast<const FArrayProperty*>(Property);
			FDualStructId InnerId = Bind(ArrayProp->Inner);
			return BindArray(MakeInnerProperty(ArrayProp->Inner, InnerId));
		}
		if (HasAny<CASTFIELD_FSetProperty>(Flags))
		{
			const FSetProperty* SetProp = static_cast<const FSetProperty*>(Property);
			FDualStructId ElementId = Bind(SetProp->ElementProp);
			return BindSet(MakeInnerProperty(SetProp->ElementProp, ElementId));
		}
		if (HasAny<CASTFIELD_FMapProperty>(Flags))
		{
			const FMapProperty* MapProp = static_cast<const FMapProperty*>(Property);
			FDualStructId KeyId = Bind(MapProp->KeyProp);
			FDualStructId ValueId = Bind(MapProp->ValueProp);
			return BindMap(MakeInnerProperty(MapProp->KeyProp, KeyId), MakeInnerProperty(MapProp->ValueProp, ValueId));
		}
		checkSlow(HasAny<CASTFIELD_FOptionalProperty>(Flags));
		{
			const FOptionalProperty* OptProp = static_cast<const FOptionalProperty*>(Property);
			FDualStructId ValueId = Bind(OptProp->GetValueProperty());
			return BindOptional(MakeInnerProperty(OptProp->GetValueProperty(), ValueId));
		}
	}
	return GetPropertyClassBindId(Property);
}

FDualStructId FFieldBindings::Get(const FField* Property) const
{
	uint64 Flags = Property->GetCastFlags();
	if (!HasAny<ParametricMask>(Flags))
	{
		return GetPropertyClassBindId(Property);
	}

	const FDualStructId* Found = nullptr;
	if (HasAny<CASTFIELD_FEnumProperty>(Flags))
	{
		using namespace FEnumProperty_Private;
		Found = EnumBindings.Find(Get(static_cast<const FEnumProperty*>(Property)->*_UnderlyingProp));
	}
	else if (HasAny<CASTFIELD_FArrayProperty>(Flags))
	{
		Found = ArrayBindings.Find(Get(static_cast<const FArrayProperty*>(Property)->Inner));
	}
	else if (HasAny<CASTFIELD_FSetProperty>(Flags))
	{
		Found = SetBindings.Find(Get(static_cast<const FSetProperty*>(Property)->ElementProp));
	}
	else if (HasAny<CASTFIELD_FMapProperty>(Flags))
	{
		const FMapProperty* MapProp = static_cast<const FMapProperty*>(Property);
		Found = MapBindings.Find(MakeMapBindingKey(Get(MapProp->KeyProp), Get(MapProp->ValueProp)));
	}
	else
	{
		checkSlow(HasAny<CASTFIELD_FOptionalProperty>(Flags));
		Found = OptionalBindings.Find(Get(static_cast<const FOptionalProperty*>(Property)->GetValueProperty()));
	}
	checkf(Found, TEXT("'%s' has not been bound"), *Property->GetFullName());
	return *Found;
}

FDualStructId FFieldBindings::GetPropertyClassBindId(const FField* Property) const
{
	const FFieldClass* Class = Property->GetClass();
	if (Class->GetId() != 0)
	{
		return GetPrimitivePropertyBindId(Property);
	}

	const FDualStructId* Found = NamedPropertyIds.Find(Class->GetFName());
	checkf(Found, TEXT("'%s' has no property class binding"), *Property->GetFullName());
	return Found ? *Found : GIds.Properties.Property;
}

FDualStructId FFieldBindings::BindFromSchema(FDualStructId Id)
{
	NESS_ASSERT_WRITING();

	if (GUE.Customs.FindStruct(Id))
	{
		return Id;
	}

	const FType Type = GIds.Indexer.Resolve(Id);
	check(Type.Name.IsParametric());

	const FParametricTypeView ParametricType = GIds.Indexer.Resolve(Type.Name.AsParametric());
	check(ParametricType.Name);
	const TConstArrayView<FType> ParameterTypesView(ParametricType.GetParameters());
	const FDualStructId ContainerId(GIds.Indexer.IndexStruct({ Type.Scope, FTypenameId(ParametricType.Name.Get()) }));

	if (ContainerId == GIds.Properties.EnumProperty)
	{
		check(ParameterTypesView.Num() == 1);
		return BindEnum(MakeInnerProperty(ParameterTypesView[0]));
	}

	// All container properties can contain a parametric inner property (e.g an enum property).
	// The ParameterTypesView may be invalidated by the BindFromSchema/MakeParametricType calls.
	const TArray<FType, TInlineAllocator<2>> ParameterTypes(ParameterTypesView);
	for (FType Parameter : ParameterTypes)
	{
		BindFromSchema(FDualStructId(GIds.Indexer.IndexStruct(Parameter)));
	}

	if (ContainerId == GIds.Properties.ArrayProperty)
	{
		check(ParameterTypes.Num() == 1);
		return BindArray(MakeInnerProperty(ParameterTypes[0]));
	}
	if (ContainerId == GIds.Properties.SetProperty)
	{
		check(ParameterTypes.Num() == 1);
		return BindSet(MakeInnerProperty(ParameterTypes[0]));
	}
	if (ContainerId == GIds.Properties.MapProperty)
	{
		check(ParameterTypes.Num() == 2);
		return BindMap(MakeInnerProperty(ParameterTypes[0]), MakeInnerProperty(ParameterTypes[1]));
	}
	check(ContainerId == GIds.Properties.OptionalProperty);
	check(ParameterTypes.Num() == 1);
	return BindOptional(MakeInnerProperty(ParameterTypes[0]));
}

////////////////////////////////////////////////////////////////////////////////////////////////

FStructChildPropertyBinding::FStructChildPropertyBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Members[M::Class] = GIds.Structs.Name;
	Spec.Members[M::Property] = SpecDynamicStruct;
}

void FStructChildPropertyBinding::Save(FMemberBuilder& Dst, const FStructChildProperty& Src, const FStructChildProperty*, const FSaveContext& Ctx) const
{
	const FName ClassName = Src.Field->GetClass()->GetFName();
	Dst.AddStruct(MemberIds[M::Class], GIds.Structs.Name, SaveStruct(&ClassName, GIds.Structs.Name, Ctx));

	const FDualStructId Id = GUE.Factories->Fields.Get(Src.Field);
	Dst.AddStruct(MemberIds[M::Property], Id, SaveStruct(Src.Field, Id, Ctx));
}

void FStructChildPropertyBinding::Load(FStructChildProperty& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	check(Method == ECustomLoadMethod::Assign);
	FMemberLoader Members(Src);

	FName ClassName;
	LoadStruct(&ClassName, Members.GrabStruct());
	Dst.Field = FField::Construct(ClassName, Dst.Owner, FName());
	check(Dst.Field);
	LoadStruct(Dst.Field, Members.GrabStruct());
	check(!Members.HasMore());
}

FUserDefinedStructDefaultInstanceBinding::FUserDefinedStructDefaultInstanceBinding(TPropertySpecifier<NumMembers>& Spec)
{
	Spec.Members[M::DefaultStructInstance] = SpecDynamicStruct;
}

void FUserDefinedStructDefaultInstanceBinding::Save(FMemberBuilder& Dst, const UUserDefinedStruct& Src, const UUserDefinedStruct* Default, const FSaveContext& Ctx) const
{
	if (!ensure(Src.Status == UDSS_UpToDate))
	{
		return;
	}

	const uint8* DefaultInstance = Src.GetDefaultInstance();
	check(DefaultInstance);
	const FBindId StructId = Ctx.DynamicIds.GetStruct(&Src);
	Dst.AddStruct(MemberIds[M::DefaultStructInstance], StructId, SaveStruct(DefaultInstance, StructId, Ctx));
}

void FUserDefinedStructDefaultInstanceBinding::Load(UUserDefinedStruct& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	if (!ensure(Dst.Status == UDSS_UpToDate))
	{
		return;
	}

	using namespace UUserDefinedStruct_Private;
	check(Method == ECustomLoadMethod::Assign);
	FMemberLoader Members(Src);
	check(Members.PeekName() == MemberIds[M::DefaultStructInstance]);

	FUserStructOnScopeIgnoreDefaults& DefaultInstance = Dst.*_DefaultStructInstance;
	check(!DefaultInstance.IsValid());
	DefaultInstance.Recreate(&Dst);
	check(DefaultInstance.IsValid());
	LoadStruct(DefaultInstance.GetStructMemory(), Members.GrabStruct());
#if WITH_EDITOR
	// Ness loads the default instance by schema and never runs FProperty::SerializeItem, so the linker placeholder
	// registrations it makes on the spot (e.g. FObjectPropertyBase::SerializeItem) are missing. Walk the loaded
	// properties after the fact to register them, so placeholders get replaced when the deferred dependencies resolve.
	{
		uint8* StructData = DefaultInstance.GetStructMemory();
		FScopedPlaceholderRawContainerTracker TrackStruct(StructData);
		FBlueprintSupport::RegisterDeferredDependenciesInStruct(&Dst, StructData);
	}
#endif

	Dst.UpdateStructFlags();
#if WITH_EDITOR
	if (Dst.EditorData)
	{
		if (UUserDefinedStructEditorDataBase* UserDefinedStructEditorData = Cast<UUserDefinedStructEditorDataBase>(Dst.EditorData))
		{
			UserDefinedStructEditorData->ReinitializeDefaultInstance();
		}
	}
#endif
}

FClassDefaultInstanceBinding::FClassDefaultInstanceBinding(TPropertySpecifier<NumMembers>& Spec)
: ObjectPtrId(GIds.Structs.ObjectPtr)
{
	Spec.Members[M::ClassDefaultObject] = ObjectPtrId;
}

void FClassDefaultInstanceBinding::Save(FMemberBuilder& Dst, const UClass& Src, const UClass* Default, const FSaveContext& Ctx) const
{
	using namespace UClass_Private;
	Dst.AddStruct(MemberIds[M::ClassDefaultObject], ObjectPtrId, SaveStruct(&(Src.*_ClassDefaultObjectPrivate), ObjectPtrId, Ctx));
}

void FClassDefaultInstanceBinding::Load(UClass& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	check(Method == ECustomLoadMethod::Assign);
	FMemberLoader Members(Src);
	check(Members.PeekName() == MemberIds[M::ClassDefaultObject]);

	using namespace UClass_Private;
	LoadStruct(&(Dst.*_ClassDefaultObjectPrivate), Members.GrabStruct());
}

////////////////////////////////////////////////////////////////////////////////////////////////

FPropertyBagContainerTypesBinding::FPropertyBagContainerTypesBinding(TPropertySpecifier<1>& Spec)
: ContainerTypeEnumId(GIds.Indexer.IndexEnum({ GIds.Scopes.CoreUObject, GIds.Indexer.MakeTypename("EPropertyBagContainerType") }))
, MemberIds{FIds::IndexMember("Types")}
{
	Spec.Members[0] = DefaultRangeOf(Specify<EPropertyBagContainerType>(ContainerTypeEnumId));
}

void FPropertyBagContainerTypesBinding::Save(FMemberBuilder& Dst, const FPropertyBagContainerTypes& Src, const FPropertyBagContainerTypes* /*Default*/, const FSaveContext& Ctx) const
{
	// Saved even if empty, a struct without members isn't loaded
	Dst.AddRange(MemberIds[0], BuildEnumRange(Ctx.Scratch, ContainerTypeEnumId, MakeArrayView(Src.begin(), static_cast<int32>(Src.Num()))));
}

void FPropertyBagContainerTypesBinding::Load(FPropertyBagContainerTypes& Dst, FStructLoadView Src, ECustomLoadMethod) const
{
	Dst.Reset();

	FMemberLoader It(Src);
	if (It.HasMore())
	{
		check(It.PeekName() == MemberIds[0]);
		for (EPropertyBagContainerType Type : It.GrabRange().AsLeaves().As<EPropertyBagContainerType>())
		{
			Dst.Add(Type);
		}
	}
	check(!It.HasMore());
}

bool FPropertyBagContainerTypesBinding::Diff(const FPropertyBagContainerTypes& A, const FPropertyBagContainerTypes& B, const FBindContext&)
{
	return !(A == B);
}

FOptionalBindId GetStructDefaultInstanceId(const UStruct* Struct)
{
	if (Cast<UUserDefinedStruct>(Struct))
	{
		return GIds.Structs.UserDefinedStructDefaultInstance;
	}
	else if (Cast<UClass>(Struct))
	{
		return GIds.Structs.ClassDefaultInstance;
	}
	return NoId;
}

void CacheParametricProperties(const UStruct* Struct)
{
	NESS_ASSERT_WRITING();

	// Only parametric FProperty schemas (e.g. ArrayProperty<BoolProperty>) are bound on demand, the rest at startup
	for (const FField* Child = Struct->ChildProperties; Child; Child = Child->Next)
	{
		GUE.Factories->Fields.Bind(Child);
	}
}

} // namespace Ness::UE

////////////////////////////////////////////////////////////////////////////////////////////////
