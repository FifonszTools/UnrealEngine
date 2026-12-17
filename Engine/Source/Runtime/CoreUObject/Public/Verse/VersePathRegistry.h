// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// Experimental - DO NOT USE

#include "Async/TransactionallySafeSharedMutex.h"
#include "AutoRTFM/Defines.h"
#include "Containers/ArrayView.h"
#include "Containers/BitArray.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Containers/StringView.h"
#include "Containers/StripedMap.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Logging/LogMacros.h"
#include "Misc/UEOps.h"
#include "Misc/VersePath.h"
#include "Templates/Function.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Object.h"
#include "VerseVM/VVMVerseAccessSpecifier.h"

#include "VersePathRegistry.generated.h"

DECLARE_LOG_CATEGORY_EXTERN(LogVersePathRegistry, Log, All);

struct FVersePathVisitor;
class FSolarisIde;
class FSolarisRuntime;
class FVersePathRegistryTestsBase;
class FVersePathRegistryBenchmarksBase;
class FVerseSubobjectAccessTestRegistryHelper;
class FVerseTestScriptCookedRegistry;
namespace FEntityTest { class FEntityAccessSpecifierBenchmarkFixture; }
namespace FVerseSubobjectPrefabAccessTests { class FVerseSubobjectPrefabAccessTestFixture; }
namespace FEntityTestHelpers { class FScopedVerseCaller; }

namespace UE::VersePathRegistry
{
UE_OPS_NAMESPACE_VISIBLE()

class FRegistryBuilder;
class UVersePathRegistryEditorOnlyData;

struct FVersePathRegistrySerializationVersion
{
	enum Type
	{
		Empty = 0,
		Initial,
		StrippableData, // Allows data to be stripped during serialization (e.g. editor vs client/server)
		AddPreserve, 	// Prevents leaf paths from being stripped during serialization
		EpicInternalCapableRoots, // Keeps the epic_internal capable roots a builder declares
		VerseCodegenAssetRegistryTag, // Payloads are saved with the InternalCodegenAssetRegistryTagName tag that hides them from the Content Browser

		// -----<new versions can be added above this line>-------------------------------------------------
		VersionPlusOne,
		LatestVersion = VersionPlusOne - 1
	};

	static COREUOBJECT_API const FGuid GUID;

	FVersePathRegistrySerializationVersion() = delete;
};

enum class EPathKind : uint8
{
	Unknown = 0,
	Module,
	Interface,
	Class,
	Function,
	Data,
	Alias,

	Count 
};
COREUOBJECT_API const TCHAR* LexToString(EPathKind Kind);

enum class EFlags : uint8
{
	None		= 0,
	Var			= 1 << 0,
	Abstract	= 1 << 1,
	Final		= 1 << 2,
	// Set on paths at or under a root declared with DeclareEpicInternalCapableRoot
	EpicInternalScope = 1 << 3,
	// Set on data paths whose own access specifier is waived for the editor and data validation: an @editable field declared with
	// EditorIgnoreAccessSpecifiers := true, or a field without @editable declared @validator_ignore_access_specifiers. Registry access
	// queries, the compiler and the VM always use the declared access; editor access providers and data validation read this flag and
	// decide whether to waive the field's own specifier, epic_internal included. Kept in cooked payloads, which cooked editors load.
	IgnoreAccessSpecifiers = 1 << 4,
	// Set on class paths declared with @ignore_constructor_access_specifier: instances come from an editor factory (e.g., asset,
	// text and price pickers) rather than from an authored archetype instantiation. The Verse path injector also sets it on every
	// subclass path, so CanConstruct treats the constructor access specifier of the whole family as public without walking the
	// class chain, and data validation does not treat the members the factory fills as the author's own edits. Kept in cooked
	// payloads like IgnoreAccessSpecifiers.
	IgnoreConstructorAccessSpecifier = 1 << 5,
	// Keeps a Data path in cooked client/server payloads, which otherwise strip every Data path (see FPathDesc::IsStrippable).
	// Set on fields the runtime must resolve, such as prefab entity and component fields. No other kind is stripped, so the flag
	// has no effect on them.
	Preserve = 1 << 6,

	Count = 8
};
ENUM_CLASS_FLAGS(EFlags);
COREUOBJECT_API const TCHAR* LexToString(EFlags Flags);

struct FPathHandle
{
	// Todo: Pack path type in the generation
	static constexpr uint32 GenerationMask = ~0u;
	COREUOBJECT_API static const FPathHandle Null;

	uint32 Index = 0;
	uint32 Generation = 0;

	[[nodiscard]] bool UEOpEquals(const FPathHandle& Rhs) const
	{
		return Index == Rhs.Index && Generation == Rhs.Generation;
	}
	[[nodiscard]] bool UEOpLessThan(const FPathHandle& Rhs) const
	{ 
		return (Index != Rhs.Index) ? Index < Rhs.Index : Generation < Rhs.Generation;
	}

	[[nodiscard]] friend uint32 GetTypeHash(FPathHandle Handle)
	{
		return HashCombine(GetTypeHashHelper(Handle.Index), GetTypeHashHelper(Handle.Generation));
	}

	[[nodiscard]] bool IsNull() const;
};

/**
* A scoped access grant, stored by the path it names. Unlike the other references, the path can be unregistered
* while the grant stays, or registered after it. e.g. prefab scopes are authored in the editor, so they are not compiler
* dependencies. The grant applies whenever the path is registered.
*/
struct FScopeAccessPath
{
	FScopeAccessPath() = default;
	explicit FScopeAccessPath(UE::Core::FStrongVersePath InPath)
		: Path(MoveTemp(InPath))
	{
	}

	UE::Core::FStrongVersePath Path;

private:
	friend class FVersePathRegistry;
	// The handle Path resolved to when the grant was registered. It is only trusted while its generation is current, so a
	// module that was removed, re-added, or registered later is found by Path instead.
	FPathHandle CachedHandle = FPathHandle::Null;
};

// to consider: Partition this data into separate arrays based on Kind[Index] or embed the kind in the handle
// to consider: If we don't use multiple tables, we can union more of the data here but we will need to handle default constructability for cases like the TArrays
// to consider: Since handles <-> pathdata are immutable we can likely embed a decent bit of info into the handle and avoid PathDatas queries
struct FPathData
{
	UE::Core::FWeakVersePath Path;
	TArray<FScopeAccessPath> ReadScopeAccessPaths;
	TArray<FScopeAccessPath> WriteScopeAccessPaths;
	TArray<FScopeAccessPath> ConstructorScopeAccessPaths;
	TArray<FPathHandle> Interfaces;
	FPathHandle Parent = FPathHandle::Null;
	union
	{
		FPathHandle ClassSuper = FPathHandle::Null;
		FPathHandle TypeAliasTarget;
	};
	EPathKind Kind = EPathKind::Unknown;
	EVerseAccessLevel ReadAccess = EVerseAccessLevel::Private;
	EVerseAccessLevel WriteAccess = EVerseAccessLevel::Private;
	EVerseAccessLevel ConstructorAccess = EVerseAccessLevel::Private;
	EFlags Flags = EFlags::None;

	[[nodiscard]] bool IsVar() const;
	[[nodiscard]] bool IsAbstract() const;
	[[nodiscard]] bool IsFinal() const;
	[[nodiscard]] bool IsEpicInternalScope() const;
	[[nodiscard]] bool IsIgnoreAccessSpecifiers() const;
	[[nodiscard]] bool IsIgnoreConstructorAccessSpecifier() const;
	[[nodiscard]] bool IsPreserve() const;
};

struct FRegistryEvents
{
	// Maps the old handle removed from the registry to the path string the old handle was registered to
	TMap<FPathHandle, UE::Core::FStrongVersePath> RemovedPaths;

	// Holds all new handles added to the registry. The added path strings can be looked up in the registry using these handles.
	TArray<FPathHandle> AddedPaths;

	// Handles whose path data (kind, flags, access, or own reference lists) changed during (re)registration and should be re-read.
	TArray<FPathHandle> UpdatedPaths;

