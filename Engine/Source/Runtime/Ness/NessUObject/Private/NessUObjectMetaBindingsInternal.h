// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessStringUtil.h"
#include "NessUObjectMacrosInternal.h"
#include "NessUObjectRuntime.h"
#include "StructUtils/PropertyBag.h"
#include "UObject/Class.h"
#include "UObject/VerseClassProperty.h"
#include "UObject/VerseStringProperty.h"
#include "VerseVM/LegacyFunctionProperty.h"

class FFieldPathProperty;
class UUserDefinedStruct;

////////////////////////////////////////////////////////////////////////////////////////////////

NESS_REFLECT_STRUCT(, FImplementedInterface, void, Class, PointerOffset, bImplementedByK2);

NESS_REFLECT_FLAG_ENUM(, EClassFlags, 
	CLASS_None,
	CLASS_Abstract,
	CLASS_DefaultConfig,
	CLASS_Config,
	CLASS_Transient,
	CLASS_Optional,
	CLASS_HasSerializer,
	CLASS_ProjectUserConfig,
	CLASS_Native,
	CLASS_Partial,
	CLASS_NotPlaceable,
	CLASS_PerObjectConfig,
	CLASS_ReplicationDataIsSetUp,
	CLASS_EditInlineNew,
	CLASS_CollapseCategories,
	CLASS_Interface,
	CLASS_PerPlatformConfig,
	CLASS_Const,
	CLASS_NeedsDeferredDependencyLoading,
	CLASS_CompiledFromBlueprint,
	CLASS_MinimalAPI,
	CLASS_RequiredAPI,
	CLASS_DefaultToInstanced,
	CLASS_TokenStreamAssembled,
	CLASS_HasInstancedReference,
	CLASS_Hidden,
	CLASS_Deprecated,
	CLASS_HideDropDown,
	CLASS_GlobalUserConfig,
	CLASS_Intrinsic,
	CLASS_Constructed,
	CLASS_ConfigDoNotCheckDefaults,
	CLASS_NewerVersionExists
);

NESS_REFLECT_FLAG_ENUM(, EFunctionFlags, 
	FUNC_None,
	FUNC_Final,
	FUNC_RequiredAPI,
	FUNC_BlueprintAuthorityOnly,
	FUNC_BlueprintCosmetic,
	FUNC_Net,
	FUNC_NetReliable,
	FUNC_NetRequest,
	FUNC_Exec,
	FUNC_Native,
	FUNC_Event,
	FUNC_NetResponse,
	FUNC_Static,
	FUNC_NetMulticast,
	FUNC_UbergraphFunction,
	FUNC_MulticastDelegate,
	FUNC_Public,
	FUNC_Private,
	FUNC_Protected,
	FUNC_Delegate,
	FUNC_NetServer,
	FUNC_HasOutParms,
	FUNC_HasDefaults,
	FUNC_NetClient,
	FUNC_DLLImport,
	FUNC_BlueprintCallable,
	FUNC_BlueprintEvent,
	FUNC_BlueprintPure,
	FUNC_EditorOnly,
	FUNC_Const,
	FUNC_NetValidate
);

NESS_REFLECT_FLAG_ENUM(, EStructFlags, 
	STRUCT_NoFlags,
	STRUCT_Native,
	STRUCT_IdenticalNative,
	STRUCT_HasInstancedReference,
	STRUCT_NoExport,
	STRUCT_Atomic,
	STRUCT_Immutable,
	STRUCT_AddStructReferencedObjects,
	STRUCT_RequiredAPI,
	STRUCT_NetSerializeNative,
	STRUCT_SerializeNative,
	STRUCT_CopyNative,
	STRUCT_IsPlainOldData,
	STRUCT_NoDestructor,
	STRUCT_ZeroConstructor,
	STRUCT_ExportTextItemNative,
	STRUCT_ImportTextItemNative,
	STRUCT_PostSerializeNative,
	STRUCT_SerializeFromMismatchedTag,
	STRUCT_NetDeltaSerializeNative,
	STRUCT_PostScriptConstruct,
	STRUCT_NetSharedSerialization,
	STRUCT_Trashed,
	STRUCT_NewerVersionExists,
	STRUCT_CanEditChange,
	STRUCT_Visitor,
	STRUCT_PostLoad
);

