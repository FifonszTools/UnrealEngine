// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

#include "AutoRTFM/Defines.h"
#include "Containers/StringFwd.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "VerseVM/VVMArray.h"
#include "VerseVM/VVMCppClassInfo.h"
#include "VerseVM/VVMEmergentType.h"
#include "VerseVM/VVMNamedType.h"
#include "VerseVM/VVMProcedure.h"
#include "VerseVM/VVMRestValue.h"
#include "VerseVM/VVMSanitizers.h"
#include "VerseVM/VVMShape.h"
#include "VerseVM/VVMVerseAccessSpecifier.h"
#include "VerseVM/VVMVersePathData.h"

class UObject;
class UVerseClass;
class UVerseStruct;

namespace Verse
{
enum class EValueStringFormat;
struct FAbstractVisitor;
struct VObject;
struct VValueObject;
struct VNativeStruct;
struct VProcedure;
struct VPackage;
struct VFunction;
struct VScope;
struct VNativeConstructorWrapper;
struct FInitOrValidateUVerseClass;
struct FInitOrValidateUVerseStruct;
struct FInitOrValidateUStruct;
enum class EAddInterfaceType : uint8;

/// This provides a custom comparison that allows us to do pointer-based compares of each unique string set, rather than hash-based comparisons.
struct AUTORTFM_DISABLE FEmergentTypesCacheKeyFuncs : TDefaultMapKeyFuncs<TWriteBarrier<VUniqueStringSet>, TWriteBarrier<VEmergentType>, /*bInAllowDuplicateKeys*/ false>
{
public:
	static bool Matches(KeyInitType A, KeyInitType B);
	static bool Matches(KeyInitType A, const VUniqueStringSet& B);
	static uint32 GetKeyHash(KeyInitType Key);
	static uint32 GetKeyHash(const VUniqueStringSet& Key);
};

enum class EArchetypeEntryFlags : uint8
{
	None = 0,
	/// If the entry in the archetype requires a native property type.
	NativeRepresentation = 1 << 0,
	/// If the entry in the archetype will be default-initialized by an expression.
	HasDefaultValueExpression = 1 << 1,
	/// If the field's FProperty should have the CPF_InstancedReference flag.
	Instanced = 1 << 2,
	/// If the field's FProperty for this used the entry's qualified name
	UseCRCName = 1 << 3,
	/// If the field has the <predicts> attribute (for data) or effect (for functions)
	Predicts = 1 << 4,
	/// If the field is a var
	Var = 1 << 5,
	/// If the field is accessible from engine gameplay systems
	AccessibleFromEngineGameplay = 1 << 6,
	/// If the field has the @predicts_extern attribute
	PredictsExtern = 1 << 7,
};
ENUM_CLASS_FLAGS(EArchetypeEntryFlags)

/// VM-side access specifier: bundles an access level with optional scope paths (one per scoped-access scope).
struct AUTORTFM_DISABLE VAccessSpecifier : VCell
{
	DECLARE_DERIVED_VCPPCLASSINFO(COREUOBJECT_API, VCell);
	COREUOBJECT_API static TGlobalTrivialEmergentTypePtr<&StaticCppClassInfo> GlobalTrivialEmergentType;

	COREUOBJECT_API static VAccessSpecifier& New(FAllocationContext Context, EVerseAccessLevel InKind, VArray* InScopePaths = nullptr);

	static void SerializeLayout(FAllocationContext Context, VAccessSpecifier*& This, FStructuredArchiveVisitor& Visitor);
	void SerializeImpl(FAllocationContext Context, FStructuredArchiveVisitor& Visitor);

	EVerseAccessLevel Kind = EVerseAccessLevel::Public;
	TWriteBarrier<VArray> ScopePaths;

private:
	VAccessSpecifier(FAllocationContext Context, EVerseAccessLevel InKind, VArray* InScopePaths);
};

/// Represents the sequence of fields in a class body, a constructor function or an archetype instantiation.
struct AUTORTFM_DISABLE VArchetype : VCell
{
	DECLARE_DERIVED_VCPPCLASSINFO(COREUOBJECT_API, VCell);
	COREUOBJECT_API static TGlobalTrivialEmergentTypePtr<&StaticCppClassInfo> GlobalTrivialEmergentType;