	[[nodiscard]] COREUOBJECT_API int32 Num() const;
	COREUOBJECT_API void Reset();
};
DECLARE_MULTICAST_DELEGATE_OneParam(FOnVersePathRegistryUpdated, const FRegistryEvents&);

/** Controls how much of a builder is written by FRegistryBuilder::Serialize when saving. */
enum class ESerializeStripMode : uint8
{
	None,      // Keep every registered path
	StripData, // Drop EPathKind::Data paths not flagged EFlags::Preserve
};

/**
* Builder allowing for a FVersePathRegistry to be constructed for later appending to the global registry.
*/
class FRegistryBuilder
{
	FRegistryBuilder() = default;

public:
	struct FPathDesc
	{
		UE::Core::FStrongVersePath Path;
		UE::Core::FStrongVersePath Parent;
		EPathKind Kind = EPathKind::Unknown;
		EVerseAccessLevel ReadAccess = EVerseAccessLevel::Private;
		EVerseAccessLevel WriteAccess = EVerseAccessLevel::Private;
		EVerseAccessLevel ConstructorAccess = EVerseAccessLevel::Private;
		// Scope paths can be arbitrary, never before seen paths, so we take a strong reference 
		TArray<UE::Core::FStrongVersePath> ReadScopeAccessPaths;
		TArray<UE::Core::FStrongVersePath> WriteScopeAccessPaths;
		TArray<UE::Core::FStrongVersePath> ConstructorScopeAccessPaths;
		UE::Core::FStrongVersePath ClassSuper;
		UE::Core::FStrongVersePath TypeAliasTarget;
		TArray<UE::Core::FStrongVersePath> Interfaces;
		EFlags Flags = EFlags::None;

		/**
		* Returns true if ESerializeStripMode::StripData drops this path from the runtime payload. The editor-optional sidecar
		* carries exactly these paths, in registration order, so both must use this to agree on the stripped index ranks.
		*/
		[[nodiscard]] bool IsStrippable() const;
	};

	COREUOBJECT_API explicit FRegistryBuilder(const FName InPackageName);

	/** Registers a path description with the builder. Overwrites any previously registered description with the same path.*/
	COREUOBJECT_API bool RegisterPath(const FPathDesc& PathDesc);

	/** Returns true and populates OutPathDesc if the provided verse path has been registered. */
	bool Find(const UE::Core::FWeakVersePath VersePath, FPathDesc& OutPathDesc) const;

	/** Returns the FPathDesc for the provided verse path. The path must exist. */
	[[nodiscard]] const FPathDesc& FindChecked(const UE::Core::FWeakVersePath VersePath) const;

	/** Returns true if the provided verse path has been registered with the builder. Returns false otherwise. */
	[[nodiscard]] bool Contains(const UE::Core::FWeakVersePath VersePath) const;

	void Reserve(const int32 Num);

	/** Returns the number of paths registered with the builder. */
	[[nodiscard]] int32 Num() const;

	/** Removes all registered paths from the builder */
	void Empty();

	/** Removes all builder state but maintains any commited paths from serialization. */
	void ResetAfterLoad();

	/** Returns the package name of the registry builder, indicating the source package used to generate the builder paths. */
	[[nodiscard]] const FName GetPackageName() const;

	/** Sets the package name of the registry builder, indicating the source package used to generate the builder paths. */
	void SetPackageName(const FName InPackageName);

	/**
	* Declares a Verse path root whose scopes have Epic-internal capability, which the registry declares when it registers the
	* builder. Unlike paths, roots survive cook stripping so a cooked verse package can still declare them.
	*/
	COREUOBJECT_API void DeclareEpicInternalCapableRoot(UE::Core::FStrongVersePath RootPath);

	/**
	* Avoid user error by making builders be uniquely identified by their PackageName
	*/
	[[nodiscard]] friend uint32 GetTypeHash(const FRegistryBuilder& Builder)
	{
		return GetTypeHash(Builder.GetPackageName());
	}

	[[nodiscard]] friend bool operator==(const FRegistryBuilder& Lhs, const FRegistryBuilder& Rhs)
	{
		return Lhs.GetPackageName() == Rhs.GetPackageName();
	}

	COREUOBJECT_API FArchive& Serialize(FArchive& Ar, ESerializeStripMode StripMode = ESerializeStripMode::None);

	template<typename ArchiveT>
	friend auto operator <<(ArchiveT& Ar, FRegistryBuilder& Builder)
		-> decltype(static_cast<ArchiveT&>(static_cast<FArchive&>(Ar)))
	{
		return static_cast<ArchiveT&>(Builder.Serialize(static_cast<FArchive&>(Ar)));
	}

	/** Returns the serialized blob index for the given path, or INDEX_NONE if the path is not registered or the index space has not been built. */
	[[nodiscard]] COREUOBJECT_API int32 GetSerializedPathIndex(const UE::Core::FWeakVersePath Path) const;

	/** Returns the committed weak path for an index produced by GetSerializedPathIndex, or an invalid path if the index is out of range. */
	[[nodiscard]] COREUOBJECT_API UE::Core::FWeakVersePath GetCommittedPath(const int32 Index) const;

	/**
	* For a stripped builder gets the rank of SerializedIndex among the stripped (clear-bit) slots. This is the position in non-stripped editor-optional Data.
	* Returns INDEX_NONE if SerializedIndex was not stripped or if SerializedIndex is out of range.
	*/
	[[nodiscard]] COREUOBJECT_API int32 GetStrippedIndexRank(const int32 SerializedIndex) const;
private:
	bool ValidatePath(const FPathDesc& PathDesc);
	void BuildHierarchy();

	/**
	* Builds a stable, deterministic blob index space that serialized objects can use to reference their own Verse path when given a Builder.
	* Indices match the index space produced by Serialize, and are ordered by path string.
	*/
	COREUOBJECT_API void BuildSerializedPaths();

	/** Returns the registered path descriptions in registration (insertion) order. Indices derived from this order are stable as new paths are appended. */
	TArray<const FPathDesc*> GetPathDescsInRegistrationOrder() const;

	friend class ::FSolarisIde;
	friend class ::FVersePathRegistryTestsBase;
	friend class ::FVerseTestScriptCookedRegistry;
	friend struct ::FVersePathVisitor;
	friend class FVersePathRegistry;
	friend class UVersePathRegistryPayload;
	friend class UVersePathRegistryEditorOnlyData;
	
	struct FPathDescKeyFuncs : BaseKeyFuncs<FPathDesc, UE::Core::FStrongVersePath, /*bInAllowDuplicateKeys*/false>
	{
		static const UE::Core::FStrongVersePath& GetSetKey(const FPathDesc& Element)
		{
			return Element.Path;
		}

		static bool Matches(const UE::Core::FWeakVersePath A, const UE::Core::FWeakVersePath B)
		{
			return A == B;
		}

		static uint32 GetKeyHash(const UE::Core::FWeakVersePath Key)
		{
			return GetTypeHashHelper(Key);
		}
	};

	struct FSetElementIdFuncs : BaseKeyFuncs<FSetElementId, FSetElementId, /*bInAllowDuplicateKeys*/false>
	{
		static FSetElementId GetSetKey(FSetElementId Element)
		{
			return Element;
		}

		static bool Matches(FSetElementId A, FSetElementId B)
		{
			return A == B;
		}

		static uint32 GetKeyHash(FSetElementId Key)
		{
			return GetTypeHashHelper(Key.AsInteger());
		}
	};

	struct FSetElementIdMapFuncs : BaseKeyFuncs<TPair<FSetElementId, TSet<FSetElementId, FSetElementIdFuncs>>, FSetElementId, /*bInAllowDuplicateKeys*/false>
	{
		static FSetElementId GetSetKey(TPair<FSetElementId, TSet<FSetElementId, FSetElementIdFuncs>> Element)
		{
			return Element.Key;
		}

		static bool Matches(FSetElementId A, FSetElementId B)
		{
			return A == B;
		}

		static uint32 GetKeyHash(FSetElementId Key)
		{
			return GetTypeHashHelper(Key.AsInteger());
		}
	};

	FName PackageName;
	TSet<FPathDesc, FPathDescKeyFuncs> PathDescs;
	// Paths in the order they were first registered. Drives the serialized blob order so indices are stable as new
	// paths are appended (see GetPathDescsInRegistrationOrder).
	TArray<UE::Core::FStrongVersePath> RegistrationOrder;
	TArray<UE::Core::FStrongVersePath> EpicInternalCapableRoots;
	TSet<FSetElementId, FSetElementIdFuncs> Roots;
	TMap<FSetElementId, TSet<FSetElementId, FSetElementIdFuncs>, FDefaultSetAllocator, FSetElementIdMapFuncs> ParentToChildren;
	bool bRebuildHierarchy = false;

