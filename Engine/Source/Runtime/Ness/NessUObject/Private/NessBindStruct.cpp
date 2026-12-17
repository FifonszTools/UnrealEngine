// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindStruct.h"

#include "NessBindArray.h"
#include "NessBindEnum.h"
#include "NessBindOverridableContainer.h"
#include "NessCastUE.h"
#include "NessLog.h"
#include "NessPropertyBindingFactories.h" // GUE.Factories
#include "NessThreadCheck.h"
#include "NessUObjectDynamicIdsInternal.h"
#include "NessUObjectGlobals.h"
#include "NessVisitMember.h"
#include "Algo/AnyOf.h"
#include "Logging/StructuredLog.h"
#include "UObject/Class.h"
#include "UObject/EnumProperty.h"
#include "UObject/Object.h"
#include "UObject/Package.h"
#include "UObject/PropertyOptional.h"
#include "UObject/UnrealType.h"
#if WITH_VERSE_VM
#include "UObject/VerseStringProperty.h"
#include "UObject/VerseValueProperty.h"
#endif

namespace Ness::UE
{

///////////////////////////////////////////////////////////////////////////////
static std::atomic<uint32> GSchemaBindGeneration = 0;

void NoteSchemaBound()
{
	GSchemaBindGeneration.fetch_add(1, std::memory_order_release);
}

uint32 GetSchemaBindGeneration()
{
	return GSchemaBindGeneration.load(std::memory_order_acquire);
}

////////////////////////////////////////////////////////////////////////////////////////////////
// Selection and policy helpers

static const UStruct* FindNearestStructToBind(const UStruct* Struct);

bool ShouldBind(const FProperty* Property)
{
	if (Property->PropertyFlags & (CPF_Transient | CPF_SkipSerialization | CPF_Deprecated))
	{
		return false;
	}

	// Direct members of structs with no serializable state can safely be excluded from the schema
	// as an optimization. For TPS compliance such an exclusion is not applicable for container properties.
	if (HasAny<CASTFIELD_FStructProperty>(Property->GetCastFlags()))
	{
		return !!FindNearestStructToBind(static_cast<const FStructProperty*>(Property)->Struct);
	}

	return true;
}

// Helper to enable serializing empty UObject and UScriptStructs as their super class.
//
// E.g. FVector_NetQuantize10 is a pure runtime abstraction serialized as FVector.
//		FAttenuationSubmixSendSettings is just a FSoundSubmixSendInfoBase but has a different
//		default constructor that matters in sparse delta serialization.
//		UObjects are never instantiated during serialization so can be safely simplified.
//
// This heuristic might need more tuning
static bool ShouldBindAsSelf(const UStruct* Struct)
{
	for (const FField* Field = Struct->ChildProperties; Field; Field = Field->Next)
	{
		checkSlow(Field->IsA<FProperty>());
		if (ShouldBind(static_cast<const FProperty*>(Field)))
		{
			return true;
		}
	}

	if (const UScriptStruct* ScriptStruct = Cast<const UScriptStruct>(Struct))
	{
		if (ScriptStruct->StructFlags & STRUCT_SerializeNative)
		{
			return true;
		}
		if (!(ScriptStruct->StructFlags & STRUCT_ZeroConstructor))
		{
			return true;
		}
	}

	if (Struct->HasAnyCastFlags(CASTCLASS_UClass) && HasSerializer(static_cast<const UClass*>(Struct)))
	{
		return true;
	}

	return false;
}

static const UStruct* FindNearestStructToBind(const UStruct* Struct)
{
	for (const UStruct* It = Struct; It; It = It->GetInheritanceSuper())
	{
		if (ShouldBindAsSelf(It))
		{
			return It;
		}
	}
	return nullptr;
}

// Nearest struct in InStruct's super chain (self included) with bindable content, or InStruct itself when the whole chain is empty
static const UScriptStruct* GetEffectiveStruct(const UScriptStruct* InStruct)
{
	const UStruct* Found = FindNearestStructToBind(InStruct);
	return static_cast<const UScriptStruct*>(Found ? Found : InStruct);
}

const UClass* FindEffectiveClass(const UClass* InClass)
{
	// Duplicate the ShouldBindStructSchema class filter that is currently not part of the inner ShouldBindAsSelf heuristic
	if (InClass && !InClass->HasAnyClassFlags(CLASS_NewerVersionExists))
	{
		return static_cast<const UClass*>(FindNearestStructToBind(InClass));
	}
	return nullptr;
}

static const UStruct* GetSuperToBind(const UStruct* Struct)
{
	return FindNearestStructToBind(Struct->GetInheritanceSuper());
}

// Should this UStruct have a struct schema?
// This heuristic might need more tuning
static bool ShouldBindStructSchema(const UStruct* Struct)
{
	if (Struct->HasAnyCastFlags(CASTCLASS_UFunction))
	{
		// Never bind UFunctions, they just happen to derive from UStruct and have no persisted object instances (exports).
		// Note: Data defined functions are saved and loaded as objects (exports) of the native UFunction class.
		return false;
	}
	if (Struct->HasAnyCastFlags(CASTCLASS_UClass))
	{
		const UClass* Class = static_cast<const UClass*>(Struct);
		// Never bind REINST_/TRASHCLASS_ classes retired by blueprint recompilation
		if (Class->HasAnyClassFlags(CLASS_NewerVersionExists))
		{
			return false;
		}
		// Never bind empty native classes
		if (Class->HasAnyClassFlags(CLASS_Native))
		{
			return ShouldBindAsSelf(Struct);
		}
		// Always bind all data defined classes
		return true;
	}
	// Always bind all UScriptStructs, including empty ones.
	// Unlike classes, they may be referenced, saved and used in numerous ways like in
	// typed containers or in custom bound dynamic struct members, see e.g. FInstancedStructBinding
	check(Struct->HasAnyCastFlags(CASTCLASS_UScriptStruct));

	// todo: find out if we need to support > 16 alignment (currently struct defaults are aligned to 16)
	// see /Script/TedsQueryStack.ScratchArrayTestOverAligned
	const UScriptStruct::ICppStructOps* Ops = static_cast<const UScriptStruct*>(Struct)->GetCppStructOps();
	if (Ops && Ops->GetAlignment() > 16)
	{
		UE_LOGFMT(LogNessUObject, Warning, " {Struct} not bound (alignment {Align} > {MaxAlign})", Struct->GetPathName(), Ops->GetAlignment(), 16);
		return false;
	}

	return true;
}

static bool IsUnsupported(const UStruct* Struct)
{
	if (!Struct->HasAnyCastFlags(CASTCLASS_UScriptStruct))
	{
		// todo: eventually we need something for UClass with custom serializer
		// FExportClassifier makes sure their legacy serializer runs on load
		return false;
	}

	const UScriptStruct* ScriptStruct = static_cast<const UScriptStruct*>(Struct);
	const UScriptStruct::ICppStructOps* CppStructOps = ScriptStruct->GetCppStructOps();

	return CppStructOps && !CppStructOps->IsNessCompatible();
}

bool HasSerializer(const UClass* Class)
{
	return Class->HasAnyClassFlags(CLASS_HasSerializer);
}

bool HasNessCompatibleSerializer(const UClass* Class)
{
#if WITH_EDITOR
	const ICppClassTypeInfo* TypeInfo = Class->GetCppTypeInfo();
	return TypeInfo && TypeInfo->HasNessCompatibleSerializer();
#else
	return false;
#endif
}

static EMemberPresence GetOccupancy(const UStruct* Struct)
{
	if (Struct->HasAnyCastFlags(CASTCLASS_UScriptStruct))
	{
		EStructFlags Flags = static_cast<const UScriptStruct*>(Struct)->StructFlags;
		return (Flags & (STRUCT_Immutable | STRUCT_Atomic)) ? EMemberPresence::RequireAll : EMemberPresence::AllowSparse;
	}
	return EMemberPresence::AllowSparse;
}

template<typename MemberVisitor>
static void VisitDirectMembers(const UStruct* Struct, MemberVisitor& VisitMember)
{
	for (FProperty* It = Struct->PropertyLink; It && It->GetOwner<UStruct>() == Struct; It = It->PropertyLinkNext)
	{
		if (ShouldBind(It))
		{
			VisitMember(It);
		}
	}
}

template<typename MemberVisitor>
static void VisitFlattenedSupers(const UStruct* InSuperStruct, MemberVisitor& VisitMember)
{
	if (const UStruct* SuperStruct = GetSuperToBind(InSuperStruct))
	{
		VisitFlattenedSupers(SuperStruct, VisitMember);
	}
	VisitDirectMembers(InSuperStruct, VisitMember);
}

template<typename SuperVisitor, typename MemberVisitor>
static void VisitMembersToBind(const UStruct* Struct, bool bDense, SuperVisitor&& VisitSuper, MemberVisitor&& VisitMember)
{
	if (const UStruct* SuperStruct = GetSuperToBind(Struct))
	{
		if (bDense)
		{
			VisitFlattenedSupers(SuperStruct, VisitMember);
		}
		else
		{
			VisitSuper(SuperStruct);
		}
	}
	VisitDirectMembers(Struct, VisitMember);
}

static void CheckLinked(const UStruct* Struct)
{
#if DO_CHECK
	checkf(Struct->DebugIsPropertyChainReady() || Struct->GetPackage() == GetTransientPackage(),
		TEXT("Non-transient struct '%s' has not been linked"), *Struct->GetFullName());
#endif
}

////////////////////////////////////////////////////////////////////////////////////////////////
// Property binder

struct FIndexedEnum
{
	FEnumId			Id;
	const UEnum*	Enum;
	friend bool operator==(FIndexedEnum, FIndexedEnum) = default;
	friend uint32 GetTypeHash(FIndexedEnum In) { return GetTypeHash(In.Id); }
};

class FStructSchemaBinder
{
public:
	void					Request(FIndexedStruct Request);
	TArray<FIndexedStruct>	BindSchemas();

private:
	void					RequestDependencies(FIndexedStruct Request);
	void					RequestDependencies(const UStruct* Owner, const FProperty* Property);
	void					RequestDependency(const UStruct* Owner, const UStruct* Struct);
	void					RequestDependency(const UStruct* Owner, const UEnum* Enum);
	void					PrepareDataDefinedBinds();
	bool					Bind(FIndexedStruct Request);