	struct VEntry
	{
		static VEntry Constant(FAllocationContext Context, VUniqueString& InQualifiedField, VValue InType, VValue InValue);
		static VEntry Field(FAllocationContext Context, VUniqueString& InQualifiedField, VValue InType);
		static VEntry InitializedField(FAllocationContext Context, VUniqueString& InQualifiedField, VValue InType);

		static VEntry ObjectField(FAllocationContext Context, VUniqueString& InQualifiedField);

		bool IsConstant() const;
		bool IsNativeRepresentation() const;
		bool UseCRCName() const;
		AUTORTFM_ENABLE bool HasDefaultValueExpression() const;
		bool IsInstanced() const;
		bool IsPredicts() const;
		bool IsPredictsExtern() const;
		bool IsVar() const;

		bool UsesNativeRepresentation() const;

		/// Checks if the entry refers to a method that is unbound (i.e. has no `Self`).
		COREUOBJECT_API bool IsMethod() const;

		TWriteBarrier<VUniqueString> Name;

		/// Verse access level declared on this field, plus scope paths for scoped access. Null means default (Public).
		TWriteBarrier<VAccessSpecifier> Access;

		/// For data members, the declared type.
		TWriteBarrier<VValue> Type;

		/*
		  `Value` should be one of the following:

		  - An uninitialized `VValue`, for a field initializer (regardless of whether or not the field is actually uninitialized).

		  - A constant `VValue` representing a default field value. (This may be a `VFunction` without the `Self` member
			for methods, since they will bind `Self` lazily).
		 */
		TWriteBarrier<VValue> Value;

		EArchetypeEntryFlags Flags;
	};

	/// The class that this archetype initializes. Not set for operands of NewObject.
	/// If `this == Class->Archetype`, then this archetype describes the class body itself.
	/// This is a VRestValue because it can be non-concrete during module top-level initialization.
	VRestValue Class{0};

	/// The remaining chain of archetypes that this archetype overrides.
	/// For operands of NewObject, only set if the archetype calls a constructor function.
	/// If this archetype describes a class body, then this is the archetype of the superclass.
	/// This is a VRestValue because it can be non-concrete during module top-level initialization.
	VRestValue NextArchetype{0};

	/// The number of entries in this constructor object.
	uint32 NumEntries;
	VEntry Entries[];

	static VArchetype& New(FAllocationContext Context, VValue InNextArchetype, const TArray<VEntry>& InEntries);

	void AppendToStringImpl(FAllocationContext Context, FUtf8StringBuilderBase& Builder, EValueStringFormat Format, TSet<const void*>& VisitedObjects, uint32 RecursionDepth);

	static void SerializeLayout(FAllocationContext Context, VArchetype*& This, FStructuredArchiveVisitor& Visitor);
	void SerializeImpl(FAllocationContext Context, FStructuredArchiveVisitor& Visitor);

	TArrayView<VEntry> GetEntries() { return TArrayView<VEntry>(Entries, NumEntries); }

	/// This loads the method that matches the given name. If it does not exist, returns `VValue()`.
	COREUOBJECT_API VValue LoadFunction(FAllocationContext Context, VUniqueString& FieldName, VValue SelfObject);

private:
	static VArchetype& NewUninitialized(FAllocationContext Context, const uint32 InNumEntries)
	{
		size_t NumBytes = offsetof(VArchetype, Entries) + InNumEntries * sizeof(Entries[0]);
		return *new (Context.AllocateFastCell(NumBytes)) VArchetype(Context, InNumEntries);
	}

	VArchetype(FAllocationContext Context, VValue InNextArchetype, const TArray<VEntry>& InEntries);
	VArchetype(FAllocationContext Context, const uint32 InNumEntries);

	friend struct VClass;
};

struct AUTORTFM_DISABLE VClass : VNamedType
{
	DECLARE_DERIVED_VCPPCLASSINFO(COREUOBJECT_API, VNamedType);
	COREUOBJECT_API static TGlobalTrivialEmergentTypePtr<&StaticCppClassInfo> GlobalTrivialEmergentType;