	// Maps each registered path to its index in the serialized blob. Populated on the saving/compiling side by
	// BuildSerializedPaths so VM objects can record the blob index of their own path.
	TMap<UE::Core::FWeakVersePath, int32> PathToSerializedIndex;
	// Weak paths committed from the serialized blob on load, indexed by blob index. Retained so that loaded VM
	// objects can resolve their recorded index back to a path. Weak paths will be held alive by the Registry
	// which will remain valid for serialized data until the UVersePathRegistryPayload holding this builder is GC'd
	TArray<UE::Core::FWeakVersePath> CommittedPaths;
	// Presence of each full (pre-strip) registration index, used only by Data-stripped (sparse) builders loaded at
	// runtime. Empty for full/dense builders, where CommittedPaths is indexed directly by the published index. When
	// non-empty, bit I is set iff published index I survived stripping, and CommittedPaths holds the survivors compacted
	// in ascending-index order; GetCommittedPath maps a set bit to its survivor via the bit's rank.
	// Indicates which paths survived stripping during serialization. Each set bit position indicates which serialized indices 
	// from [0, RegistrationOrder.Num()) are valid in a stripped builder. Since CommittedPaths are all non-stripped paths, 
	// the bitcount left of a set bit indicates the index in CommittedPaths for a given path.
	TBitArray<> CommittedIndices;
};

/**
* Global registry holding type information for all compiled verse paths.
* The registry can be used to determine if a path can be read/written/constructed (if appropriate)
* when given a context path in which such an operation would be performed. 
* 
* e.g. CanRead("/Verse.org/ModuleA", "/Verse.org/ModuleB/InternalClass") can return false indicating that 
* it would be invalid to access an internal class from another module (as long as ModuleB and InternalClass
* haven't provided scoped access to ModuleA -- something this registry would also track and account for).
* 
* The Registry is almost entirely read-only as it is not expected to change often. A FRegistryBuilder can be used 
* under special circumstances (i.e. verse compilation) to modify the global registry. Upon load of compiled verse
* packages, or the compilation of source verse packages, the registry will be populated with the path information 
* for those packages.
*/
class FVersePathRegistry
{
	COREUOBJECT_API FVersePathRegistry();

public:
	FVersePathRegistry(const FVersePathRegistry&) = delete;
	FVersePathRegistry(FVersePathRegistry&&) = delete;
	FVersePathRegistry& operator=(const FVersePathRegistry&) = delete;
	FVersePathRegistry& operator=(FVersePathRegistry&&) = delete;

	/** Returns singleton instance to the global registry. */
	COREUOBJECT_API static FVersePathRegistry& Get();

	/**
	 * Broadcasts the changes to the registry after each call to FVersePathRegistry::RegisterPackagePaths().
	 * Listeners can safely read from the registry during a broadcast, but write operations will deadlock.
	 */
	[[nodiscard]] FOnVersePathRegistryUpdated& OnRegistryUpdated();

	/**
	* Determines if the type at the target path is constructable from within the context path.
	* If either the context or target are not registered, false is returned.
	*/
	[[nodiscard]] COREUOBJECT_API bool CanConstruct(const UE::Core::FWeakVersePath ContextVersePath, const UE::Core::FWeakVersePath TargetVersePath) const;

	/**
	* Determines if the type at the target path is constructable from within the context path.
	* If either the context or target handles are invalid, false is returned.
	*/
	[[nodiscard]] COREUOBJECT_API bool CanConstruct(const FPathHandle ContextHandle, const FPathHandle TargetHandle) const;

	/**
	* Determines if the target path is readable from the context path.
	* If either the context or target are not registered, false is returned.
	*/
	[[nodiscard]] COREUOBJECT_API bool CanRead(const UE::Core::FWeakVersePath ContextVersePath, const UE::Core::FWeakVersePath TargetVersePath) const;
	/**
	* Determines if the target path is readable from the context path.
	* If either the context or target handles are invalid, false is returned.
	*/
	[[nodiscard]] COREUOBJECT_API bool CanRead(const FPathHandle ContextHandle, const FPathHandle TargetHandle) const;

	/** 
	* Determines if the target path is writable from the context path. 
	* If either the context or target are not registered, false is returned.
	*/
	[[nodiscard]] COREUOBJECT_API bool CanWrite(const UE::Core::FWeakVersePath ContextVersePath, const UE::Core::FWeakVersePath TargetVersePath) const;

	/**
	* Determines if the target path is writable from the context path.
	* If either the context or target handles are invalid, false is returned.
	*/
	[[nodiscard]] COREUOBJECT_API bool CanWrite(const FPathHandle ContextHandle, const FPathHandle TargetHandle) const;

	/**
	* Determines if code at the context path could reference a dynamic field, as the compiler checks a reference to a static field.
	* A dynamic field has no Verse path of its own, so its access is defined by the class declaring it, AccessLevel and ScopePaths.
	* As with a static field, the declaring class must be readable from the context, along with every module enclosing it.
	* An invalid declaring class adds no restriction. One that is not registered fails closed at every level, since every class
	* registers with its package, and a warning is logged.
	* For Internal, Scoped, Private and Protected, the declaring class grants what it does for a static field, and so does each scope.
	* For Internal and Scoped, a scope grants its module and every module under it, so a class grants its module. For Private, a scope
	* grants code in that class or interface, and for Protected also its subclasses, sub-interfaces and implementors. So ScopePaths only
	* needs the modules a Scoped field names, or, for a field without a declaring class, the module or class it belongs to.
	* Public grants once the declaring class does, and EpicInternal grants a context in an EpicInternal scope. A scope that is not
	* registered grants nothing.
	* If the context is not registered, which includes the invalid handle, false is returned at every level, Public included, and a warning is logged.
	*/
	[[nodiscard]] COREUOBJECT_API bool CanAccessDynamicField(const UE::Core::FWeakVersePath ContextVersePath, const UE::Core::FWeakVersePath DeclaringClassVersePath, const EVerseAccessLevel AccessLevel, TConstArrayView<UE::Core::FStrongVersePath> ScopePaths) const;

	/** Returns a copy of the registered FPathData for the provided path. If the path is not registered, false is returned. */
	COREUOBJECT_API bool TryGetPathData(const UE::Core::FWeakVersePath VersePath, FPathData& OutPathData) const;

	/** Returns a copy of the registered FPathData for the provided handle. If the handle is not valid, false is returned. */
	COREUOBJECT_API bool TryGetPathData(const FPathHandle Handle, FPathData& OutPathData) const;

	/** Returns handle for the provided verse path. Otherwise FPathHandle::Null is returned. */
	[[nodiscard]] COREUOBJECT_API FPathHandle FindPath(const UE::Core::FWeakVersePath VersePath) const;

	/** Returns the registered verse path for the provided handle, or an invalid path if the handle is not valid. */
	[[nodiscard]] COREUOBJECT_API UE::Core::FWeakVersePath GetPath(const FPathHandle Handle) const;

	/** Returns whether the provided handle is valid for use in the registry. */
	[[nodiscard]] bool IsValidHandle(FPathHandle Handle) const;

	/** Returns the number of paths registered with the registry. */
	[[nodiscard]] int32 Num() const;

	/** 
	* Logs the string representation of the provided path in the registry. If no path is provided,
	* all paths are dumped. Provided paths can optionally specify if child paths should also be dumped (default, true).
	* An archive can be provided to write the results to the archive rather than to the console.
	*/
	COREUOBJECT_API void Dump(const FStringView DumpPath = {}, bool bPrintChildren = true, TUniquePtr<FArchive> Ar = nullptr) const;

	/** Removes all registered paths */
	COREUOBJECT_API void Empty();

	/**
	 * Invokes Visitor(FPathHandle, const FPathData&) for every path currently registered in the registry.
	 * The visitor is called under a read lock, so it must not perform any write operations on the registry.
	 */
	COREUOBJECT_API void ForEachPath(TFunctionRef<void(FPathHandle, const FPathData&)> Visitor) const;

	/**
	* Declares a verse-path root whose scopes have Epic-internal capability.
	* Paths registered at or under the root get EFlags::EpicInternalScope.
	* Declare roots before registering their paths. A cooked runtime only declares the roots the loaded builders declare with
	* FRegistryBuilder::DeclareEpicInternalCapableRoot.
	*/
	COREUOBJECT_API void DeclareEpicInternalCapableRoot(UE::Core::FStrongVersePath RootPath);