	TSet<FIndexedEnum, DefaultKeyFuncs<FIndexedEnum>, TInlineSetAllocator<16>>		EnumRequests;
	TSet<FIndexedStruct, DefaultKeyFuncs<FIndexedStruct>, TInlineSetAllocator<16>>	StructRequests;
	bool																			bNativeBatch = false;
};

static FBindId FlagsToCommonBindId(uint64 MaskedCastFlags)
{
	switch (MaskedCastFlags)
	{
		case CASTFIELD_FNameProperty:								return GIds.Structs.Name;
		case CASTFIELD_FClassProperty | CASTFIELD_FObjectProperty:	return GIds.Structs.ClassPtr;
		case CASTFIELD_FObjectProperty:								return GIds.Structs.ObjectPtr;
		case CASTFIELD_FWeakObjectProperty:							return GIds.Structs.WeakObjectPtr;
		case CASTFIELD_FSoftObjectProperty:							return GIds.Structs.SoftObjectPtr;
		case CASTFIELD_FLazyObjectProperty:							return GIds.Structs.LazyObjectPtr;
		case CASTFIELD_FDelegateProperty:							return GIds.Structs.Delegate;
		case CASTFIELD_FMulticastInlineDelegateProperty:			return GIds.Structs.MulticastInlineDelegate;
		case CASTFIELD_FTextProperty:								return GIds.Structs.Text;
		case CASTFIELD_FFieldPathProperty:							return GIds.Structs.FieldPath;
		default:													break; // error
	}

	check(MaskedCastFlags); // @pre violated
	check((MaskedCastFlags & CommonStructMask) == MaskedCastFlags); // @pre violated
	checkf(FMath::CountBits64(MaskedCastFlags) == 1, TEXT("Masked CASTCLASS flags %llx match more than one common property type"), MaskedCastFlags);
	check(false); // Mismatch between this function and CommonStructMask
	return {};
}

////////////////////////////////////////////////////////////////////////////////////////////////

static EMemberFlags ToMemberFlags(EPropertyFlags In)
{
	EMemberFlags Out = EMemberFlags::None;
	Out |= EnumHasAnyFlags(In, CPF_Transient)					? EMemberFlags::Transient					: EMemberFlags::None;
	Out |= EnumHasAnyFlags(In, CPF_DuplicateTransient)			? EMemberFlags::DuplicateTransient			: EMemberFlags::None;
	Out |= EnumHasAnyFlags(In, CPF_NonPIEDuplicateTransient)	? EMemberFlags::NonPIEDuplicateTransient	: EMemberFlags::None;
	Out |= EnumHasAnyFlags(In, CPF_NonTransactional)			? EMemberFlags::NonTransactional			: EMemberFlags::None;
	Out |= EnumHasAnyFlags(In, CPF_EditorOnly)					? EMemberFlags::EditorOnly					: EMemberFlags::None;
	Out |= EnumHasAnyFlags(In, CPF_SaveGame)					? EMemberFlags::SaveGame					: EMemberFlags::None;
	Out |= EnumHasAnyFlags(In, CPF_ExperimentalNeverOverriden)	? EMemberFlags::NeverOverriden				: EMemberFlags::None;
	Out |= EnumHasAnyFlags(In, CPF_ExperimentalAlwaysOverriden)	? EMemberFlags::AlwaysOverriden				: EMemberFlags::None;
	return Out;
}

////////////////////////////////////////////////////////////////////////////////////////////////

class FPropertyBinder
{
public:
	explicit FPropertyBinder(FIndexedStruct InOwner)
	: Owner(InOwner)
	, Occupancy(GetOccupancy(InOwner.Struct))
	{}