	enum class EKind : uint8
	{
		Class,
		Struct,
		Interface
	};
	enum class EFlags : uint16
	{
		None = 0,
		NativeRepresentation = 1 << 0,
		NativeStructWithObjectReferences = 1 << 1,
		Concrete = 1 << 2,
		FinalSuper = 1 << 3,
		Castable = 1 << 4,
		Parametric = 1 << 5,
		UniversallyAccessible = 1 << 6,
		EpicInternal = 1 << 7,
		Predicts = 1 << 8,
		PersonaConstructible = 1 << 9,
		CustomAttribute = 1 << 10,
		Unique = 1 << 11,
		EmulateCaseInsensitiveOverrides = 1 << 12,
		OverridesSceneEventOnReceive = 1 << 13,
		Deprecated = 1 << 14,
		SceneEventOnReceiveClientRunnable = 1 << 15,
	};
	// Lives in what would otherwise be padding between Kind and Flags; EFlags has no spare bits.
	enum class EExtraFlags : uint8
	{
		None = 0,
		PredictsCompatible = 1 << 0,
		Persistable = 1 << 1,
		Abstract = 1 << 2,
	};

	AUTORTFM_ENABLE EKind GetKind() const { return Kind; }
	AUTORTFM_ENABLE bool IsStruct() const { return GetKind() == EKind::Struct; }
	bool IsInterface() const { return GetKind() == EKind::Interface; }

	bool IsNativeRepresentation() const { return EnumHasAllFlags(Flags, EFlags::NativeRepresentation); }
	bool IsNativeStruct() const { return UsesNativeRepresentation() && IsStruct(); }
	bool IsNativeStructWithObjectReferences() const { return EnumHasAllFlags(Flags, EFlags::NativeStructWithObjectReferences); }
	bool IsPredicts() const { return EnumHasAllFlags(Flags, EFlags::Predicts); }
	AUTORTFM_ENABLE bool IsParametric() const { return EnumHasAllFlags(Flags, EFlags::Parametric); }
	bool IsPersonaConstructible() const { return EnumHasAllFlags(Flags, EFlags::PersonaConstructible); }
	bool IsUnique() const { return EnumHasAllFlags(Flags, EFlags::Unique); }
	bool IsEpicInternal() const { return EnumHasAllFlags(Flags, EFlags::EpicInternal); }
	AUTORTFM_ENABLE bool IsPersistable() const { return EnumHasAllFlags(ExtraFlags, EExtraFlags::Persistable); }
	AUTORTFM_ENABLE bool IsAbstract() const { return EnumHasAllFlags(ExtraFlags, EExtraFlags::Abstract); }

	TArrayView<TWriteBarrier<VClass>> GetInherited() { return {Inherited, NumInherited}; }
	VArchetype& GetArchetype() const { return *Archetype; }
	VFunction& GetConstructor() const { return *Constructor; }
	VFunction& GetBlocks() const { return *Blocks; }

	// Where IsNativeRepresentation records whether the class itself requires native representation,
	// UsesNativeRepresentation also determines whether the current process requires it.
	bool UsesNativeRepresentation() const;

	/// Allocates a new `VValueObject` that has enough space to accommodate the entries in the archetype.
	COREUOBJECT_API VValueObject& NewVObject(FAllocationContext Context, VArchetype& InArchetype);
	/// Allocates a new `VValueObject` of a known emergent type.
	COREUOBJECT_API VValueObject& NewVObjectOfEmergentType(FAllocationContext Context, VEmergentType& EmergentType);

	COREUOBJECT_API VNativeConstructorWrapper& NewNativeStruct(FAllocationContext Context);

	/// Allocate a new VNativeStruct and move an existing struct into it
	template <class CppStructType>
	VNativeStruct& NewNativeStruct(FAllocationContext Context, CppStructType&& Struct);

	/// Allocate a new `UObject`, wrapped in a data structure that tracks which fields have been initialized.
	COREUOBJECT_API FOpResult NewUObject(FAllocationContext Context, VArchetype& InArchetype);