	/** Adds path data for FromHandle and all its registered descendants to ToBuilder */
	COREUOBJECT_API void Export(FPathHandle FromHandle, FRegistryBuilder& ToBuilder) const;

	/** Generates a unique, valid VersePath name for a Blueprint Prefab Component class */
	COREUOBJECT_API static FString GenerateComponentNameForBlueprintPrefab(const UClass* ComponentClass);

	/** Generates a unique, valid VersePath name for a Blueprint Prefab Entity instance */
	COREUOBJECT_API static FString GenerateEntityNameForBlueprintPrefab(const UObject* EntityInstance);

	/**
	* Registration functions for VersePathRegistryPayload objects created during compilation.
	* Such registration is required to provide payload lookups for the various VM implementations which have 
	* different abilities to look for objects that may be required for serialization across reference holding VM objects.
	*/

	/** Registers the payload created for a Verse package during compilation, keyed by its Verse UPackage path. */
	COREUOBJECT_API void RegisterCompilationPayload(FName VersePackagePath, UVersePathRegistryPayload* Payload);

	/** Returns the compilation payload for a Verse package (by Verse UPackage path), or null if none was created. */
	COREUOBJECT_API UVersePathRegistryPayload* FindCompilationPayload(FName VersePackagePath);

	/** Drops all compilation payloads. Call once per build, unconditionally, after compilation ends. */
	COREUOBJECT_API void ClearCompilationPayloads();

private:
	friend struct ::FVersePathVisitor;
	friend class ::FSolarisIde;
	friend class ::FSolarisRuntime;
	friend class ::FVersePathRegistryTestsBase;
	friend class ::FVersePathRegistryBenchmarksBase;
	friend class ::FVerseSubobjectAccessTestRegistryHelper;
	friend class ::FVerseTestScriptCookedRegistry;
	friend class ::FEntityTest::FEntityAccessSpecifierBenchmarkFixture;
	friend class ::FVerseSubobjectPrefabAccessTests::FVerseSubobjectPrefabAccessTestFixture;
	friend class ::FEntityTestHelpers::FScopedVerseCaller;
	friend class FRegistryBuilder;
	friend class UVersePathRegistryPayload;

	// The registry is meant to be a reflection of what is compiled and should only be populated from certain sources.
	// Start registry writing methods
	/////////////////////////////////

	/**
	* Appends the paths from the provided builder into the registry. Paths already in the registry are reconciled in
	* place and keep their handles. New paths are reported in AddedPaths. Paths the package registered before but the
	* builder no longer describes are removed and reported in RemovedPaths. Paths whose own data or derived state
	* changed (e.g. an inherited EpicInternalScope flip) are reported in UpdatedPaths, and unchanged paths are not
	* reported. The builder can append to existing nodes in the registry by
	* referring to those paths directly.
	*/
	COREUOBJECT_API void RegisterPackagePaths(FRegistryBuilder& Builder, FRegistryEvents* OutEvents = nullptr);

	/**
	* Appends a set of package builders as a single batch. The builders are keyed by package name, so a batch
	* can never contain two builders for the same package. Prefer this over multiple single builder Append calls
	* when registering many package builders at once. Paths are reconciled and reported as for a single builder. A path
	* that moves from one package to another within the batch keeps its handle and is only reported if its data changed.
	*/
	COREUOBJECT_API void RegisterPackagePaths(TSet<FRegistryBuilder>& Builders, FRegistryEvents* OutEvents = nullptr);

	/**
	* Removes all paths that were registered for the provided package name. Paths to modules
	* referenced by other packages are preserved. Removed paths are recorded in the FRegistryEvents if provided.
	* Only unregister a package on its own when no registered package refers to its paths. Otherwise unregister it in a
	* batch with the packages that refer to it.
	*/
	COREUOBJECT_API void UnregisterPackagePaths(const FName PackageName, FRegistryEvents* OutEvents = nullptr);

	/**
	* Removes all paths that were registered for the provided package names as one mutation with a single broadcast, so
	* packages that refer to each other can leave together, in any order, without any remaining path referencing a freed
	* one. Paths to modules referenced by packages outside the batch are preserved. Removed paths are recorded in the
	* FRegistryEvents if provided.
	*/
	COREUOBJECT_API void UnregisterPackagePaths(TConstArrayView<FName> PackageNames, FRegistryEvents* OutEvents = nullptr);

	/**
	* Queues PackageName to be unregistered by the next FlushPendingUnregisters. The global registry flushes once garbage
	* collection has purged everything it collected, so packages collected together are unregistered in one batch and none
	* is left referencing another's freed paths in between. Registering the package again before the flush cancels it.
	*/
	COREUOBJECT_API void QueueUnregisterPackagePaths(const FName PackageName);

	/**
	* Unregisters every queued package as one mutation with a single broadcast. Removed paths are recorded in the
	* FRegistryEvents if provided.
	*/
	COREUOBJECT_API void FlushPendingUnregisters(FRegistryEvents* OutEvents = nullptr);

	// End registry writing methods
	/////////////////////////////////


	// Methods below are expected to have thread safety handled by the caller
	//////////////////////////////////////////////////////////////////////////

	/** Converts verse paths to their FPathHandle index if the paths are valid. If either path is invalid, returns false, otherwise true. */
	const bool TryGetContextAndTargetIndicesNoLock(const UE::Core::FWeakVersePath ContextVersePath, const UE::Core::FWeakVersePath TargetVersePath,
		uint32& OutContextIndex, uint32& OutTargetIndex) const;


	// Start accessibility methods
	//////////////////////////////
	enum class EAccessType
	{
		Read,		// Read Access. By default, all fields are immutable in Verse unless marked as IsVar
		Write,		// Write access. Only applicable to Targets that are IsVar()
		Construct	// Type construction access. Only applicable to Targets that are EPathKind::Class
	};
	/** Checks the target's access level and then the read access of every definition enclosing it, as CScope::CanAccess recurses. */
	[[nodiscard]] bool CanAccessNoLock(const uint32 ContextIndex, const uint32 TargetIndex, EAccessType AccessType) const;

	/** Checks only the target's own access level for AccessType, not the definitions enclosing it. */
	[[nodiscard]] bool CanAccessDefinitionNoLock(const uint32 ContextIndex, const uint32 TargetIndex, EAccessType AccessType) const;

	/** Implementation of the public CanAccessDynamicField, once the caller holds the lock and the interval labels are valid. */
	[[nodiscard]] bool CanAccessDynamicFieldNoLock(const UE::Core::FWeakVersePath ContextVersePath, const UE::Core::FWeakVersePath DeclaringClassVersePath, const EVerseAccessLevel AccessLevel, TConstArrayView<UE::Core::FStrongVersePath> ScopePaths) const;

	/** Protected access: is the context class or interface the target one, or a subclass, sub-interface or implementor of it. Either index may be null. */
	[[nodiscard]] bool IsProtectedAccessibleNoLock(const uint32 ContextClassOrInterfaceIndex, const uint32 TargetClassOrInterfaceIndex) const;

	/**
	* Shared implementation of the public CanRead/CanWrite/CanConstruct read entry points.
	* Hot path (interval labels valid): CanAccessNoLock. Can fallback to cold path if bIntervalLabelsValid==false
	* Cold path (first read after a registration invalidates the labels): O(N) RebuildIntervalLabelsNoLock, then CanAccessNoLock.
	*/
	[[nodiscard]] bool CanAccessLazy(const UE::Core::FWeakVersePath ContextVersePath, const UE::Core::FWeakVersePath TargetVersePath, EAccessType AccessType) const;
	[[nodiscard]] bool CanAccessLazy(const FPathHandle ContextHandle, const FPathHandle TargetHandle, EAccessType AccessType) const;

	/** Is the context module the same as, or a child (descendant) of, the target module -- i.e. is TargetIndex an
	 *  ancestor-or-equal of ContextIndex in the parent tree (e.g. context /A/B/C with target /A/B returns true).
	 *  O(1) when the Euler-tour interval labels are valid (BakedEnter/BakedExit), otherwise falls back to the raw walk.
	 */
	[[nodiscard]] bool IsModuleSameOrChildOfNoLock(const uint32 ContextIndex, const uint32 TargetIndex) const;

	/** Walk up ContextIndex's parent chain looking for TargetIndex (O(depth)). TargetIndex is ancestor-or-equal of
	 *  ContextIndex iff this returns true. Drives the ancestor-parity test and is the dirty-state fallback for IsModuleSameOrChildOfNoLock.
	 */
	[[nodiscard]] bool IsModuleSameOrChildOfRawNoLock(const uint32 ContextIndex, const uint32 TargetIndex) const;