NESS_REFLECT_FLAG_ENUM(, EPropertyFlags, 
	CPF_None,
	CPF_Edit,
	CPF_ConstParm,
	CPF_BlueprintVisible,
	CPF_ExportObject,
	CPF_BlueprintReadOnly,
	CPF_Net,
	CPF_EditFixedSize,
	CPF_Parm,
	CPF_OutParm,
	CPF_ZeroConstructor,
	CPF_ReturnParm,
	CPF_DisableEditOnTemplate,
	CPF_NonNullable,
	CPF_Transient,
	CPF_Config,
	CPF_RequiredParm,
	CPF_DisableEditOnInstance,
	CPF_EditConst,
	CPF_GlobalConfig,
	CPF_InstancedReference,
	CPF_ExperimentalExternalObjects,
	CPF_DuplicateTransient,
	CPF_GroupedRepNotify,
	CPF_SaveGame,
	CPF_NoClear,
	CPF_Virtual,
	CPF_ReferenceParm,
	CPF_BlueprintAssignable,
	CPF_Deprecated,
	CPF_IsPlainOldData,
	CPF_RepSkip,
	CPF_RepNotify,
	CPF_Interp,
	CPF_NonTransactional,
	CPF_EditorOnly,
	CPF_NoDestructor,
	CPF_VerseOnly,
	CPF_AutoWeak,
	CPF_ContainsInstancedReference,
	CPF_AssetRegistrySearchable,
	CPF_SimpleDisplay,
	CPF_AdvancedDisplay,
	CPF_Protected,
	CPF_BlueprintCallable,
	CPF_BlueprintAuthorityOnly,
	CPF_TextExportTransient,
	CPF_NonPIEDuplicateTransient,
	CPF_ExposeOnSpawn,
	CPF_PersistentInstance,
	CPF_UObjectWrapper,
	CPF_HasGetValueTypeHash,
	CPF_NativeAccessSpecifierPublic,
	CPF_NativeAccessSpecifierProtected,
	CPF_NativeAccessSpecifierPrivate,
	CPF_SkipSerialization,
	CPF_TObjectPtr,
	CPF_ExperimentalOverridableLogic,
	CPF_ExperimentalAlwaysOverriden,
	CPF_ExperimentalNeverOverriden,
	CPF_AllowSelfReference,
	CPF_ForcePostConstructLink
);

NESS_REFLECT_ENUM(UEnum, ECppForm, 
	Regular, 
	Namespaced, 
	EnumClass
);

NESS_REFLECT_ENUM(UEnum, EUnderlyingType,
	int8, 
	int16, 
	int32, 
	int64, 
	uint8, 
	uint16, 
	uint32, 
	uint64
);

namespace Ness
{
struct FTypedRange;
template <typename T> struct TTypename;
inline FScopeId GetUEModule(TTypename<EClassFlags>)				{ return Ness::UE::GIds.Scopes.CoreUObject; }
inline FScopeId GetUEModule(TTypename<EFunctionFlags>)			{ return Ness::UE::GIds.Scopes.CoreUObject; }
inline FScopeId GetUEModule(TTypename<EStructFlags>)			{ return Ness::UE::GIds.Scopes.CoreUObject; }
inline FScopeId GetUEModule(TTypename<EPropertyFlags>)			{ return Ness::UE::GIds.Scopes.CoreUObject; }
inline FScopeId GetUEModule(TTypename<UEnum::ECppForm>)			{ return Ness::UE::FIds::IndexNested(UEnum::StaticClass()); }
inline FScopeId GetUEModule(TTypename<UEnum::EUnderlyingType>)	{ return Ness::UE::FIds::IndexNested(UEnum::StaticClass()); }
} // namespace Ness