	void											BindAllMembers();
	void											Interlace(TConstArrayView<FAuxMember> Members);
	TConstArrayView<FMemberBinding>					GetMembers() const { return Members; }
	TConstArrayView<FIndexedEnum>					GetEnumDependencies() const { return EnumDependencies; }
	TConstArrayView<FIndexedStruct>					GetStructDependencies() const { return StructDependencies; }

	FStructDeclarationPtr							Declare() const;

private:
	void											BindSuper(const UStruct* SuperStruct);
	void											BindMember(FProperty* Property);

	// Only true for noexport UScriptStruct with STRUCT_Immutable | STRUCT_Atomic flags
	bool											IsDense() const { return Occupancy == EMemberPresence::RequireAll; }

	const FIndexedStruct							Owner;
	FOptionalDeclId									Super;
	TOptional<FScopeId>								OwnerScope;
	const EMemberPresence							Occupancy;
	TArray<FIndexedEnum, TInlineAllocator<16>>		EnumDependencies;
	TArray<FIndexedStruct, TInlineAllocator<16>>	StructDependencies;
	TArray<FMemberId, TInlineAllocator<64>>			Names;
	TArray<FMemberBinding, TInlineAllocator<64>>	Members;
	TArray<FMemberSpec, TInlineAllocator<64>>		Specs;
	TArray<EMemberFlags, TInlineAllocator<64>>		MemberFlags;

	// BPVM only?
	const FName										VerseFunctionProperty{"VerseFunctionProperty"};
	const FName										VerseDynamicProperty{"VerseDynamicProperty"};
	const FName										ReferenceProperty{"ReferenceProperty"}; // Verse reference + FProperty*

	static FMemberBinding Todo(FProperty* Property)
	{
		return FMemberBinding(Property->GetOffset_ForInternal());
	}

	FScopeId GetOwnerScope()
	{
		if (!OwnerScope)
		{
			FType OwnerType = GIds.Indexer.Resolve(Owner.Id);
			OwnerScope = GIds.Indexer.NestFlatScope(OwnerType.Scope, {OwnerType.Name.AsConcrete().Id});
		}

		return OwnerScope.GetValue();
	}

	inline FBindId IndexDependency(const UStruct* Struct)
	{
		const FBindId Id = GIds.Indexer.IndexBindId(IndexType(Struct));
		if (!Struct->IsNative())
		{
			checkf(!Owner.Struct->IsNative(), TEXT("Native '%s' references data-defined struct '%s'"), *GIds.Debug.Print(Owner.Id), *Struct->GetPathName());
			StructDependencies.Add({ Id, Struct });
		}
		return Id;
	}

	inline FEnumId IndexDependency(const UEnum* Enum)
	{
		const FEnumId Id = GIds.Indexer.IndexEnum(IndexType(Enum));
		if (!Enum->IsNative())
		{
			checkf(!Owner.Struct->IsNative(), TEXT("Native '%s' references data-defined enum '%s'"), *GIds.Debug.Print(Owner.Id), *Enum->GetPathName());
			EnumDependencies.Add({ Id, Enum });
		}
		return Id;
	}

	inline FMemberBinding BindAsRange(FProperty* Property, FRangeBinding RangeBinding, FMemberBinding Inner)
	{
		if (Inner.InnermostType.IsLeaf() && Inner.InnermostType.AsLeaf().Bind.Type == ELeafBindType::BitfieldBool)
		{
			UE_LOGFMT(LogNessUObject, Warning,
				"Property '{Property}' in '{Owner}' is a '{Container}' of bitfield bools, which make no sense. Binding as range of bools.",
				Property->GetFName(), *Property->GetOwnerStruct()->GetPathName(), GIds.Debug.Print(RangeBinding.GetBindName()));
			Inner.InnermostType = FMemberBindType(ReflectArithmetic<bool>);
		}

		FMemberBinding Out(Property->GetOffset_ForInternal());
		Out.InnermostType = Inner.InnermostType;
		Out.InnermostId = Inner.InnermostId;
		Out.RangeBindings = GUE.Factories->BindScratch.Clone(RangeBinding, Inner.RangeBindings);
		return Out;
	}

	inline FMemberBinding BindAsStruct(FProperty* Property, FBindId Id)
	{
		FMemberBinding Out(Property->GetOffset_ForInternal());
		Out.InnermostId = FInnerId(Id);
		Out.InnermostType = DefaultStructBindType;
		return Out;
	}