	/** Returns the nearest enclosing module for Index. */
	[[nodiscard]] uint32 GetModuleNoLock(const uint32 Index) const;
	/** Walk up the parent chain looking for the nearest module. Drives the bake of BakedModuleIndex. */
	[[nodiscard]] uint32 GetModuleRawNoLock(const uint32 Index) const;

	/** Returns the nearest enclosing class/interface for Index. */
	[[nodiscard]] uint32 GetScopeClassOrInterfaceNoLock(const uint32 Index) const;
	/** Walk up the parent chain looking for the nearest class or interface. Drives the bake of BakedScopeClassOrInterface. */
	[[nodiscard]] uint32 GetScopeClassOrInterfaceRawNoLock(const uint32 Index) const;

	/** Walk up the parent chain, stopping at the first non-live parent handle, for the nearest strict ancestor whose read access isn't
	 *  Public, or FPathHandle::Null.Index. Drives the bake of BakedNonPublicAncestor. */
	[[nodiscard]] uint32 GetNonPublicAncestorRawNoLock(const uint32 Index) const;

	/** Returns the baked nearest strict ancestor whose read access isn't Public, or FPathHandle::Null.Index. */
	[[nodiscard]] uint32 GetNonPublicAncestorNoLock(const uint32 Index) const;

	/** 
	* Return the index for the path that represents the logical scope for Index.
	* If Index points to a path that is already a logical scope, Index is returned, otherwise the parent scope is returned.
	*/
	[[nodiscard]] uint32 GetLogicalScopeNoLock(const uint32 Index) const;

	/** Is Context the same class or a child (subclass) of Target -- i.e. is TargetIndex a super-ancestor-or-equal of
	 *  ContextIndex in the single-inheritance ClassSuper tree. O(1) when the Euler-tour class interval labels are valid
	 *  (BakedClassEnter/BakedClassExit) otherwise falls back to the raw ClassSuper walk.
	 */
	[[nodiscard]] bool IsClassNoLock(uint32 ContextIndex, uint32 TargetIndex) const;

	/** Walk up ContextIndex's ClassSuper chain looking for TargetIndex (O(depth), with a cycle guard). TargetIndex is a
	 *  super-ancestor-or-equal of ContextIndex iff this returns true. Drives the class-ancestor-parity test and is the
	 *  dirty-state fallback for IsClassNoLock.
	 */
	[[nodiscard]] bool IsClassRawNoLock(uint32 ContextIndex, uint32 TargetIndex) const;

	/** Is Context the same interface or a child interface of Target. */
	[[nodiscard]] bool IsInterfaceNoLock(uint32 ContextIndex, uint32 TargetIndex) const;

	/** Does path at ContextIndex implement the interface at TargetIndex. */
	[[nodiscard]] bool IsInterfaceImplementorNoLock(uint32 ContextIndex, uint32 TargetIndex) const;
	// End accessibility methods
	////////////////////////////


	/** Returns whether the provided handle is valid for use in the registry. */
	[[nodiscard]] bool IsValidHandleNoLock(FPathHandle Handle) const;
	/** Index of the module Scope names, or FPathHandle::Null.Index while no path with that name is registered. */
	[[nodiscard]] uint32 ResolveScopeIndexNoLock(const FScopeAccessPath& Scope) const;

	/** Shrinks the registry's internal storage to the smallest storage required for the elements being stored. */
	void ShrinkNoLock();

	/**
	* Recomputes all derived navigation arrays from PathDatas. Used by Empty()/the constructor and as a full-rebuild fallback.
	* If OutEpicInternalFlipped is non-null, live paths whose inherited EpicInternalScope flag changed are appended to it
	* so the caller can report them as updated.
	*/
	void BakeDerivedDataNoLock(TArray<FPathHandle>* OutEpicInternalFlipped = nullptr);

	/**
	* Incrementally updates the derived navigation arrays (BakedModuleIndex / BakedScopeClassOrInterface / BakedNonPublicAncestor)
	* after an append. Each added and updated path is re-baked with its whole subtree, since baked values depend on a node's
	* Kind and ancestor chain. Interval labels are invalidated for lazy rebuild. Produces the same result as
	* BakeDerivedDataNoLock in O(affected) instead of O(live paths). A cull removes whole subtrees, so no remaining path
	* has a freed ancestor and nothing outside the added and updated subtrees goes stale.
	*/
	void BakeDerivedDataForAffectedNoLock(TConstArrayView<FPathHandle> AddedHandles, TConstArrayView<FPathHandle> UpdatedHandles,
		TArray<FPathHandle>* OutEpicInternalFlipped = nullptr);

	/**
	* Rebuilds the Euler-tour interval labels (BakedEnter/BakedExit) that make IsModuleSameOrChildOfNoLock O(1). Performs an
	* iterative enter/exit DFS over the parent forest (Roots + ParentToChildren), assigning a monotonically increasing counter
	* on first visit (Enter) and after all descendants (Exit). A node's [Enter,Exit] strictly contains all descendants. A final
	* sweep labels any still-unvisited live node.
	* Sizes the arrays to PathDatas.Num() and sets bIntervalLabelsValid = true. O(live paths).
	* const (mutates only the mutable label cache) so the const read entry points can lazily rebuild under a write lock.
	*/
	void RebuildIntervalLabelsNoLock() const;

	/** Allocates a FPathHandle. Thread-safety must be handled by the caller. */
	FPathHandle AllocateHandleNoLock();

	/** Frees an allocated FPathHandle for recycling. Thread-safety must be handled by the caller. */
	void FreeHandleNoLock(const uint32 Index);

	/** Returns the handle for the provided verse path. Thread-safety must be handled by the caller. */
	[[nodiscard]] FPathHandle FindPathNoLock(const UE::Core::FWeakVersePath VersePath) const;

	/**
	* When adding paths from a batch of builders, any internal references via path string are set to the equivalent handle
	* reference from the registry. The path descriptor for AddedHandle is looked up in Builders for the builder that defines it.
	*/
	void FixupAddedPathInternalReferencesNoLock(TConstArrayView<FRegistryBuilder*> Builders, FPathHandle AddedHandle);

	/**
	* Unregisters PackageNames, and every queued package when bFlushPending, as one mutation with a single broadcast.
	*/
	void UnregisterPackagesInternal(TConstArrayView<FName> PackageNames, bool bFlushPending, FRegistryEvents* OutEvents);

	/** Appends an array of builders to the registry. The caller must not pass two builders with the same package name. */ 
	void AppendBuilders(TConstArrayView<FRegistryBuilder*> Builders, FRegistryEvents* OutEvents);

	/** 
	 * True iff Existing already matches Desc in the path's own data, which is Kind, the three access levels, Flags (excluding
	 * the derived EpicInternalScope), and its own references compared by path identity (Parent, ClassSuper/TypeAliasTarget,
	 * Interfaces, and the three ScopeAccessPaths lists). Children and the handles of referenced paths are not compared.
	 * Only call on settled PathData, which must not contain the transient {0,1} parent sentinel written in AddSubtreeNoLock.
	 * Desc handle references are compared as FixupAddedPathInternalReferencesNoLock will resolve them, so a reference to a
	 * path that will not be registered after the batch's add phase (not registered now and absent from every builder in
	 * Builders) compares as null (single references) or omitted (Interfaces). Scope grants are stored by path, so they
	 * compare as given.
	 */
	[[nodiscard]] bool PathDataMatchesDescNoLock(const FPathData& Existing, const FRegistryBuilder::FPathDesc& Desc,
		TConstArrayView<FRegistryBuilder*> Builders) const;

	/**
	* Copies the path's own data fields from Src into Dest (Kind, the three access levels, and Flags with EpicInternalScope
	* stripped), then recomputes the derived EpicInternalScope flag. Does not touch Dest.Path, any reference field
	* (Parent/ClassSuper/Interfaces) or the scope grants.
	*/
	void AssignOwnFieldsNoLock(FPathData& Dest, const FRegistryBuilder::FPathDesc& Src);

	/**
	* Returns the inherited EpicInternalScope value for a live path, which is true if the path or any ancestor on its settled parent
	* chain is a declared Epic-internal capable root. Walks up by handle, so the result does not depend on reconcile visit
	* order and covers descendants contributed by other packages. O(depth).
	*/
	[[nodiscard]] bool ComputeEpicInternalScopeNoLock(const uint32 Index) const;