namespace Ness::UE
{

FOptionalBindId		GetStructDefaultInstanceId(const UStruct* Struct);
void				CacheParametricProperties(const UStruct* Struct);

////////////////////////////////////////////////////////////////////////////////////////////////
// Native FProperty meta bindings
// Using pointer diff for comparison since instances are expected to be unique
// Todo: Revisit pointer diffs when optimizing delta-serialization for meta bindings, depends on new SaveMemberDelta api

struct FPropertyBinding : ICustomBinding
{
#if WITH_METADATA
	UE_CUSTOM_BIND_MEMBERS(FProperty,
		NamePrivate, ArrayDim, ElementSize, PropertyFlags, RepIndex, BlueprintReplicationCondition, MetaDataMap);
#else
	UE_CUSTOM_BIND_MEMBERS(FProperty,
		NamePrivate, ArrayDim, ElementSize, PropertyFlags, RepIndex, BlueprintReplicationCondition);
#endif
	FPropertyBinding(TPropertySpecifier<NumMembers>& Spec);

	const FEnumId PropertyFlagsId;
	const FEnumId LifetimeConditionId;
#if WITH_METADATA
	const TMapRangeSerializer<FName, FString> MetaDataMapSerializer;
#endif

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FBoolPropertyBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FBoolProperty, FieldSize, ByteOffset, ByteMask, FieldMask);
	FBoolPropertyBinding(TPropertySpecifier<NumMembers>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FStructPropertyBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FStructProperty, Struct);
	FStructPropertyBinding(TPropertySpecifier<NumMembers>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FClassPropertyBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FClassProperty, MetaClass);
	FClassPropertyBinding(TPropertySpecifier<NumMembers>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FInterfacePropertyBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FInterfaceProperty, InterfaceClass);
	FInterfacePropertyBinding(TPropertySpecifier<NumMembers>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FObjectPropertyBaseBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FObjectPropertyBase, PropertyClass);
	FObjectPropertyBaseBinding(TPropertySpecifier<NumMembers>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FSoftClassPropertyBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FSoftClassProperty, MetaClass);
	FSoftClassPropertyBinding(TPropertySpecifier<NumMembers>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FFieldPathPropertyBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FFieldPathProperty, PropertyClass);
	FFieldPathPropertyBinding(TPropertySpecifier<NumMembers>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FDelegatePropertyBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FDelegateProperty, SignatureFunction);
	FDelegatePropertyBinding(TPropertySpecifier<NumMembers>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FMulticastDelegatePropertyBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FMulticastDelegateProperty, SignatureFunction);
	FMulticastDelegatePropertyBinding(TPropertySpecifier<NumMembers>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FVerseStringPropertyBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FVerseStringProperty, InnerClass, Inner);
	FVerseStringPropertyBinding(TPropertySpecifier<NumMembers>& Spec);
	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FVerseFunctionPropertyBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FVerseFunctionProperty, SignatureFunction);
	FVerseFunctionPropertyBinding(TPropertySpecifier<NumMembers>& Spec);
	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FVerseClassPropertyBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FVerseClassProperty, bRequiresConcrete, bRequiresCastable);
	FVerseClassPropertyBinding(TPropertySpecifier<NumMembers>& Spec);
	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FInnerPropertyId
{
	FName Name;			// For construction via FField::Construct
	FDualStructId Id;	// For saving and loading
};

struct FArrayPropertyBinding final : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FArrayProperty, Inner);
	explicit FArrayPropertyBinding(FInnerPropertyId InInner);

	const FInnerPropertyId Inner;
	const TStaticArray<FMemberSpec, NumMembers> MemberSpecs;

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override;
	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override;
	virtual bool DiffCustom(const void* A, const void* B, const FBindContext& Ctx) const override { return A != B; }
};