	VEmergentType& GetOrCreateEmergentTypeForVObject(FAllocationContext Context, VCppClassInfo* CppClassInfo, VArchetype& InArchetype);

	// Lock-free fast path; a miss takes the lock in the slow path.
	TSAN_SAFE VEmergentType& GetOrCreateEmergentTypeForNativeStruct(FAllocationContext Context)
	{
		checkSlow(IsNativeStruct());
		if (VEmergentType* Existing = V_TSAN_RACE_WRITE_BARRIER_GET(NativeStructEmergentType))
		{
			TSAN_AFTER(&NativeStructEmergentType);
			return *Existing;
		}
		return GetOrCreateEmergentTypeForNativeStructSlow(Context);
	}

	// Lock-free fast path; a miss takes the lock in the slow path.
	TSAN_SAFE VEmergentType& GetOrCreateEmergentTypeForNativeConstructorWrapper(FAllocationContext Context, VShape* Shape)
	{
		if (VEmergentType* Existing = V_TSAN_RACE_WRITE_BARRIER_GET(NativeConstructorEmergentType))
		{
			TSAN_AFTER(&NativeConstructorEmergentType);
			return *Existing;
		}
		return GetOrCreateEmergentTypeForNativeConstructorWrapperSlow(Context, Shape);
	}

	COREUOBJECT_API UStruct* GetOrCreateNativeType(FAllocationContext Context);

	/**
	   Creates a new class.

	   @param InPackageScope        Containing package or null.
	   @param InRelativePath        Path within containing package.
	   @param InClassName           Unqualified name.
	   @param InAttributeIndices
	   @param InAttributes
	   @param InImportStruct        The Unreal class/struct that is being reflected by this Verse VM type.
	   @param bNativeBound
	   @param InKind                Class, Struct or Interface.
	   @param InFlags
	   @param InExtraFlags
	   @param InInherited           An array of base classes, in order of inheritance.
	   @param InArchetype           The sequence of fields and blocks in the class body.
	   @param InConstructor         The class body's bytecode that initializes its fields.
	 */
	static VClass& New(
		FAllocationContext Context,
		VPackage* InPackageScope,
		VArray* InRelativePath,
		VArray* InClassName,
		VArray* InAttributeIndices,
		VArray* InAttributes,
		VValue InImportStruct,
		bool bNativeBound,
		EKind InKind,
		EFlags InFlags,
		EExtraFlags InExtraFlags,
		const TArray<VClass*>& InInherited,
		VArchetype& InArchetype,
		VProcedure& InConstructor,
		VProcedure* InBlocks = nullptr);

	bool SubsumesImpl(FAllocationContext, VValue);

	static void SerializeLayout(FAllocationContext Context, VClass*& This, FStructuredArchiveVisitor& Visitor);
	void SerializeImpl(FAllocationContext Context, FStructuredArchiveVisitor& Visitor);

	TSharedPtr<FJsonValue> ToJSONImpl(FRunningContext, EValueJSONFormat, TMap<const void*, EVisitState>& VisitedObjects, FToJsonCallback, uint32 RecursionDepth, FJsonObject* Defs);
	VValue FromJSONImpl(FRunningContext, const FJsonValue&, EValueJSONFormat, FFromJsonCallback);

	AUTORTFM_ENABLE UE::Core::FWeakVersePath GetWeakVersePath() const
	{
		return VersePathData.GetWeakVersePath();
	}
	AUTORTFM_ENABLE UE::VersePathRegistry::FPathHandle GetVersePathHandle() const
	{
		return VersePathData.GetVersePathHandle();
	}

private:
	COREUOBJECT_API VEmergentType& GetOrCreateEmergentTypeForNativeStructSlow(FAllocationContext Context);
	COREUOBJECT_API VEmergentType& GetOrCreateEmergentTypeForNativeConstructorWrapperSlow(FAllocationContext Context, VShape* Shape);