	/** Sets or clears a path's EpicInternalScope flag from ComputeEpicInternalScopeNoLock(Index). Returns true iff the flag bit changed. */
	bool ApplyEpicInternalScopeNoLock(const uint32 Index);

	/**
	* Re-derives EpicInternalScope for every live path. O(live * depth). If OutFlipped is non-null, paths whose flag
	* changed are appended to it.
	*/
	void BakeEpicInternalScopeNoLock(TArray<FPathHandle>* OutFlipped = nullptr);

	/** Records PackageName as a referencer of the module at ModulePath (module reference counting). */
	void AddModuleReferenceNoLock(const UE::Core::FWeakVersePath ModulePath, const FName PackageName);

	/**
	* Drops PackageName from the referencer set of the module at ModulePath, removing the map entry when the set becomes empty.
	* Returns true iff other packages still reference the module, i.e. it must be kept alive.
	*/
	bool RemoveModuleReferenceNoLock(const UE::Core::FWeakVersePath ModulePath, const FName PackageName);

	/**
	* Removes a single node from the registry and records its handle in RemovedHandlesToPath (if absent). The handle is
	* captured before FreeHandleNoLock so the recorded {Index, Generation} matches the handle consumers were given.
	*/
	void RemoveNodeNoLock(const uint32 Index, const UE::Core::FWeakVersePath Path,
		TMap<FPathHandle, UE::Core::FStrongVersePath>& RemovedHandlesToPath);

	/**
	* Reconciles the builder subtree rooted at BuilderParentId against the registry. A path already in the registry keeps
	* its index and handle. If its own data differs from the descriptor (PathDataMatchesDescNoLock) its own fields are
	* overwritten in place and the handle is appended to UpdatedHandles. New paths are allocated and appended to
	* AddedHandles. Children are always reconciled. Reference fields of added/updated paths are left for
	* FixupAddedPathInternalReferencesNoLock. Returns the index of the reconciled subtree root (which is not necessarily a
	* registry root). Builders is the whole batch being appended, used to tell which referenced paths will be registered.
	*/
	uint32 AddSubtreeNoLock(const FRegistryBuilder& Builder, const FSetElementId BuilderParentId,
		TConstArrayView<FRegistryBuilder*> Builders, TArray<FPathHandle>& AddedHandles, TArray<FPathHandle>& UpdatedHandles);

	/**
	* Culls registry paths previously contributed by the builder's package that no builder in Builders describes, preserving
	* shared-module reference counting. Paths still described keep their handle (reconciled by AddBuilderPathsNoLock), so a path
	* that moves to another package in the same batch is not removed and re-added.
	*/
	void CullBuilderPathsNoLock(FRegistryBuilder& Builder, TConstArrayView<FRegistryBuilder*> Builders,
		TMap<FPathHandle, UE::Core::FStrongVersePath>& RemovedHandlesToPath);

	/**
	* When VersePathRegistry.ReportStaleReferences is set, logs a warning for each Parent, ClassSuper or Interface reference a
	* live path still holds to a handle in CulledHandles. Those references come from the compiler, and a dependent package is
	* recompiled and unregistered together with its dependencies, so a hit is input corruption. Scope grants are stored by path
	* and can name an unregistered module, so they are not checked. Walks every live path, which is why it is off by default.
	*/
	void ReportReferencesToCulledNoLock(const TMap<FPathHandle, UE::Core::FStrongVersePath>& CulledHandles) const;

	/**
	* Adds/updates all of a builder's paths without fixing up internal references, so call
	* FixupAddedPathInternalReferencesNoLock on the added and updated handles afterwards. Builders is the whole batch being
	* appended (Builder is one of them).
	*/
	void AddBuilderPathsNoLock(FRegistryBuilder& Builder, TConstArrayView<FRegistryBuilder*> Builders,
		TArray<FPathHandle>& AddedHandles, TArray<FPathHandle>& UpdatedHandles);

	/**
	* Removes the path at index Parent and all paths that have a FPathData.Parent chain that leads back to Parent from the registry.
	* Modules are reference counted and only removed once their last referencing package drops them. A path described by any
	* builder in Builders is kept. Removed nodes are appended to RemovedHandlesToPath. Returns true when the Parent was removed.
	*/
	bool RemoveSubtreeNoLock(const uint32 Parent, const FRegistryBuilder& Builder, TConstArrayView<FRegistryBuilder*> Builders,
		TMap<FPathHandle, UE::Core::FStrongVersePath>& RemovedHandlesToPath);

	/**
	* Recursively removes paths under a non-module subtree root that no builder in Builders describes. Described nodes keep their
	* handle and only their undescribed descendants are removed. Returns true if Index itself was removed.
	*/
	bool CullNonModuleSubtreeNoLock(const uint32 Index, const FRegistryBuilder& Builder, TConstArrayView<FRegistryBuilder*> Builders,
		TMap<FPathHandle, UE::Core::FStrongVersePath>& RemovedHandlesToPath);

	/**
	* Collects all modules and all roots of non-module sub-trees (e.g. a class but not its data members).
	*/
	void CollectPackageRoots(const FRegistryBuilder& Builder, TSet<uint32>& OutPackageRoots);

	/** Returns the module path to referencing package map. Used for internal validation only. */
	[[nodiscard]] const TMap<UE::Core::FWeakVersePath, TSet<FName>>& GetModuleToReferencingPackages();

	mutable UE::FTransactionallySafeSharedMutex Lock;
	FOnVersePathRegistryUpdated OnRegistryUpdatedEvent;

	TMap<UE::Core::FStrongVersePath, uint32> PathToPathDataIndex;
	TArray<FPathData> PathDatas;
	// Each slot's generation, indexed in lockstep with PathDatas. Kept out of FPathData so the handle checks on the access
	// path, one per scope grant, read 4 bytes per slot instead of the slot's FPathData.
	TArray<uint32> Generations;
	// Derived navigation data, rebuilt by BakeDerivedDataNoLock() at the end of every registry mutation.
	// Indexed in lockstep with PathDatas. Free/invalid slots hold FPathHandle::Null.Index.
	// Consumed by the CanAccess path (via GetModuleNoLock / GetScopeClassOrInterfaceNoLock) to make those O(1).
	TArray<uint32> BakedModuleIndex;
	TArray<uint32> BakedScopeClassOrInterface;
	// Nearest strict ancestor whose read access isn't Public (FPathHandle::Null.Index if none), indexed in lockstep with PathDatas.
	// CanAccessNoLock follows it to check the definitions enclosing a target without visiting the public ones, which always grant.
	// It depends on every ancestor's access, so both bake paths rebuild it for a changed node's subtree.
	TArray<uint32> BakedNonPublicAncestor;

	// Euler-tour Data:
	// Euler-tour interval labels (indexed in lockstep with PathDatas) that make IsModuleSameOrChildOfNoLock O(1).
	// In CanAccess(), TargetIndex is ancestor-or-equal of ContextIndex iff BakedEnter[Target] <= BakedEnter[Context] && BakedExit[Context] <= BakedExit[Target].
	// Counter starts at 1 during the rebuild, so a 0 Enter marks a free/invalid/unvisited slot.
	// Valid only while bIntervalLabelsValid. Invalidated by incremental registration and lazily rebuilt on first read.
	// mutable so the const read entry points can lazily rebuild the cache under a write lock.
	mutable TArray<uint32> BakedEnter;
	mutable TArray<uint32> BakedExit;
	// Euler-tour interval labels for the single-inheritance class (ClassSuper) forest (indexed in lockstep with PathDatas),
	// built alongside BakedEnter/BakedExit by RebuildIntervalLabelsNoLock and gated by the same bIntervalLabelsValid flag.
	// They make IsClassNoLock O(1). In CanAccess(), TargetIndex is a super-ancestor-or-equal of ContextIndex iff
	// BakedClassEnter[Target] <= BakedClassEnter[Context] && BakedClassExit[Context] <= BakedClassExit[Target].
	// Counter starts at 1 during the rebuild, so a 0 Enter marks a free/invalid/unvisited slot.
	// mutable for the same lazy-rebuild-under-write-lock reason as the module labels.
	mutable TArray<uint32> BakedClassEnter;
	mutable TArray<uint32> BakedClassExit;
	// Signals Euler-tour intervals can be trusted/don't need a rebuild.
	mutable bool bIntervalLabelsValid = false;