	inline FMemberBinding BindAsStruct(FProperty* Property, UScriptStruct* Struct)
	{
		return BindAsStruct(Property, IndexDependency(GetEffectiveStruct(Struct)));
	}

	inline static FBitfieldBoolBindType MakeBitfieldBool(uint8 BitIdx)
	{
		return {EMemberKind::Leaf, ELeafBindType::BitfieldBool, BitIdx};
	}

	inline FMemberBinding BindBool(FBoolProperty* Property)
	{
		check(Property->GetByteOffset() == 0);
		FMemberBinding Out(Property->GetOffset_ForInternal());
		uint8 BitIdx = static_cast<uint8>(FMath::FloorLog2NonZero(Property->GetFieldMask()));
		FLeafBindType Type = Property->IsNativeBool()	? FLeafBindType(ELeafBindType::Bool, ELeafWidth::B8)
														: FLeafBindType(MakeBitfieldBool(BitIdx));
		Out.InnermostType = FMemberBindType(Type);
		return Out;
	}

	inline FMemberBinding BindEnum(FEnumProperty* Property)
	{
		FMemberBinding Out(Property->GetOffset_ForInternal());
		FEnumId Id = IndexDependency(Property->GetEnum());
		Out.InnermostId = FInnerId(Id);
		FUnpackedLeafType Leaf = {ELeafType::Enum, WidthOfEnum(Property->GetEnum())};
		// Todo: Handle IDOs, they replace an enum with an int64 enum while keeping the storage size
		// so they may trigger this check, but they aren't active or supported in Ness yet.
		checkf(SizeOf(Leaf.Width) == Property->GetElementSize(),
			TEXT("Enum property '%s' stores '%s' in %d bytes rather than in its %d byte underlying type"),
			*Property->GetFullName(), *Property->GetEnum()->GetPathName(), Property->GetElementSize(), static_cast<int32>(SizeOf(Leaf.Width)));
		Out.InnermostType = FMemberBindType(Leaf);
		return Out;
	}

	inline FLeafBindType BindByte(FByteProperty* Property, FOptionalInnerId& OutEnumId)
	{
		if (const UEnum* Enum = Property->GetIntPropertyEnum())
		{
			OutEnumId = FInnerId(IndexDependency(Enum));
			return FLeafBindType(ELeafBindType::Enum, ELeafWidth::B8);
		}
		return FLeafBindType(ELeafBindType::IntU, ELeafWidth::B8);
	}

	inline FMemberBinding BindNumeric(FNumericProperty* Property, uint64 Flags)
	{
		FMemberBinding Out(Property->GetOffset_ForInternal());
		bool bFloat = HasAny<CASTFIELD_FFloatProperty | CASTFIELD_FDoubleProperty>(Flags);
		bool bIntS = HasAny<CASTFIELD_FInt8Property | CASTFIELD_FInt16Property | CASTFIELD_FIntProperty | CASTFIELD_FInt64Property>(Flags);
		if (HasAny<CASTFIELD_FByteProperty>(Flags))
		{
			FLeafBindType Leaf = BindByte(static_cast<FByteProperty*>(Property), /* out enum */ Out.InnermostId);
			Out.InnermostType = FMemberBindType(Leaf);
		}
		else
		{
			ELeafType Type = bFloat ? ELeafType::Float : (bIntS ? ELeafType::IntS : ELeafType::IntU);
			FUnpackedLeafType Leaf = {Type, WidthOf(Property->GetElementSize())};
			Out.InnermostType = FMemberBindType(Leaf);
		}

		return Out;
	}

	inline FMemberBinding BindArray(FArrayProperty* Property)
	{
		FMemberBinding Inner = BindSingleProperty(Property->Inner);

		const bool bIsOverridable = Property->HasAnyPropertyFlags(CPF_ExperimentalOverridableLogic)
			&& Property->Inner->IsA<FObjectProperty>();

		if (bIsOverridable)
		{
			return BindAsStruct(Property, GUE.Factories->OverridableArrays.Bind(Property, Inner));
		}
		else
		{
			return BindAsRange(Property, GUE.Factories->Arrays.RangeBind(Property), Inner);
		}
	}
	inline FMemberBinding BindMap(FMapProperty* Property)
	{
		FMemberBinding Key = BindSingleProperty(Property->KeyProp);
		FMemberBinding Value = BindSingleProperty(Property->ValueProp);
		FMemberBinding Pair = GUE.Factories->Pairs.Bind(Key, Value);
		FBindId PairId = Pair.InnermostId.Get().AsStructBindId();

		const bool bIsOverridable = Property->HasAnyPropertyFlags(CPF_ExperimentalOverridableLogic);
		FBindId BoundId = bIsOverridable	? GUE.Factories->OverridableMaps.Bind(Property, PairId, {Key, Value, Pair})
											: GUE.Factories->Maps.Bind(Property, PairId, {Key, Value, Pair});
		return BindAsStruct(Property, BoundId);
	}
	inline FMemberBinding BindSet(FSetProperty* Property)
	{
		FMemberBinding Elem = BindSingleProperty(Property->ElementProp);
		return BindAsStruct(Property, GUE.Factories->Sets.Bind(Property, Elem));
	}
	inline FMemberBinding BindOptional(FOptionalProperty* Property)
	{
		FProperty* InnerProp = Property->GetValueProperty();
		FMemberBinding Inner = BindSingleProperty(InnerProp);
		return BindAsRange(Property, GUE.Factories->Optionals.Bind(InnerProp, Inner), Inner);
	}

	#if WITH_VERSE_VM
	inline FMemberBinding BindVValue(FVValueProperty* Property) { return Todo(Property); }
	inline FMemberBinding BindVRestValue(FVRestValueProperty* Property) { return Todo(Property); }
	#endif