	COREUOBJECT_API VClass(
		FAllocationContext Context,
		VPackage* InPackageScope,
		VArray* InRelativePath,
		VArray* InClassName,
		VArray* InAttributeIndices,
		VArray* InAttributes,
		VValue InImportStruct,
		bool bInNativeBound,
		EKind InKind,
		EFlags InFlags,
		EExtraFlags InExtraFlags,
		const TArray<VClass*>& InInherited,
		VArchetype& InArchetype,
		VProcedure& InConstructor,
		VProcedure* InBlocks);

	COREUOBJECT_API VClass(FAllocationContext Context, int32 NumInherited);

	static void WalkArchetypeChain(
		FAllocationContext Context,
		VArchetype& InArchetype,
		VClass& InClass,
		VArchetype* InNextArchetype,
		TFunction<void()> WalkSuper,
		TFunction<void(VClass&, VArchetype&)> WalkArchetype);

	/// Creates an associated UClass or UScriptStruct for this VClass
	FOpResult BindNativeClass(FAllocationContext Context, bool bImported);

	void CommonPrepare(FAllocationContext Context, FInitOrValidateUStruct& InitOrValidate, UStruct* Type);
	void Prepare(FAllocationContext Context, FInitOrValidateUVerseStruct& InitOrValidate, UVerseStruct* Type);
	void Prepare(FAllocationContext Context, FInitOrValidateUVerseClass& InitOrValidate, UVerseClass* Type);
	static void LinkSuperInterface(FAllocationContext Context, FInitOrValidateUVerseClass& InitOrValidate, VClass& SuperInterface, EAddInterfaceType InterfaceType);

	VShape* CreateShapeForUStruct(
		FAllocationContext Context,
		TFunction<FProperty*(VClass&, VArchetype&, int32)>&& CreateProperty,
		TFunction<UFunction*(VArchetype::VEntry&)>&& CreateFunction);
	VShape* CreateShapeForExistingUStruct(FAllocationContext Context);
	UFunction* MaybeCreateUFunctionForCallee(Verse::FAllocationContext Context, VFunction& Callee, VValue ParamsType);

	FOpResult ConstructNativeDefaultObject(FRunningContext Context);
	static FOpResult InitSuperDefaultObject(FRunningContext Context, VValue Self, TArrayView<VValue> Arguments);

	EKind Kind;
	EExtraFlags ExtraFlags;
	EFlags Flags;

	// Super classes and interfaces. The single superclass is always first.
	int32 NumInherited;

	/// Represents the fields in the class. Archetype->NextArchetype points to the archetype for the superclass, if there is one.
	TWriteBarrier<VArchetype> Archetype;

	/// Function containing default initializers and blocks, in a scope with `(super:)`.
	TWriteBarrier<VFunction> Constructor;
	/// When verse.UObjectLeniency is disabled, blocks are split into this separate function.
	TWriteBarrier<VFunction> Blocks;

	// TODO: (yiliang.siew) This should be a weak map when we can support it in the GC. https://jira.it.epicgames.com/browse/SOL-5312
	/// This is a cache that allows for fast vending of emergent types based on the fields being overridden.
	/// When this is made weak, `VProcedure::VisitReferencesImpl` must be updated to keep OpNewObjectICArchetype's cached emergent type alive.
	TMap<TWriteBarrier<VUniqueStringSet>, TWriteBarrier<VEmergentType>, FDefaultSetAllocator, FEmergentTypesCacheKeyFuncs> EmergentTypesCache;
	TWriteBarrier<VEmergentType> NativeConstructorEmergentType;
	/// A native struct's only emergent type, regardless of archetype.
	/// Filled lazily and read without a lock.
	TWriteBarrier<VEmergentType> NativeStructEmergentType;

	// This object's Verse path and associated UVersePathRegistryPayload maintaining the path's lifetime
	FVersePathData VersePathData;

	/// The in-order list of superclasses that this class inherits from.
	TWriteBarrier<VClass> Inherited[];

	friend class FInterpreter;
	friend ::UVerseClass;
	friend ::UVerseStruct;
	friend struct VProgram;
};

ENUM_CLASS_FLAGS(VClass::EFlags)
ENUM_CLASS_FLAGS(VClass::EExtraFlags)
} // namespace Verse
#endif // WITH_VERSE_VM