struct FSetPropertyBinding final : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FSetProperty, Element);
	explicit FSetPropertyBinding(FInnerPropertyId InElement);

	const FInnerPropertyId Element;
	const TStaticArray<FMemberSpec, NumMembers> MemberSpecs;

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override;
	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override;
	virtual bool DiffCustom(const void* A, const void* B, const FBindContext& Ctx) const override { return A != B; }
};

struct FMapPropertyBinding final : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FMapProperty, Key, Value);
	FMapPropertyBinding(FInnerPropertyId InKey, FInnerPropertyId InValue);

	const FInnerPropertyId Key;
	const FInnerPropertyId Value;
	const TStaticArray<FMemberSpec, NumMembers> MemberSpecs;

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override;
	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override;
	virtual bool DiffCustom(const void* A, const void* B, const FBindContext& Ctx) const override { return A != B; }
};

struct FOptionalPropertyBinding final : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FOptionalProperty, Value);
	explicit FOptionalPropertyBinding(FInnerPropertyId InValue);

	const FInnerPropertyId Value;
	const TStaticArray<FMemberSpec, NumMembers> MemberSpecs;

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override;
	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override;
	virtual bool DiffCustom(const void* A, const void* B, const FBindContext& Ctx) const override { return A != B; }
};

struct FBytePropertyBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FByteProperty, Enum);
	FBytePropertyBinding(TPropertySpecifier<NumMembers>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FEnumPropertyBinding final : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FEnumProperty, Underlying, Enum);
	explicit FEnumPropertyBinding(FInnerPropertyId InUnderlying);

	const FInnerPropertyId Underlying;
	const TStaticArray<FMemberSpec, NumMembers> MemberSpecs;

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override;
	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override;
	virtual bool DiffCustom(const void* A, const void* B, const FBindContext& Ctx) const override { return A != B; }
};

////////////////////////////////////////////////////////////////////////////////////////////////
// Native UField meta bindings
struct UEnumBinding : ICustomBinding
{
	using ECppForm = UEnum::ECppForm;
	using EUnderlyingType = UEnum::EUnderlyingType;

	UE_CUSTOM_BIND_MEMBERS(UEnum, Names, CppForm, UnderlyingType);

	const TMemberSerializer<TArray<TPair<FName, int64>>> NamesSerializer;
	const FEnumId CppFormId;
	const FEnumId UnderlyingTypeId;

	UEnumBinding(TPropertySpecifier<NumMembers>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

// Ness representation of a linked list entry in UStruct::ChildProperties
struct FStructChildProperty
{
	UStruct*	Owner = nullptr; // loading only, used with the saved FName to construct the Field to load the payload into
	FField*		Field = nullptr; // saved and loaded as the FName of the property type and a dynamically typed property payload
};

struct FStructChildPropertyBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(FStructChildProperty, Class, Property);
	FStructChildPropertyBinding(TPropertySpecifier<NumMembers>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return A.Field != B.Field; }
};

struct UStructBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(UStruct, SuperStruct, Children, ChildProperties);
	UStructBinding(TPropertySpecifier<NumMembers>& Spec);

	const FDualStructId StructChildPropertyId;