	TArray<uint32> FreeList;

	// Hierarchy maintenance
	TSet<uint32> Roots;
	TMap<uint32, TSet<uint32>> ParentToChildren;

	// Modules can be defined by more than one package. 
	// As such we track per module path the set of registered package names that reference it. so a 
	// Once the last referencing package is removed, only then do we remove the module path from the registry.
	// Any path here will be in PathToPathDataIndex, so a weak key is safe.
	TMap<UE::Core::FWeakVersePath, TSet<FName>> ModuleToReferencingPackages;
	TMap<FName, TSet<uint32>> PackageToRoots;

	// Packages queued by QueueUnregisterPackagePaths and not yet flushed.
	TSet<FName> PendingUnregisterPackages;
	
	// These paths may be unique to what's in PathToPathDataIndex so we keep a strong reference
	TSet<UE::Core::FStrongVersePath> EpicInternalCapableRoots;

	static constexpr uint32 CompilationPayloadsBucketCount = 4;
	TStripedMap<CompilationPayloadsBucketCount, FName, TStrongObjectPtr<UVersePathRegistryPayload>> CompilationPayloads;
};

UCLASS(MinimalAPI, Hidden, notplaceable, hidedropdown, noteditinlinenew)
class UVersePathRegistryPayload : public UObject
{
	GENERATED_BODY()

public:
	static inline const TCHAR* PayloadObjectName = TEXT("VersePathRegistryPayload");

	/**
	* Package, and UPackage, whose payload registers every builtin Verse path. Builtins are defined by the Verse compiler, so they
	* cannot change without rebuilding it. Its paths are never unregistered, as any package loaded later can refer to them.
	*/
	static inline const TCHAR* BuiltinsPackageName = TEXT("/Engine/_Verse/BuiltinVersePaths");

	COREUOBJECT_API virtual void Serialize(FArchive& Ar) override;
	COREUOBJECT_API virtual void PreSave(FObjectPreSaveContext ObjectSaveContext) override;
	COREUOBJECT_API virtual void GetPreloadDependencies(TArray<UObject*>& OutDeps) override;
	COREUOBJECT_API virtual void BeginDestroy() override;
#if WITH_EDITORONLY_DATA
	static COREUOBJECT_API void AppendToClassSchema(FAppendToClassSchemaContext& Context);
#endif
	COREUOBJECT_API void SetBuilder(const FRegistryBuilder& InBuilder);

	/**
	* Sets the payload that registers the builtin paths this payload's paths refer to. Loading this payload loads and registers the
	* builtins payload first, so a cooked client resolves those references.
	*/
	COREUOBJECT_API void SetBuiltinsPayload(UVersePathRegistryPayload* InBuiltinsPayload);

	/**
	* Returns the serialized blob index for Path, or INDEX_NONE if the path is not part of this payload. Used at cook
	* time to stamp a VM object (VProcedure/VNativeProcedure/UVerseFunction) with the index of its own Verse path.
	*/
	[[nodiscard]] COREUOBJECT_API int32 GetPathIndex(const UE::Core::FWeakVersePath Path) const;

	/**
	* Returns the committed weak path for an index produced by GetPathIndex, or an invalid path if out of range.
	* Used at runtime to resolve a VM object's recorded index back to a live Verse path. The returned path stays
	* fresh for at least as long as this payload (which the VM object keeps alive) survives.
	*/
	[[nodiscard]] COREUOBJECT_API UE::Core::FWeakVersePath GetCommittedPath(const int32 Index) const;

	COREUOBJECT_API virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;
	
private:
	friend class ::FVerseTestScriptCookedRegistry;
	friend class UVersePathRegistryEditorOnlyData;

	/** Registers the loaded paths, plus editor only sidecar paths, if any. */
	void RegisterLoadedPackagePaths();

	[[nodiscard]] bool IsBuiltinsPayload() const;

	FRegistryBuilder Builder;

	UPROPERTY()
	TObjectPtr<UVersePathRegistryPayload> BuiltinsPayload;

#if WITH_EDITORONLY_DATA
	// Editor-optional sidecar carrying the stripped paths. Cooks filter this editor-only reference out of the runtime
	// package, so a loaded sidecar sets it from its own Serialize. The reference keeps the sidecar alive once set.
	UPROPERTY()
	TObjectPtr<UVersePathRegistryEditorOnlyData> EditorOnlyData;
#endif
};

/*
* Holds all stripped paths that are removed from the runtime UVersePathRegistryPayload.
* Lets a cooked editor register and resolve the full (pre-strip) Verse paths for a verse plugin
* while the runtime payload keeps only data needed for access checks. FVersePathStorage indices are from
* the full pre-strip index space, so a stripped index resolves here via the owning payload's CommittedIndices clear-rank (see GetStrippedPath).
*
* This is an editor-optional object. An -editoroptional cook writes it to the package's optional (.o) segment, which only
* a cooked editor with -editoroptional loads. Client/server runtimes never see it. The runtime payload
* holds no cooked reference to it, as a runtime object may not reference an optional one (SavePackage's PackageHarvester
* rejects that), so on load it hands itself to its outer payload from its Serialize. The payload registers both once
* every export of the package has serialized.
*/
UCLASS(Optional, Within=VersePathRegistryPayload, MinimalAPI, Hidden, notplaceable, hidedropdown, noteditinlinenew)
class UVersePathRegistryEditorOnlyData : public UObject
{
	GENERATED_BODY()

public:
	COREUOBJECT_API virtual void Serialize(FArchive& Ar) override;
	COREUOBJECT_API virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;
	
#if WITH_EDITORONLY_DATA
	/**
	* Snapshots the strippable descriptors (see FPathDesc::IsStrippable) from a full builder at save time, in registration
	* (== clear-bit) order.
	*/
	void InitFromBuilder(const FRegistryBuilder& SourceBuilder);
#endif

	/** Appends the stripped-away path descriptors to TargetBuilder so they register alongside the survivors. */
	void AppendDataDescsTo(FRegistryBuilder& TargetBuilder) const;

	/** Resolves the ClearRank-th stripped Data path, or an invalid path if ClearRank is out of range. */
	[[nodiscard]] COREUOBJECT_API UE::Core::FWeakVersePath GetStrippedPath(const int32 ClearRank) const;

	/** Drops the StrippedDataDescs once registered. Keeps StrippedDataPaths (registry-backed) for resolution. */
	void ResetAfterLoad();

private:
	// The stripped Data paths in clear-bit order, used to resolve a stripped index via its clear-rank.
	TArray<UE::Core::FWeakVersePath> StrippedDataPaths;
	// The same Data paths' full descriptors, used to register them alongside the survivors, then dropped after load.
	TArray<FRegistryBuilder::FPathDesc> StrippedDataDescs;
};

/**
* Storage for a serialized object's Verse path, shared by Verse objects.
*/
struct FVersePathStorage
{
	constexpr FVersePathStorage()
		: PathBlobIndex(INDEX_NONE)
	{
	}

	/** Records the blob index of this object's Verse path (looked up from the payload at compile/cook time). */
	void SetBlobIndex(const int32 BlobIndex)
	{
		PathBlobIndex = BlobIndex;
	}

	/** Returns the stored blob index (INDEX_NONE if none was recorded). */
	[[nodiscard]] int32 GetBlobIndex() const
	{
		return PathBlobIndex;
	}

	/**
	* Returns the Verse path for this storage using whichever Payload was serialized alongside FVersePathStorage.
	* Otherwise returns an invalid handle if there is no addressable Verse path.
	*/
	[[nodiscard]] COREUOBJECT_API UE::Core::FWeakVersePath GetWeakVersePath(const UObject* Payload) const;

	/**
	* Returns the path handle from the VersePathRegistry for this storage using whichever Payload was serialized alongside FVersePathStorage.
	* Otherwise returns an invalid handle if there is no addressable Verse path.
	*/
	[[nodiscard]] COREUOBJECT_API FPathHandle GetVersePathHandle(const UObject* Payload) const;

	/**
	* Serializes this storage to/from a UObject archive (e.g. UVerseClass/UVerseFunction). Payload is the owning object's
	* UVersePathRegistryPayload (may be null). Payload is consulted only on save and only if the representation needs it to
	* recover the persisted blob index. Call from the storage owner's Serialize().
	*/
	COREUOBJECT_API void Serialize(FArchive& Ar, const UObject* Payload);