	FMemberBinding BindSingleProperty(FProperty* Property)
	{
		FName PropertyTypename = Property->GetClass()->GetFName();
		uint64 Flags = Property->GetCastFlags();
		if (HasAny<LeafMask>(Flags))
		{
			if (HasAny<CASTFIELD_FNumericProperty>(Flags))
			{
				return BindNumeric(static_cast<FNumericProperty*>(Property), Flags);
			}
			return HasAny<CASTFIELD_FEnumProperty>(Flags)
				? BindEnum(static_cast<FEnumProperty*>(Property))
				: BindBool(static_cast<FBoolProperty*>(Property));
		}
		else if (HasAny<CommonStructMask>(Flags))
		{
			return BindAsStruct(Property, FlagsToCommonBindId(Flags & CommonStructMask));
		}
		else if (HasAny<CASTFIELD_FStructProperty>(Flags))
		{
			return BindAsStruct(Property, static_cast<FStructProperty*>(Property)->Struct);
		}
		else if (HasAny<ContainerMask>(Flags))
		{
			if (HasAny<CASTFIELD_FArrayProperty>(Flags))
			{
				return BindArray(static_cast<FArrayProperty*>(Property));
			}
			if (HasAny<CASTFIELD_FMapProperty>(Flags))
			{
				return BindMap(static_cast<FMapProperty*>(Property));
			}
			return HasAny<CASTFIELD_FSetProperty>(Flags)
				? BindSet(static_cast<FSetProperty*>(Property))
				: BindOptional(static_cast<FOptionalProperty*>(Property));
		}
		else if (HasAny<StringMask>(Flags))
		{
			return GUE.Factories->Strings.Bind(Property, Flags);
		}
		else if (HasAny<MiscMask>(Flags))
		{
			FBindId BindId = HasAny<CASTFIELD_FInterfaceProperty>(Flags)
				? GUE.Factories->Interfaces.Bind(static_cast<FInterfaceProperty*>(Property))
				: GUE.Factories->SparseDelegates.Bind(Owner.Id, static_cast<FMulticastSparseDelegateProperty*>(Property));
			return BindAsStruct(Property, BindId);
		}
#if WITH_VERSE_VM
		else if (HasAny<CASTFIELD_FVValueProperty | CASTFIELD_FVRestValueProperty>(Flags))
		{
			return HasAny<CASTFIELD_FVValueProperty>(Flags)
				? BindVValue(static_cast<FVValueProperty*>(Property))
				: BindVRestValue(static_cast<FVRestValueProperty*>(Property));
		}
#else // Verse BPVM
		else
		{
			if (PropertyTypename == VerseFunctionProperty) // FVerseFunctionProperty
			{
				return BindAsStruct(Property, GIds.VersePrimitiveIds.Function);
			}
			else if (PropertyTypename == VerseDynamicProperty) // FVerseDynamicProperty
			{
				return BindAsStruct(Property, GIds.VersePrimitiveIds.Dynamic);
			}
			else if (PropertyTypename == ReferenceProperty) // FReferenceProperty
			{
				return BindAsStruct(Property, GIds.VersePrimitiveIds.ReferencePropertyValue);
			}
		}
#endif

		checkf(false, TEXT("Unrecognized class cast flags %llx in %s %s"), Flags, *PropertyTypename.ToString(), *Property->GetNameCPP());
		return FMemberBinding(Property->GetOffset_ForInternal());
	}