	static FTypedRange SaveChildrenStatic(FBindId Id, const UField* Children, const FSaveContext& Ctx);
	static FTypedRange SaveChildPropertiesStatic(FBindId Id, FField* ChildProperties, const FSaveContext& Ctx);
	static void LoadChildrenStatic(TObjectPtr<UField>& Children, FStructRangeLoadView Src);
	static void LoadChildPropertiesStatic(UStruct& Dst, FStructRangeLoadView Src);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct UClassBinding : ICustomBinding
{
#if WITH_EDITORONLY_DATA
	UE_CUSTOM_BIND_MEMBERS(UClass, ClassFlags, ClassWithin, ClassConfigName, ClassGeneratedBy, Interfaces);
#else
	UE_CUSTOM_BIND_MEMBERS(UClass, ClassFlags, ClassWithin, ClassConfigName, Interfaces);
#endif
	UClassBinding(TPropertySpecifier<NumMembers>& Spec);

	const FEnumId ClassFlagsId;
	const FDualStructId ImplementedInterfaceId;

	static FTypedRange SaveInterfacesStatic(FBindId Id, TConstArrayView<FImplementedInterface> Interfaces, const FSaveContext& Ctx);
	static void LoadInterfacesStatic(TArray<FImplementedInterface>& Interfaces, FStructRangeLoadView Src);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct UFunctionBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(UFunction, FunctionFlags, EventGraphFunction, EventGraphCallOffset);
	UFunctionBinding(TPropertySpecifier<NumMembers>& Spec);

	const FEnumId FunctionFlagsId;

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct UScriptStructBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(UScriptStruct, StructFlags);
	UScriptStructBinding(TPropertySpecifier<NumMembers>& Spec);

	const FEnumId StructFlagsId;

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext& Ctx) { return &A != &B; }
};

struct FPropertyBagMeta
{
	FPropertyBagMeta() = default;
	FPropertyBagMeta(const UPropertyBag* InPropertyBag)
		: Descs(InPropertyBag->GetPropertyDescs()) {}
	TArray<FPropertyBagPropertyDesc>	Descs;
};

NESS_REFLECT_STRUCT(Ness::UE, FPropertyBagMeta, void, Descs);

struct FPropertyBagContainerTypesBinding : ICustomBinding
{
	using Type = FPropertyBagContainerTypes;
	const FEnumId ContainerTypeEnumId;
	const FMemberId MemberIds[1];

	FPropertyBagContainerTypesBinding(TPropertySpecifier<1>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext&) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext&);
};

// Shared by every UUserDefinedStruct, the default instance is saved as a dynamic struct member
struct FUserDefinedStructDefaultInstanceBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(UUserDefinedStruct, DefaultStructInstance);
	FUserDefinedStructDefaultInstanceBinding(TPropertySpecifier<NumMembers>& Spec);

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext&) { return &A != &B; }
};

// Shared by every UClass, the default instance is saved as a reference to the class default object
struct FClassDefaultInstanceBinding : ICustomBinding
{
	UE_CUSTOM_BIND_MEMBERS(UClass, ClassDefaultObject);
	FClassDefaultInstanceBinding(TPropertySpecifier<NumMembers>& Spec);

	const FDualStructId ObjectPtrId;

	void		Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const;
	void		Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool	Diff(const Type& A, const Type& B, const FBindContext&) { return &A != &B; }
};

////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace Ness::UE
namespace Ness
{
// custom UField meta bindings
template<> struct TCustomBind<UStruct> { using Type = Ness::UE::UStructBinding; };
template<> struct TCustomBind<UClass> { using Type = Ness::UE::UClassBinding; };
template<> struct TCustomBind<UFunction> { using Type = Ness::UE::UFunctionBinding; };
template<> struct TCustomBind<UScriptStruct> { using Type = Ness::UE::UScriptStructBinding; };
template<> struct TCustomBind<UEnum> { using Type = Ness::UE::UEnumBinding; };
template<> struct TCustomBind<FPropertyBagContainerTypes> { using Type = Ness::UE::FPropertyBagContainerTypesBinding; };

template<> struct TOccupancyOf<FImplementedInterface> : FRequireAll {};
inline FScopeId GetUEModule(TTypename<FImplementedInterface>) { return Ness::UE::GIds.Scopes.CoreUObject; }
template<> struct TTypename<Ness::UE::FStructChildProperty> { inline static constexpr std::string_view DeclName = "StructChildProperty"; };
template<> struct TOccupancyOf<Ness::UE::FStructChildProperty> : FRequireAll {};
inline FScopeId GetUEModule(TTypename<Ness::UE::FStructChildProperty>) { return Ness::UE::GIds.Scopes.CoreUObject; }
}