	/**
	* Serializes this storage through a Verse VM structured-archive visitor (e.g. VProcedure/VNativeProcedure/VClass).
	* Payload has the same meaning as the FArchive overload. Call from the storage owning cell's SerializeImpl.
	*/
	template <typename TVisitor>
	void Serialize(TVisitor& Visitor, const UObject* Payload)
	{
		if (Visitor.IsLoading())
		{
			int32 LoadedBlobIndex = INDEX_NONE;
			Visitor.Visit(LoadedBlobIndex, TEXT("PathBlobIndex"));
			SetBlobIndex(LoadedBlobIndex);
		}
		else
		{
			int32 BlobIndexToSave = GetSerializedPathBlobIndex(Payload);
			Visitor.Visit(BlobIndexToSave, TEXT("PathBlobIndex"));
		}
	}

private:
	/** Returns the blob index to persist on save. */
	[[nodiscard]] COREUOBJECT_API int32 GetSerializedPathBlobIndex(const UObject* Payload) const;

	// Index into the payload's committed path table for this object's Verse path, or INDEX_NONE if it has none.
	int32 PathBlobIndex;
};

///////////////////////////////////////////////////////
// Inline implementations
///////////////////////////////////////////////////////
inline bool FPathHandle::IsNull() const
{
	return Index == Null.Index && (Generation & GenerationMask) == Null.Generation;
}

inline bool FPathData::IsVar() const
{
	return EnumHasAnyFlags(Flags, EFlags::Var);
}

inline bool FPathData::IsAbstract() const
{
	return EnumHasAnyFlags(Flags, EFlags::Abstract);
}

inline bool FPathData::IsFinal() const
{
	return EnumHasAnyFlags(Flags, EFlags::Final);
}

inline bool FPathData::IsEpicInternalScope() const
{
	return EnumHasAnyFlags(Flags, EFlags::EpicInternalScope);
}

inline bool FPathData::IsIgnoreAccessSpecifiers() const
{
	return EnumHasAnyFlags(Flags, EFlags::IgnoreAccessSpecifiers);
}

inline bool FPathData::IsIgnoreConstructorAccessSpecifier() const
{
	return EnumHasAnyFlags(Flags, EFlags::IgnoreConstructorAccessSpecifier);
}

inline bool FPathData::IsPreserve() const
{
	return EnumHasAnyFlags(Flags, EFlags::Preserve);
}

inline FOnVersePathRegistryUpdated& FVersePathRegistry::OnRegistryUpdated()
{
	return OnRegistryUpdatedEvent;
}

inline int32 FVersePathRegistry::Num() const
{
	TSharedLock<FTransactionallySafeSharedMutex> _(Lock);
	return PathToPathDataIndex.Num();
}

inline FPathHandle FVersePathRegistry::FindPathNoLock(const UE::Core::FWeakVersePath VersePath) const
{
	const uint32* Index = PathToPathDataIndex.FindByHash(GetTypeHashHelper(VersePath), VersePath);
	if (Index)
	{
		return { *Index, Generations[*Index] };
	}
	return FPathHandle::Null;
}

inline void FVersePathRegistry::ShrinkNoLock()
{
	PathToPathDataIndex.Shrink();
	PathDatas.Shrink();
	Generations.Shrink();
	Roots.Shrink();
	FreeList.Shrink();
}

inline FPathHandle FVersePathRegistry::AllocateHandleNoLock() 
{
	uint32 Index;
	if (!FreeList.IsEmpty())
	{
		Index = FreeList.Last();
		FreeList.Pop();
	}
	else
	{
		Index = PathDatas.Num();
		PathDatas.AddDefaulted();
		Generations.Add(0);
	}
	return { Index, Generations[Index] };
}

inline void FVersePathRegistry::FreeHandleNoLock(const uint32 Index)
{
	check(Index < (uint32)Generations.Num());
	check((Generations[Index] & FPathHandle::GenerationMask) + 1 < FPathHandle::GenerationMask);
	Generations[Index]++;
	// Scope grants hold strong paths, which would keep the granted paths alive until the slot is reused.
	FPathData& PathData = PathDatas[Index];
	PathData.ReadScopeAccessPaths.Empty();
	PathData.WriteScopeAccessPaths.Empty();
	PathData.ConstructorScopeAccessPaths.Empty();
	FreeList.Push(Index);
	// Note: the rest of the slot's FPathData (Kind/Parent/...) is intentionally left stale.
	// Consequently the baked derived arrays and the raw walks are only guaranteed to agree for live indices
	// (BakeDerivedDataNoLock defaults freed slots to FPathHandle::Null.Index, whereas GetModuleRawNoLock would
	// walk the stale data). The access path never passes a non-live index to the baked getters, so this is safe.
}

inline bool FVersePathRegistry::IsValidHandleNoLock(FPathHandle Handle) const
{
	const uint32 Index = Handle.Index;
	if (Index == FPathHandle::Null.Index || Index >= (uint32)Generations.Num())
	{
		return false;
	}

	const uint32 Generation = Handle.Generation & FPathHandle::GenerationMask;
	const uint32 ActualGeneration = Generations[Index];
	if (Generation != ActualGeneration)
	{
		return false;
	}
	return true;
}

inline uint32 FVersePathRegistry::ResolveScopeIndexNoLock(const FScopeAccessPath& Scope) const
{
	// A slot keeps its generation until it is freed, so a current cached handle still names Scope.Path.
	if (IsValidHandleNoLock(Scope.CachedHandle))
	{
		return Scope.CachedHandle.Index;
	}
	return FindPathNoLock(Scope.Path).Index;
}

inline bool FVersePathRegistry::IsValidHandle(FPathHandle Handle) const
{
	TSharedLock<FTransactionallySafeSharedMutex> _(Lock);
	return IsValidHandleNoLock(Handle);
}

inline const TMap<UE::Core::FWeakVersePath, TSet<FName>>& FVersePathRegistry::GetModuleToReferencingPackages() 
{ 
	return ModuleToReferencingPackages; 
}

inline bool FRegistryBuilder::FPathDesc::IsStrippable() const
{
	return Kind == EPathKind::Data && !EnumHasAnyFlags(Flags, EFlags::Preserve);
}

inline bool FRegistryBuilder::Find(const UE::Core::FWeakVersePath VersePath, FPathDesc& OutPathDesc) const
{
	if (const FPathDesc* PathDesc = PathDescs.FindByHash(GetTypeHashHelper(VersePath), VersePath))
	{
		OutPathDesc = *PathDesc;
		return true;
	}
	return false;
}

inline const FRegistryBuilder::FPathDesc& FRegistryBuilder::FindChecked(const UE::Core::FWeakVersePath VersePath) const
{
	const FPathDesc* PathDesc = PathDescs.FindByHash(GetTypeHashHelper(VersePath), VersePath);
	check(PathDesc);
	return *PathDesc;
}

inline bool FRegistryBuilder::Contains(const UE::Core::FWeakVersePath VersePath) const
{
	return PathDescs.ContainsByHash(GetTypeHashHelper(VersePath), VersePath);
}

inline void FRegistryBuilder::Reserve(const int32 Num)
{
	PathDescs.Reserve(Num);
}

inline int32 FRegistryBuilder::Num() const
{
	return PathDescs.Num();
}

inline void FRegistryBuilder::Empty()
{
	PathDescs.Empty();
	RegistrationOrder.Empty();
	EpicInternalCapableRoots.Empty();
	Roots.Empty();
	ParentToChildren.Empty();
	PathToSerializedIndex.Empty();
	CommittedPaths.Empty();
	CommittedIndices.Empty();
	bRebuildHierarchy = false;
}

inline void FRegistryBuilder::ResetAfterLoad()
{
	PathDescs.Empty();
	RegistrationOrder.Empty();
	EpicInternalCapableRoots.Empty();
	Roots.Empty();
	ParentToChildren.Empty();
	PathToSerializedIndex.Empty();
	bRebuildHierarchy = false;
	// Note: CommittedPaths and CommittedIndices are intentionally not cleared. A UVersePathRegistryPayload calls
	// ResetAfterLoad() after registering its paths, but payload referencers must still resolve a CommittedPaths index
	// (including testing the index map for stripped Data indices).
}

inline const FName FRegistryBuilder::GetPackageName() const
{
	return PackageName;
}

inline void FRegistryBuilder::SetPackageName(const FName InPackageName)
{
	PackageName = InPackageName;
}

} // namespace UE::VersePathRegistry