	FMemberBinding BindProperty(FProperty* Property)
	{
		FMemberBinding Out = BindSingleProperty(Property);
		if (Property->GetSize() == Property->GetElementSize())
		{
			return Out;
		}

		// Bind static array
		uint32 TotalSize = static_cast<uint32>(Property->GetSize());
		uint32 ElementSize = static_cast<uint32>(Property->GetElementSize());
		uint32 ArrayDim = TotalSize / ElementSize;
		check(ArrayDim * ElementSize == TotalSize);
		check(ArrayDim > 1);

		FMemberBinding Element = Out;
		Element.Offset = 0;
		FDualStructId StaticArrayId = GUE.Factories->Arrays.BindStaticArray(Element, ArrayDim, ElementSize);

		Out.InnermostType = DefaultStructBindType;
		Out.InnermostId = FInnerId(StaticArrayId);
		Out.RangeBindings = {};
		return Out;
	}
};

void FPropertyBinder::BindSuper(const UStruct* SuperStruct)
{
	check(!IsDense());

	const FDeclId SuperId = LowerCast(IndexDependency(SuperStruct));
	Super = SuperId;

	FMemberBinding Member;
	Member.InnermostType = SuperStructBindType;
	Member.InnermostId = FInnerId(SuperId);
	Members.Emplace(Member);
}

void FPropertyBinder::BindMember(FProperty* Property)
{
	Members.Emplace(BindProperty(Property));
	Specs.Emplace(ToSpec(Members.Last()));
	Names.Emplace(GIds.Indexer.NameMember(Property->GetFName()));
	MemberFlags.Emplace(ToMemberFlags(Property->PropertyFlags));
}

FStructDeclarationPtr FPropertyBinder::Declare() const
{
	const bool bHasMetadata = Algo::AnyOf(MemberFlags, [](EMemberFlags Flags) { return Flags != EMemberFlags::None; });
	const FMemberMetadataSpec Metadata = bHasMetadata ? MakeMemberMetadata(MakeConstArrayView(MemberFlags)) : FMemberMetadataSpec();
	return Ness::Declare({LowerCast(Owner.Id), Super, 0, Occupancy, Names, {Specs}, Metadata});
}

void FPropertyBinder::BindAllMembers()
{
	VisitMembersToBind(Owner.Struct, IsDense(),
		[this](const UStruct* SuperStruct) { BindSuper(SuperStruct); },
		[this](FProperty* Property) { BindMember(Property); });
}

////////////////////////////////////////////////////////////////////////////////////////////////
// Schema binding and entry points

void FStructSchemaBinder::Request(FIndexedStruct Request)
{
	const bool bNative = Request.Struct->IsNative();
	checkf(StructRequests.IsEmpty() || bNativeBatch == bNative, TEXT("Native and data-defined structs must be bound in separate batches"));
	bNativeBatch = bNative;
	StructRequests.Add(Request);
}

void FStructSchemaBinder::RequestDependency(const UStruct* Owner, const UStruct* Struct)
{
	if (!Struct->IsNative())
	{
		checkf(!Struct->HasAnyFlags(RF_NeedLoad), TEXT("'%s' references struct '%s' before it is loaded"), *Owner->GetPathName(), *Struct->GetPathName());
		Request({ GIds.Indexer.IndexBindId(IndexType(Struct)), Struct });
	}
}

void FStructSchemaBinder::RequestDependency(const UStruct* Owner, const UEnum* Enum)
{
	if (!Enum->IsNative())
	{
		checkf(!Enum->HasAnyFlags(RF_NeedLoad), TEXT("'%s' references enum '%s' before it is loaded"), *Owner->GetPathName(), *Enum->GetPathName());
		EnumRequests.Add({ GIds.Indexer.IndexEnum(IndexType(Enum)), Enum });
	}
}

void FStructSchemaBinder::RequestDependencies(const UStruct* Owner, const FProperty* Property)
{
	if (!HasAny<DependencyMask>(Property->GetCastFlags()))
	{
		return;
	}

	if (const FStructProperty* Struct = CastField<FStructProperty>(Property))
	{
		RequestDependency(Owner, GetEffectiveStruct(Struct->Struct));
	}
	else if (const FEnumProperty* Enum = CastField<FEnumProperty>(Property))
	{
		RequestDependency(Owner, Enum->GetEnum());
	}
	else if (const FByteProperty* Byte = CastField<FByteProperty>(Property))
	{
		if (const UEnum* ByteEnum = Byte->GetIntPropertyEnum())
		{
			RequestDependency(Owner, ByteEnum);
		}
	}
	else if (const FArrayProperty* Array = CastField<FArrayProperty>(Property))
	{
		RequestDependencies(Owner, Array->Inner);
	}
	else if (const FMapProperty* Map = CastField<FMapProperty>(Property))
	{
		RequestDependencies(Owner, Map->KeyProp);
		RequestDependencies(Owner, Map->ValueProp);
	}
	else if (const FSetProperty* Set = CastField<FSetProperty>(Property))
	{
		RequestDependencies(Owner, Set->ElementProp);
	}
	else if (const FOptionalProperty* Optional = CastField<FOptionalProperty>(Property))
	{
		RequestDependencies(Owner, Optional->GetValueProperty());
	}
}

void FStructSchemaBinder::RequestDependencies(FIndexedStruct Request)
{
	const UStruct* Struct = Request.Struct;
	if (FindDynamicStructOwner(Request.Id) == Struct)
	{
		return;
	}

	if (!ShouldBindStructSchema(Struct))
	{
		return;
	}

	CheckLinked(Struct);
	VisitMembersToBind(Struct, GetOccupancy(Struct) == EMemberPresence::RequireAll,
		[this, Struct](const UStruct* SuperStruct) { RequestDependency(Struct, SuperStruct); },
		[this, Struct](const FProperty* Property) { RequestDependencies(Struct, Property); });
}

bool FStructSchemaBinder::Bind(FIndexedStruct Request)
{
	const FBindId Id = Request.Id;
	const UStruct* Struct = Request.Struct;

	if (GUE.Schemas.FindStruct(Id))
	{
		return false;
	}

	if (!ShouldBindStructSchema(Struct))
	{
		return false;
	}

	CheckLinked(Struct);
	FPropertyBinder Binder(Request);
	Binder.BindAllMembers();

	GUE.Schemas.BindStruct(Id, Binder.GetMembers(), Binder.Declare());
	AddDynamicStruct(Struct, Id);

	if (IsUnsupported(Struct))
	{
		GUE.UnsupportedStructs.Add(Id);
	}

	for (FIndexedStruct Dependency : Binder.GetStructDependencies())
	{
		checkf(StructRequests.Contains(Dependency), TEXT("'%s' depends on undiscovered struct '%s'"), *GIds.Debug.Print(Id), *Dependency.Struct->GetPathName());
	}
	for (FIndexedEnum Dependency : Binder.GetEnumDependencies())
	{
		checkf(EnumRequests.Contains(Dependency), TEXT("'%s' depends on undiscovered enum '%s'"), *GIds.Debug.Print(Id), *Dependency.Enum->GetPathName());
	}

	NoteSchemaBound();
	return true;
}

// Drop bindings that have gone stale due to renames of data defined structs.
// Owner is the current registred owner of the requested id.
// See DropStaleDeclarations for UEnum.
static void DropStaleBindings(const UStruct* Struct, const UStruct* Owner)
{
	checkSlow(!Struct->IsNative());
	checkSlow(Owner != Struct);

	// Retirement rename: a replaced struct was renamed away from this name (e.g. by BP compilation) but still holds its id, no-op if Owner is null
	// Normal rename: this struct was renamed or moved but may still hold the id of its old name, no-op if unbound
	const UStruct* Structs[] = { Owner, Struct };
	DropTypes(Structs, {});
}

// Transitively request dependencies, then drop stale struct bindings, then declare enums
// and drop their stale declarations, all before any struct is bound.
void FStructSchemaBinder::PrepareDataDefinedBinds()
{
	for (auto It = StructRequests.CreateConstIterator(); It; ++It)
	{
		RequestDependencies(*It);
	}

	for (FIndexedStruct Pending : StructRequests)
	{
		const UStruct* Owner = FindDynamicStructOwner(Pending.Id);
		if (Owner != Pending.Struct)
		{
			DropStaleBindings(Pending.Struct, Owner);
		}
	}

	for (FIndexedEnum Pending : EnumRequests)
	{
		DeclareEnum(Pending.Id, Pending.Enum);
	}
}

TArray<FIndexedStruct> FStructSchemaBinder::BindSchemas()
{
	NESS_ASSERT_WRITING();

	if (!bNativeBatch)
	{
		PrepareDataDefinedBinds();
	}

	TArray<FIndexedStruct> Out;
	for (FIndexedStruct Pending : StructRequests)
	{
		if (Bind(Pending))
		{
			Out.Add(Pending);
			GUE.Factories->BindScratch.Reset();
		}
	}

	GUE.Factories->BindScratch.Empty();

	EnumRequests.Reset();
	StructRequests.Reset();
	return Out;
}

void BindStructSchemas(TConstArrayView<const UStruct*> NewStructs, TArray<FIndexedStruct>& OutBoundStructs)
{
	FStructSchemaBinder Binder;
	for (const UStruct* Struct : NewStructs)
	{
		Binder.Request({ GIds.Indexer.IndexBindId(IndexType(Struct)), Struct });
	}
	OutBoundStructs.Append(Binder.BindSchemas());
}

static bool HasStructDefault(const UStruct* Struct)
{
	return Struct->HasAnyCastFlags(CASTCLASS_UScriptStruct);
}

FPreparedDefault PrepareStructDefault(const UStruct* Struct)
{
	if (HasStructDefault(Struct))
	{
		return FDefaultStructs::Prepare(static_cast<const UScriptStruct*>(Struct));
	}
	return {};
}

void CommitStructDefault(FBindId Id, FPreparedDefault&& Default)
{
	NESS_ASSERT_WRITING();

	if (Default.IsValid())
	{
		GUE.Defaults.Commit(Id, MoveTemp(Default));
	}
}

static void BindStructDefaults(FBindId Id, const UStruct* Struct)
{
	NESS_ASSERT_WRITING();

	// Don't bind CDO defaults, object defaults are passed in from top and objects aren't owned by containers
	if (HasStructDefault(Struct))
	{
		GUE.Defaults.Bind(Id, static_cast<const UScriptStruct*>(Struct));
	}
}

void BindStructDefaults(TConstArrayView<FIndexedStruct> Structs)
{
	for (FIndexedStruct Struct : Structs)
	{
		BindStructDefaults(Struct.Id, Struct.Struct);
	}
}

static void BindStruct(FBindId Id, const UStruct* Struct)
{
	NESS_ASSERT_WRITING();

	FStructSchemaBinder Binder;
	Binder.Request({ Id, Struct });
	BindStructDefaults(Binder.BindSchemas());
}

FBindId BindStruct(const UStruct* Struct)
{
	const FBindId Id = GIds.Indexer.IndexBindId(IndexType(Struct));
	BindStruct(Id, Struct);
	return Id;
}

int32 BindStructs(TConstArrayView<const UStruct*> Structs)
{
	TArray<FIndexedStruct> Bound;
	BindStructSchemas(Structs, Bound);
	QueueDefaultBinds(Bound);
	return Bound.Num();
}

////////////////////////////////////////////////////////////////////////////////////////////////
// Unbinding and removal

void UnbindArray(FStructMemberBinding MemberStruct, FArrayProperty* Prop)
{
	// Overridable Array
	check(Prop->HasAnyPropertyFlags(CPF_ExperimentalOverridableLogic));
	GUE.Factories->OverridableArrays.Unbind(MemberStruct.Id, Prop);
}

void UnbindArray(FRangeMemberBinding MemberRange, FArrayProperty* Prop)
{
	// Trivial / Non Trivial
	GUE.Factories->Arrays.RangeUnbind(MemberRange, Prop);
}

void UnbindSet(FStructMemberBinding MemberStruct, FSetProperty* Prop)
{
	GUE.Factories->Sets.Unbind(MemberStruct.Id, Prop);
}

void UnbindMember(FStructMemberBinding MemberStruct, FProperty* Prop);
void UnbindMember(FRangeMemberBinding Member, FProperty* Prop);

void UnbindPair(FBindId PairId, FMapProperty* Prop)
{
	FMemberVisitor It(GUE.Schemas.GetStruct(PairId));
	FProperty* InnerProps[2] = { Prop->KeyProp, Prop->ValueProp };
	for (FProperty* InnerProp : InnerProps)
	{
		switch (It.PeekKind())
		{
			case EMemberKind::Leaf:		It.SkipMember(); break;
			case EMemberKind::Range:	UnbindMember(It.GrabRange(), InnerProp); break;
			case EMemberKind::Struct:	UnbindMember(It.GrabStruct(), InnerProp); break;
		}
	}
	GUE.Factories->Pairs.Unbind(PairId);
}

void UnbindMap(FStructMemberBinding MemberStruct, FMapProperty* Prop)
{
	// Normal / Overridable
	FBindId PairId = Prop->HasAnyPropertyFlags(CPF_ExperimentalOverridableLogic)
		? GUE.Factories->OverridableMaps.Unbind(Prop, MemberStruct.Id)
		: GUE.Factories->Maps.Unbind(MemberStruct.Id);
	UnbindPair(PairId, Prop);
}

void UnbindOptional(FRangeMemberBinding MemberRange, FOptionalProperty* Prop)
{
	GUE.Factories->Optionals.Unbind(MemberRange, Prop->GetValueProperty());
}

void UnbindStaticArray(FBindId Id, FProperty* Prop)
{
	if (!Prop)
	{
		return;
	}
	uint32 TotalSize = static_cast<uint32>(Prop->GetSize());
	uint32 ElementSize = static_cast<uint32>(Prop->GetElementSize());
	uint32 ArrayDim = TotalSize / ElementSize;
	check(ArrayDim * ElementSize == TotalSize);
	check(ArrayDim > 1);

	// look up the static array schema
	const FSchemaBinding& Schema = GUE.Schemas.GetStruct(Id);
	FMemberVisitor It(Schema);
	check(It.PeekType().IsRange() == ArrayDim > FStructDeclaration::MaxMembers);
	switch (It.PeekKind())
	{
		case EMemberKind::Range:
		{
			FRangeMemberBinding Range = It.GrabRange();
			UnbindMember(Range, Prop);
			break;
		}
		case EMemberKind::Struct:
		{
			FStructMemberBinding Member = It.GrabStruct();
			UnbindMember(Member, Prop);
			break;
		}

	}
	GUE.Factories->Arrays.UnbindStaticArray(Id, ArrayDim, ElementSize);
}

static bool IsStaticArrayType(FType Type)
{
	if (Type.Name.IsParametric())
	{
		FParametricTypeView View = GIds.Indexer.Resolve(Type.Name.AsParametric());
		return View.Name && View.Name.Get() == GIds.Ranges.StaticArray;
	}
	return false;
}

void UnbindMember(FStructMemberBinding MemberStruct, FProperty* Prop)
{
	// Ignore Super type member
	if (MemberStruct.Type.IsSuper)
	{
		return;
	}

	FType PropType = GIds.Indexer.Resolve(MemberStruct.Id);
	if (IsStaticArrayType(PropType))
	{
		UnbindStaticArray(MemberStruct.Id, Prop);
		return;
	}

	// Todo: determine from binding
	uint64 Flags = Prop ? Prop->GetCastFlags() : 0;
	if (HasAny<ContainerMask>(Flags))
	{
		if (HasAny<CASTFIELD_FArrayProperty>(Flags))
		{
			UnbindArray(MemberStruct, static_cast<FArrayProperty*>(Prop));
		}
		else if (HasAny<CASTFIELD_FMapProperty>(Flags))
		{
			UnbindMap(MemberStruct, static_cast<FMapProperty*>(Prop));
		}
		else if (HasAny<CASTFIELD_FSetProperty>(Flags))
		{
			UnbindSet(MemberStruct, static_cast<FSetProperty*>(Prop));
		}
		// Optional should be bound as range
		check(!HasAny<CASTFIELD_FOptionalProperty>(Flags));
	}
	else if (HasAny<MiscMask>(Flags))
	{
		if (HasAny<CASTFIELD_FInterfaceProperty>(Flags))
		{
			GUE.Factories->Interfaces.Unbind(MemberStruct.Id);
		}
		else
		{
			GUE.Factories->SparseDelegates.Unbind(MemberStruct.Id);
		}
	}
	// Todo: Unbind Verse Prop if needed once implemented
	//else if (HasAny<CASTFIELD_FVValueProperty | CASTFIELD_FVRestValueProperty>(Flags))
}

void UnbindMember(FRangeMemberBinding Member, FProperty* Prop)
{
	FRangeBinding Binding = Member.RangeBindings[0];
	FMemberBindType InnerType = Member.InnerTypes[0];
	EMemberKind InnerKind = InnerType.GetKind();

	auto UnbindInner = [&Member, InnerKind](FProperty* InnerProp)
	{
		if (InnerKind == EMemberKind::Struct)
		{
			UnbindMember(GetInnerStruct(Member), InnerProp);
		}
		else if (InnerKind == EMemberKind::Range)
		{
			UnbindMember(GetInnerRange(Member), InnerProp);
		}
	};

	uint64 Flags = Prop ? Prop->GetCastFlags() : 0;
	// additional Prop check to quell static analysis
	if (Prop && HasAny<ContainerMask>(Flags))
	{
		if (HasAny<CASTFIELD_FArrayProperty>(Flags))
		{
			FArrayProperty* ArrayProp = static_cast<FArrayProperty*>(Prop);
			UnbindInner(ArrayProp->Inner);
			UnbindArray(Member, ArrayProp);
		}
		else if (HasAny<CASTFIELD_FOptionalProperty>(Flags))
		{
			FOptionalProperty* OptionalProp = static_cast<FOptionalProperty*>(Prop);
			UnbindInner(OptionalProp->GetValueProperty());
			UnbindOptional(Member, OptionalProp);
		}
		// Sets and maps are bound as structs
		check(!HasAny<CASTFIELD_FSetProperty | CASTFIELD_FMapProperty>(Flags));
	}
}

void UnbindMember(FMemberVisitor& It, FMemberId Name, const UStruct* Struct)
{
	switch (It.PeekKind())
	{
		case EMemberKind::Leaf:
			// Leaves can be ignored for unbinding
			It.SkipMember();
			break;
		case EMemberKind::Range:
		{
			FRangeMemberBinding Range = It.GrabRange();
			UnbindMember(Range, Struct->FindPropertyByName(GIds.Indexer.ResolveName(Name.Id).ToName()));
			break;
		}
		case EMemberKind::Struct:
		{
			FStructMemberBinding Member = It.GrabStruct();
			UnbindMember(Member, Struct->FindPropertyByName(GIds.Indexer.ResolveName(Name.Id).ToName()));
			break;
		}
	}
}

static void UnbindMembers(const FSchemaBinding& Schema, const FStructDeclaration& Decl, const UStruct* Struct)
{
	FMemberVisitor It(Schema);

	if (Schema.HasSuper())
	{
		It.SkipMember();
	}

	for (FMemberId Name : Decl.GetMemberOrder())
	{
		check(It.HasMore());
		UnbindMember(It, Name, Struct);
	}
}

static void DropStructBinding(FBindId Id, const UStruct* Struct)
{
	// Todo: Drop non native inner ids
	if (const FSchemaBinding* Schema = GUE.Schemas.FindStruct(Id))
	{
		UE_LOGFMT(LogNessUObject, Verbose, " Dropping loaded dynamic class {BindId}", GIds.Debug.Print(Id));
		UnbindMembers(*Schema, GUE.Schemas.GetDeclaration(Id), Struct);

		GUE.Schemas.DropStruct(Id);

		// A struct loaded and never saved has no default yet, see DispatchDefaultBinds
		if (Struct->HasAnyCastFlags(CASTCLASS_UScriptStruct) && GUE.Defaults.IsBound(Id))
		{
			GUE.Defaults.Drop(Id);
		}
	}
}

void DropTypes(TConstArrayView<const UStruct*> Structs, TConstArrayView<const UEnum*> Enums)
{
	NESS_ASSERT_WRITING();

	TArray<FIndexedStruct> DroppedStructs;
	TArray<FEnumId> DroppedEnums;
	DropDynamicTypes(Structs, Enums, DroppedStructs, DroppedEnums);
	if (DroppedStructs.IsEmpty() && DroppedEnums.IsEmpty())
	{
		return;
	}

	for (FEnumId Id : DroppedEnums)
	{
		GUE.Enums.Drop(Id);
	}

	for (FIndexedStruct Dropped : DroppedStructs)
	{
		DropStructBinding(Dropped.Id, Dropped.Struct);
	}

	FreeDroppedBindings();
}

void DropStruct(const UStruct* Struct)
{
	DropTypes(MakeArrayView(&Struct, 1), {});
}

} // namespace Ness::UE
