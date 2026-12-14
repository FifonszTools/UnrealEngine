// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessUpgrade.h"
#include "NessBuild.h"
#include "NessInternalBind.h"
#include "NessInternalRead.h"
#include "NessRead.h"
#include "Containers/CompactSet.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/StaticArray.h"

namespace Ness::Upgrade
{

class FEnumLoosener;
struct FEnumTransformation;
class FInstanceUpgrader;
struct FMatchHelper;
struct FLinkPlan;
struct FMidDecomposedTarget;
struct FMidDecomposition;
struct FOps;
struct FPendingOps;
class FRangeUpgrader;
struct FSchemaCache;
class FItemExtractor;
struct FVersionUpgrades;

////////////////////////////////////////////////////////////////////////////////////////////////

struct FEnumeratorIndexer : private TSet<FNameId>
{
	FEnumeratorIndexer() {}
	FEnumeratorIndexer(TSet<FNameId>&& DeclaredOrder) : TSet<FNameId>(MoveTemp(DeclaredOrder)) {}

	FEnumeratorId		Index(FNameId Member)					{ return { IntCastChecked<uint16>(Add(Member).AsInteger()) }; }
	FNameId				Resolve(FEnumeratorId Parameter) const	{ return Get(FSetElementId::FromInteger(Parameter.Idx)); }
};

using FParameterIdSet = TSet<FOptionalMemberId>;
struct FParameterIndexer : private FParameterIdSet
{
	FParameterIndexer() {}
	FParameterIndexer(FParameterIdSet&& DeclaredOrder) : FParameterIdSet(MoveTemp(DeclaredOrder)){}

	FParameterId		Index(FMemberId Member)					{ return Index(ToOptional(Member)); }
	FParameterId		Index(FOptionalMemberId Member)			{ return { IntCastChecked<uint16>(Add(Member).AsInteger()) }; }
	FParameterId		IndexSuper()							{ return { IntCastChecked<uint16>(Add(NoId).AsInteger()) }; }
	
	//FParameterId		Reindex(FOptionalMemberId Member) const;
	FOptionalMemberId	Resolve(FParameterId Parameter) const	{ return int32(Parameter.Idx) < Num() ? Get(FSetElementId::FromInteger(Parameter.Idx)) : NoId; }	
	uint32				Num() const								{ return uint32(TSet<FOptionalMemberId>::Num()); }
};

class FLooseIndexers
{
public:
	FLooseIndexers(const IDeclarations& Types) : Declarations(Types) {}

	FEnumeratorIndexer&			Get(FEnumId Id);
	FParameterIndexer&			Get(FDeclId Id);
	const FEnumeratorIndexer&	Get(FEnumId Id) const									{ return const_cast<FLooseIndexers&>(*this).Get(Id); }
	const FParameterIndexer&	Get(FDeclId Id) const									{ return const_cast<FLooseIndexers&>(*this).Get(Id); }
//	void						Drop(FEnumId Id)										{ Enums.Remove(Id); }
//	void						Drop(FDeclId Id)										{ Structs.Remove(Id); }

private:
	TMap<FDeclId, TUniquePtr<FParameterIndexer>>	Structs;
	TMap<FEnumId, TUniquePtr<FEnumeratorIndexer>>	Enums;
	const IDeclarations&							Declarations;
};

////////////////////////////////////////////////////////////////////////////////////////////////

struct FLooseParameter
{
	FParameterId						Name;
	FLooseType							Type;
};

////////////////////////////////////////////////////////////////////////////////////////////////

// ~FLooseParameter with out parameter specific metadata
struct FOutParameter
{
	FParameterId						Name;
	uint8								NumInners = 0;	// Named struct members or enumerators/flags
	uint8								RecompIdx = 0;	// Only for enums with NumInners > 0
	uint8								MatchFrom = 0;	// Only for op outputs: first of Name's matches to scan, earlier ones belong to this or earlier ops
	uint8								Injector = 0;	// Only for injections: indexes the inner's FVersionUpgrades::GetInjectors()
	uint16								Decomp = 0;		// Only for injections: indexes FVersionUpgrades::GetDecompositions() and FInstanceUpgrader::Parked
	FLooseType							Type;
};

inline bool IsInjection(FLooseType Type)
{
	return Type.SomeMembersParameter && Type.InnermostIsStruct() && Type.InnermostType.Struct.IsDecomposed;
}

inline FLooseType InnermostOf(FLooseType Type)
{
	Type.NumRanges = 0;
	return Type;
}

////////////////////////////////////////////////////////////////////////////////////////////////

struct FLooseSchema
{
	uint16 								Version = 0;
	uint16								NumMembers = 0;
	FLooseParameter						Members[0]; // Including super

	TConstArrayView<FLooseParameter>	GetMembers() const { return MakeArrayView(Members, NumMembers); }
};

//////////////////////////////////////////////////////////////////////////////////////////////////

// FLooseMetadata::IsSet, IsFullyUpgraded and !!InnermostSchema
enum class ELooseState : uint8 { Unset, Source, Loose, UpgradedLoose };

// Struct-specific loose member
struct FStructMember
{
	FDeclId					Id;
	FOptionalStructSchemaId	Schema;	// @invariant !!Schema == (State == ELooseState::Source)
	FParameterId			Name;
	uint16					Version;
	ELooseState				State;
	EMismatch				Mismatch;
	uint64					Num;	// Num loose members or FByteReader::CheckableBytes (0 in shipping config)
	FStructData				Data;
};

// Enum-specific loose member
struct FEnumMember
{
	FEnumId					Id;
	FOptionalEnumSchemaId	Schema;
	FParameterId			Name;
	uint16					Version;
	ELooseState				State;
	uint8					FlagMode : 1;
	uint16					Num;
	FEnumData				Data;
};

// Range-specific loose member
struct FRangeMember
{
	FLooseType				Type;
	FLooseMetadata			Meta;
	FRangeData				Data;
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Nameless loosened struct
struct FLooseStruct
{
	FDeclId					Id;
	uint16					Version;
	uint16					Num;
	FLooseMember*			Members;
};

////////////////////////////////////////////////////////////////////////////////////////////////

class FEnumLooseners
{
	const FEnumTransformation*		Data; 
	uint32							NumStructs;
	uint32							NumSchemas;

public:
	FEnumLooseners(TConstArrayView<FEnumTransformation> Xforms, uint32 InNumStructs);
	const FEnumLoosener&			operator[](FEnumSchemaId Id) const;
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Source struct reader producing loose members
class FLooseMemberReader : protected FMemberReader
{
public:
	FLooseMemberReader(const FLooseSchema& LooseSchema, FStructView Source, FEnumLooseners InLooseners, FScratchAllocator& InScratch);

	using FMemberReader::			HasMore;
	FLooseParameter					Peek() const;		//@pre HasMore()
	FLooseValue						Grab();				//@pre HasMore()

private:
	const FLooseParameter*			Parameters;
	FScratchAllocator&				Scratch;
	FEnumLooseners					Looseners;

	FRangeMember					ToLooseRange(FParameterId Name, FLooseType Type, FRangeView Range);
	FLooseNestedRange*				LoosenRanges(FNestedRangeView Range);
};

////////////////////////////////////////////////////////////////////////////////////////////////

class FOptionalVersion
{
	uint16 No = 0xFFFF;
public:
	FOptionalVersion() = default;
	FOptionalVersion(FNullOpt) {}
	FOptionalVersion(uint16 Version) : No(Version) { check(*this); }

	explicit operator	bool() const	{ return No != 0xFFFF; }
	uint16				Get() const		{ check(*this); return No; }
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Small index range, max 255 items of a max 16.7M item range
struct FMiniSlice
{
	FMiniSlice(uint32 I, uint32 N) : Idx(I), Num(N) { check(Idx == I && Num == N); }

	uint32 		Idx : 24;
	uint32		Num : 8;
};

// Compiled op and metadata
struct FOp
{
	Op 			Function;
	FMiniSlice	Outputs;
	uint8		NumOptionalInputs;
	uint8		NumRequiredInputs;
	uint16		OptionalInputIdx;

	int32		NumInputs() const { return NumOptionalInputs + NumRequiredInputs; }
};

// What a named and typed member value is given to. The matches of a name form a timeline that
// a value travels from the first match its writer can reach until some match consumes it:
// * Op and Decomp feed this struct's own ops
// * Extract lets an outer op steal the value, or copy it and let it travel on
// * Inject marks where an outer op injects a value. Values reaching the mark are withheld until the injector
//   has run or been flushed past. They're then discarded in favor of the injected value or released to travel on.
enum class EMatch : uint8 { Op, Decomp, Extract, Inject };

union FMatchIdx
{
	uint16		Op;			// Indexes FVersionUpgrades::GetOps()
	uint16		Decomp;		// Indexes FVersionUpgrades::GetDecompositions()
	uint16		Extract;	// Indexes FRoutes::Members
	uint16		Inject;		// Indexes FRoutes::GetWithheld() and FRoutes::GetInjections()
};

// Note: Can be extended to at 14 bits using 2 bits for EMatch
union FPartIdx
{
	uint8		Input;		// Indexes op input parameters (FIn)
	uint8		Target;		// Indexes extraction targets (FDecomposedTarget), or injectors for EMatch::Inject
};

struct FMemberMatch
{
	FLooseType	Type;		// IsDecomposed is only set for an Inject mark that forwards members into an inner struct
	FMatchIdx	Dest;
	FPartIdx	Part;
	EMatch		What;
};

inline constexpr uint16 FlushAllOps = 0xFFFF;
inline constexpr uint16 NoOp = 0xFFFF;

// An outer op parameter that extracts members from or injects members into an inner struct
// Extraction targets are indexed by FPartIdx::Target, injectors by FOutParameter::Injector
struct FDecomposedTarget
{
	FMatchIdx	Dest;				// Outer op that extracts or injects, or the outer's own extracted or injected member that it forwards
	FPartIdx 	Part;
	EMatch		What : 2;			// Op, or Extract / Inject when the outer forwards to its own outer
	uint8		Optional : 1;
	EAccess		Access : 5;			// Never EAccess::WholeValue
	uint16		NumMembers;			// > 0
	uint16		NumFlushes;			// Extraction only: Inner ops to flush before missing members are known absent
};

// Help access input struct members and enumerators in FMemberList order and upgrade/loosen them first
struct FDecomposedSplit
{
	uint16		TotalMembers;		// Sum of members of all extraction targets
	uint16		TotalInjected;		// Sum of members of all injectors
	uint16		LastEmitter;		// Last op of the direct outer that can emit the whole inner struct, NoOp if none
	uint8		NumTargets;			// Extraction targets. Usually 1, unless >1 SomeMembers. Deducible from FVersionUpgrades matches.
	uint8		NumInjectors;		// Stored after the extraction targets
	uint8		LeaveSome : 1;		// 1 if all targets are EAccess::SomeMembers or EAccess::CopySomeMembers
	uint8		IsRange : 1;
};

// Help access input enum enumerators in FEnumeratorList order
struct FEnumDecomposition
{
	// const FEnumUpgrades*		Upgrades = nullptr;		// todo
	TSet<FEnumeratorId>			InputOrder;				// empty for declared order (iota)
	uint8						LeaveSome;				// always 0 for now, will be 1 if all targets are EAccess::[Copy]SomeMembers
	uint8						NumTargets;				// always 1 for now
	FDecomposedTarget			Target;
	//FDecomposedTarget			Targets[0];				// todo
};

union FDecompositionPtr
{
	// Help access input struct members in FMemberList order and upgrade/loosen them first
	// FVersionUpgrades has extra EMatch::Extract matches that reorders via FPartIdx
	const FVersionUpgrades*		Struct;
	const FEnumDecomposition*	Enum;
};

// Compiled upgrades for all versions of a particular struct
struct FStructUpgrades
{
	//~FStructUpgrades(); // todo destroy Versions

	FOptionalDeclId				RenamedTo;		// Struct that the last version is renamed to
	FStructId					Recorder;		// Struct whose chronicles recorded the versions, they are erased with it
	uint16						FinalVersion;	// Version in the struct it is renamed to, otherwise the version that isn't upgraded further
	uint16						FirstVersion;	// First Relevant version
 	uint16						NumVersions;	// Versions with ops, bump or rename. Contiguous but can start at >0.
	const FVersionUpgrades*		Versions[0];	// Indexed by Version - FirstVersion
};

// Compiled upgrades for a particular struct version and set of overrides
struct FVersionUpgrades
{
	//~FVersionUpgrades(); // todo: drop-ref/destroy decompositions

	uint32						OutputsOffset;			// Using offsets at the end to access Outputs faster
	uint32						NumNames;				// Declared and renamed members, duplicated across versions for simplicity
	uint32						NumMatches;
	uint16						NumOps;
	uint16						NumDecompositions;		// Struct / enum inputs with named members / enumerators / flags and struct members that outputs inject into
	uint16						NumRecompositions;		// Enum outputs with named enumerators / flags
	uint16						NumRecompositionIds;	
	uint16						NumOptionalInputs;		// Total optional inputs, enables type-checking missing optional inputs
	uint16						NumInjections;			// Total op outputs that inject members into inner structs
	uint32						FlushOrderOffset;		// 0 if ops are flushed in add order
	FDecomposedSplit			Split;					// Describes how members are split into decomposed parts
	FMiniSlice					NameMatches[0];			// #NumNames
	
	template<class T>
	const T&					At(uint32 Offset) const		{ return *reinterpret_cast<const T*>(reinterpret_cast<const uint8*>(this) + Offset); }

	const FMemberMatch*			GetMatches() const			{ return AlignPtr<FMemberMatch>(NameMatches + NumNames); }
	const FOp*					GetOps() const				{ return AlignPtr<FOp>(GetMatches() + NumMatches); }
	const FDecompositionPtr*	GetDecompositions() const	{ return AlignPtr<FDecompositionPtr>(GetOps() + NumOps); }
	const FLooseParameter*		GetOptionalInputs()	const	{ return AlignPtr<FLooseParameter>(GetDecompositions() + NumDecompositions); }
	const uint16*				GetRecompJumps() const		{ return AlignPtr<uint16>(GetOptionalInputs() + NumOptionalInputs); }
	const FDecomposedTarget*	GetDecompTargets() const	{ return GetInjectors() - Split.NumTargets; }
	const FDecomposedTarget*	GetInjectors() const		{ return &At<FDecomposedTarget>(OutputsOffset) - Split.NumInjectors; }
	const FOutParameter*		GetOutputs() const			{ return &At<FOutParameter>(OutputsOffset); }
	const uint16*				GetFlushOrder() const		{ return FlushOrderOffset ? &At<uint16>(FlushOrderOffset) : nullptr; } // #NumOps op indices
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Source constant -> loose value
struct FFlatEnumLoosener
{
	// todo: either track and destroy loosener or change to hashtable w/o internal allocation (e.g. null/footer container allocator, some fixed hash map) or sorted array lookup
	TMap<uint64, FEnumeratorId> ConstantNames;
};

// Source flag -> loose value
struct FFlagEnumLoosener
{
	TStaticArray<FEnumeratorId, 64> FlagNames{FEnumeratorId{}};
};

// Helps convert source enums to loose or indicate that declaration matches source schema
class FEnumLoosener
{
	static constexpr uint64 NeededBit = 1;
	static constexpr uint64 FlagBit = 2;
	static constexpr uint64 PtrMask = ~(FlagBit | NeededBit);
	uint64 Ptr = 0;

	FEnumLoosener(const void* Loosener, uint64 Flags) : Ptr(Flags | reinterpret_cast<uint64>(Loosener)) {}
public:
	FEnumLoosener() {}
	FEnumLoosener(FEnumLoosener&& O) : Ptr(O.Ptr) { O.Ptr = 0; }
	FEnumLoosener(const FEnumLoosener&) = delete;
	FEnumLoosener(bool bNeeded, /* own */ FFlatEnumLoosener* Flat UE_LIFETIMEBOUND) : FEnumLoosener(Flat, static_cast<uint64>(bNeeded) * NeededBit) {}
	FEnumLoosener(bool bNeeded, /* ref */ const FFlagEnumLoosener& Flag UE_LIFETIMEBOUND) : FEnumLoosener(&Flag, static_cast<uint64>(bNeeded) * NeededBit | FlagBit) {}
	~FEnumLoosener();
	FEnumLoosener& operator=(FEnumLoosener&& O) { Swap(Ptr, O.Ptr); return *this; }
	FEnumLoosener& operator=(const FEnumLoosener&) = delete;

	bool						Exists() const { return !!(Ptr); }
	bool						Needed() const { return !!(Ptr & NeededBit); }
	bool						IsFlag() const { return !!(Ptr & FlagBit); }
	const FFlagEnumLoosener&	AsFlag() const { checkSlow( IsFlag()); return *reinterpret_cast<FFlagEnumLoosener*>(Ptr & PtrMask); }
	const FFlatEnumLoosener&	AsFlat() const { checkSlow(!IsFlag()); return *reinterpret_cast<FFlatEnumLoosener*>(Ptr & PtrMask); }
};

// Loose values -> built value conversion
struct FEnumFastener
{
	const FEnumDeclaration*		Decl = nullptr; // null if loose FEnumeratorId indices match declared constants/flags
};

// Cached info for upgrading an enum
struct FEnumTransformation
{
	FEnumLoosener				Source;
	//const FEnumUpgrades*		Upgrades; // todo
	FEnumFastener				Loose;
	bool						bMatched = false;	// Source schema matches the declaration
};

// Cached info for upgrading a struct
struct FTransformation
{
	mutable const FLooseSchema*	SourceSchema = nullptr;
	const FStructUpgrades*		Upgrades = nullptr;		// Null if the struct has no chronicle
	mutable const FLooseSchema*	TargetSchema = nullptr;	// Declared schema, obtained when an upgrader finishes the struct
};

// Cached derived schema metadata from a source batch
struct FSourceSchemas
{
	uint32						NumStructs = 0;
	const FSchemaBatch*			Batch = nullptr;
	FInnerIds					RuntimeIds;
	TArray<uint16>				StructVersions;
	TBitArray<>					EnumFlagModes;
};

// Cached info for upgrading all structs and enums in a source batch
struct FTransformations
{
	TArray<FTransformation>		Structs;
	TCompactSet<FDeclId>		StructLookup;		// If we start removing, switch to TSparseSet for FSetElementId stability
	TBitArray<>					UnmatchedStructs;	// Source schemas that don't match their declaration, their structs must be upgraded
	TArray<FOptionalVersion>	DeclaredVersions;	// Per struct, unset if the struct isn't declared
	TArray<FEnumTransformation>	Enums;
	TCompactSet<FEnumId>		EnumLookup;			// If we start removing, switch to TSparseSet for FSetElementId stability
	FSourceSchemas				Schemas;

	const FTransformation&		operator[](FStructSchemaId Id) const	{ return Structs[Id.Idx]; }
	const FTransformation&		operator[](FDeclId Id) const			{ return Structs[StructLookup.FindId(Id).AsInteger()]; }	// TArray::RangeCheck checks invalid FSetElementId
	const FEnumTransformation&	operator[](FEnumSchemaId Id) const		{ return Enums[Id.Idx - Schemas.NumStructs]; }
	const FEnumTransformation&	operator[](FEnumId Id) const			{ return Enums[EnumLookup.FindId(Id).AsInteger()]; }		// TArray::RangeCheck checks invalid FSetElementId
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Home for FIn of "polyary" (>1 inputs) ops
struct FInputDependencies
{
	int32						MissingRequired;
	int32						MissingOptional;
	FIn							Inputs[0];
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Temporary home for partial members extracted from inner structs til they are inputted
union FExtractedInput
{
	FInputDependencies			Struct;
	TArrayView<FIn*>			StructItems;
};

struct FInstanceInfo
{
	FDeclId						Id;
	uint16						Version;
	FParameterId				Name;		// Member name, unset for a root struct
};

struct IExtractor
{
	virtual void Take(FDecomposedTarget Target, uint8 TargetIdx, FInstanceInfo Inner, FLooseMember* Members) = 0;
	virtual ~IExtractor() = default;
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Home for all op outputs
class FOutputStack
{
	FOut* const					Data;
	int32						Num = 0;
	FScratchAllocator&			Scratch; // Convenience
public:
	FOutputStack(FScratchAllocator& InScratch);
	~FOutputStack() { check(Num == 0); }

	FOuts						Push(TConstArrayView<FOutParameter> Params);
	void						Pop(int32 InNum);
};

struct FOutputScope
{
	FOutputScope(FOutputStack& InStack, TConstArrayView<FOutParameter> Params);
	~FOutputScope() { Stack.Pop(Outputs.Num()); }

	FOutputStack&				Stack;
	const FOuts					Outputs;
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Helps print some loose types on top of the FDebugIds API
class FDebugPrinter : public FDebugIds
{
	const FLooseIndexers&		LooseIds;
public:
	FDebugPrinter(const FRuntimeIds& Ids, FLooseIndexers& Loose) : FDebugIds(Ids), LooseIds(Loose) {}

	using FDebugIds::Print;
	FString						Print(FLooseType Type) const;
	FString						Print(FDeclId Id, FParameterId Name) const	{ return Print(LooseIds.Get(Id).Resolve(Name)); }
	FString						Print(FEnumId Id, FEnumeratorId Name) const	{ return Print(LooseIds.Get(Id).Resolve(Name)); }
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Context for upgrading a source batch
struct FBatchContext
{
	// todo: add loose transformations for redirected and rename to source transformations
	const FTransformations&		Transformations;
	FSchemaCache&				TargetSchemas;
	const IDeclarations&		Declarations;
	FScratchAllocator&			Scratch;
	const FIdIndexerBase&		Ids;
	FLooseIndexers&				LooseIds; // RenameMembers can index new names
	const FLooseType			UnknownType;
	const FSchemaBatchId		Batch; 
	FOutputStack				OutputStack;
	FContext					OpCtx;
	FDebugPrinter				Debug;
};

// State of an injected member's mark in the inner match timeline
enum class EInjection : uint8
{
	Open,		// Injector hasn't run nor been flushed past, values reaching the mark are withheld
	Injected,	// An injected value travelled on from the mark, values reaching the mark are discarded
	Absent		// Injector closed without injecting a value, values reaching the mark travel on
};

// Inner upgrader state for members extracted and injected by its outer
struct FRoutes
{
	FDecomposedSplit			Split;
	IExtractor&					Outer;
	uint64						OpenInjectors;			// Bit per injector that hasn't run nor been flushed past
	FLooseMember				Members[0];				// #TotalMembers extracted members, then #TotalInjected withheld members

	bool						IsOpen(uint8 Injector) const { return !!(OpenInjectors & (uint64(1) << Injector)); }
	FLooseMember*				GetWithheld()				{ return Members + Split.TotalMembers; }
	uint16*						GetTargetCounters()			{ return reinterpret_cast<uint16*>(GetWithheld() + Split.TotalInjected); }
	uint16&						GetTargetCounter(uint8 Idx) { check(Idx < Split.NumTargets); return GetTargetCounters()[Idx]; }
	EInjection*					GetInjections()				{ return reinterpret_cast<EInjection*>(GetTargetCounters() + Split.NumTargets); }
	EInjection&					GetInjection(uint16 Idx)	{ check(Idx < Split.TotalInjected); return GetInjections()[Idx]; }
};

// Upgrades a struct, or range of structs, that outer struct ops inject into.
// Parks inside the outer upgrader til all injectors close.
struct FInnerUpgrader
{
	bool						bFedOrAbsent = false;	// Feed() is done, or the outer knows that the member never arrives

	virtual ~FInnerUpgrader() = default;
	virtual void				Feed(FLooseType Type, FLooseValue Value) = 0;				// The member arrived
	virtual void				Inject(uint8 Injector, const FLooseMember& Injection) = 0;	// Also closes the injector
	virtual void				Close(uint8 Injector) = 0;
	virtual void				Supply(EMatch By, uint16 OuterIdx) = 0;
	virtual FLooseValue			Unpark() = 0;												// @return what remains of the member
	virtual bool				HasOpenInjectors() const = 0;
};

struct FParkedInner
{
	FInnerUpgrader*				Upgrader = nullptr;	// Parked in scratch memory until all injectors closed
	FParameterId				Name;				// Of the member
	uint16						VisitDepth = 0;		// Visit() calls into Upgrader on the stack, any of which might close the last injector
};

// Where an outer continues to inject, via a member it injects, into an inner struct
struct FInjectorRef
{
	uint16						DecompIdx = 0;			// Indexes FVersionUpgrades::GetDecompositions() and FInstanceUpgrader::Parked
	uint8						Injector = 0;			// Indexes the inner's FVersionUpgrades::GetInjectors()
};

// How one version of a struct is upgraded and which type that gives it
struct FStep
{
	const FVersionUpgrades*			Ops;			// The version's own ops, null if it has none
	FDeclId							NextId;			// Type of the upgraded struct, a bump changes the version and a rename the id too
	uint16							NextVersion;
	bool							bFinal;			// Finishes the struct: typed outcome, all members upgraded. Cleared for a decomposed member whose outer isn't finished.
};

// Upgrades a single struct instance a single step
class FInstanceUpgrader final : public IExtractor, public FInnerUpgrader
{
	UE_NONCOPYABLE(FInstanceUpgrader);
	friend FItemExtractor;
	friend FRangeUpgrader;

	FBatchContext&					Ctx;
	const FStep						Step;						// Of Info.Id and Info.Version
	FInstanceInfo					Info;
	const FVersionUpgrades*			Current = nullptr;			// Never null. The step's own ops or what an outer linked them into.
	const uint32					NumNames;
	bool							bAnyPartialInputs = false;	// Some "polyary" (>1 inputs) op got an input, Flush() opt
	uint16							NumFlushed = 0;				// Ops, in flush order, that Flush() has reached. Inputs that reach them are late.
	uint16							FlushingOp = NoOp;			// Op that Flush() is running, unlike other flushed ops it might still output
	uint16							NumParked = 0;				// Entries of Parked with an inner upgrader
	uint16							NumInFlight = 0;			// Structs being dispatched from an injection mark, parked inner upgraders might still get them
	TArrayView<FInputDependencies*>	PartialInputs;				// #NumOps if any op is polyary
	TArrayView<uint64>				CompleteInputs;				// Bit per op that got all its inputs and ran, it takes no more inputs
	TArrayView<FParkedInner>		Parked;						// #NumDecompositions for versions that inject or forward injections
	TArrayView<FLooseMember>		Outcome;					// Indexed by member name. Declared members for the final step, otherwise untyped.
	TArray<FLooseMember>			Mismatches;
	FRoutes*						Routes = nullptr;			// Null unless an outer extracts from or injects into this

	// Main flow in execution order
	void							Expect();
	void							Feed(FLooseMemberReader&& SourceMembers);
	void							Feed(TConstArrayView<FLooseMember> LooseMembers);
	void							Feed(FStructMember In);
	void							Dispatch(FLooseType Type, FLooseValue Value, uint8 MatchFrom);
	void							Dispatch(FLooseType Type, FLooseValue Value, uint8 MatchFrom, FMatchHelper Helper);
	void							Stash(FLooseType Type, FLooseValue Value);
	void							Decompose(FLooseType Type, FLooseValue Value, uint16 DecompIdx, uint8 MatchRemainsFrom);
	void							Decompose(FLooseType Type, FLooseValue Value, const FEnumDecomposition& Decomp);
	FRangeData						Decompose(FLooseType Type, FLooseRange Value, const FEnumDecomposition& Decomp);
	FEnumIndexData					Decompose(FEnumMember Input, const FEnumDecomposition& Decomp);
	void							Decompose(FLooseType Type, FLooseValue Value, const FVersionUpgrades& Decomp, uint16 DecompIdx, uint8 MatchRemainsFrom);
	void							Decompose(FLooseType Type, FLooseRange Value, const FVersionUpgrades& Decomp, FStep MemberStep, FItemExtractor& To);
	FStructMember					Decompose(FStructMember Input, const FVersionUpgrades& Decomp, FStep MemberStep, IExtractor& To);
	FEnumIndexData					Reorder(FEnumeratorData Input, const TSet<FEnumeratorId>& Order, bool bFlagMode);
	FEnumIndexData					Reorder(FEnumeratorId Flat, const TSet<FEnumeratorId>& Order);
	FEnumIndexData					Reorder(FEnumeratorIdSet Flags, const TSet<FEnumeratorId>& Order);
	void							Redispatch(FLooseType Type, FLooseValue Remains, uint8 MatchFrom);
	virtual void					Take(FDecomposedTarget Target, uint8 TargetIdx, FInstanceInfo Inner, FLooseMember* Members) override;
	void							Take(FDecomposedTarget Target, FLooseType Type, FLooseValue Value);
	bool							Extract(FMemberMatch Match, FLooseValue Value);
	bool							Withhold(FMemberMatch Mark, FLooseType Type, FLooseValue Value);
	void							Input(FMemberMatch Match, FLooseValue Value);
	void							Run(FOp Op, const FIn* Inputs);
	void							Recompose(TArrayView<FOut> Outputs, TConstArrayView<FOutParameter> Expected);
	void							Recompose(FLooseMember& Output, TConstArrayView<FOutParameter>& InOutParams);
	bool							Recompose(FLooseValue Struct, TConstArrayView<FOutParameter> Members);
	FEnumeratorData					Recompose(FEnumIndexData In, TConstArrayView<FEnumeratorId> Order, FInnermostEnumType Type);
	void							Recompose(FRangeData Out, uint64 Num, uint8 Depth, TConstArrayView<FEnumeratorId> Order, FInnermostEnumType Type);
	void							Flush(uint16 NumOps);
	void							Strand(uint16 OpIdx, FInputDependencies& Deps);
	void							Settle(uint8 TargetIdx);
	FLooseStruct					Finish(EMismatch& OutMismatch);
	FStructMember					Finish(FParameterId Name);

	// Inject into / extract from parked inners
	void							Spawn(uint16 DecompIdx, FLooseType Type, FParameterId Name);
	void							Route(uint16 DecompIdx, uint8 Injector, const FLooseMember& Injection);
	void							Pull(uint16 OpIdx);
	void							Pass(uint16 OpIdx);
	void							Visit(FParkedInner& Inner, TFunctionRef<void(FInnerUpgrader&)> Call);
	void							Visit(TFunctionRef<void(FInnerUpgrader&)> Call); // All parked inners
	void							Retire(FParkedInner& Inner);

	// Parked by an outer that injects into / extracts from this
	virtual void					Feed(FLooseType Type, FLooseValue Value) override;
	virtual void					Inject(uint8 Injector, const FLooseMember& Injection) override;
	void							Inject(uint8 Injector, TConstArrayView<FLooseMember> Members);
	virtual void					Close(uint8 Injector) override;
	void							Release(uint16 InjectIdx);
	virtual void					Supply(EMatch By, uint16 OuterIdx) override;
	virtual FLooseValue				Unpark() override;

	// Queries
	virtual bool					HasOpenInjectors() const override	{ return !!Routes->OpenInjectors; }
	bool							CantArrive(const FParkedInner& Inner) const;
	bool							CanSpawn(uint16 DecompIdx) const;
	FInjectorRef					FindInnerInjector(uint16 InjectIdx) const;
	FStep							FindMemberStep(FDeclId Id, uint16 Version) const;
	bool							IsWanted(FLooseType Type, FParameterId Name, uint8 MatchFrom) const;
	FLooseParameter					FindInput(uint16 OpIdx, uint8 InputIdx) const;
	bool							IsFlushed(uint16 OpIdx) const;
	bool							IsPassed(uint16 OpIdx) const;

	FString							Print(FParameterId Parameter) const;
	FString							Print(FLooseType Type) const;
	template<class T> FString		Print(T Item) const { return Ctx.Debug.Print(Item); }
	
public:
	FInstanceUpgrader(FBatchContext& InCtx, FStep InStep, FInstanceInfo Nfo);
	FInstanceUpgrader(FBatchContext& InCtx, FStep InStep, const FVersionUpgrades& Linked, FInstanceInfo Nfo, IExtractor& Outer);
	~FInstanceUpgrader();
	
	FLooseStruct					Upgrade(FStructView Source, const FLooseSchema& From, EMismatch& OutMismatch);
	FLooseStruct					Upgrade(FLooseStruct In, EMismatch& OutMismatch);
	FStructMember					Upgrade(FStructMember In);
};

////////////////////////////////////////////////////////////////////////////////////////////////

using FLooseSchemaPtr = TUniquePtr<FLooseSchema>;
struct FSchemaCache
{
	const FLooseSchema*					Obtain(FDeclId Id, const IDeclarations& Types, FParameterIndexer& ParamIds);
	TMap<FDeclId, FLooseSchemaPtr>		Cache;
};

////////////////////////////////////////////////////////////////////////////////////////////////

template <typename T>
struct TDestroyOnly
{
	void operator()(T* Ptr) const
	{
		if (Ptr)
		{
			Ptr->~T();
		}
	} 
};

template<class T>
using TScratchPtr = TUniquePtr<T, TDestroyOnly<T>>;

////////////////////////////////////////////////////////////////////////////////////////////////

using FOpsPtr = TScratchPtr<FOps>;
using FStructUpgradesPtr = TUniquePtr<FStructUpgrades>;

struct FHistory
{
	const IDeclarations&				Latest;
	mutable FSchemaCache				LatestSchemas;
	FLiteralIndexerBase&				Ids;
	mutable FLooseIndexers				LooseIds;
	FScratchAllocator					CommitScratch;
	TArray<FOpsPtr>						CommitQueue;
	TMap<FDeclId, FStructUpgradesPtr>	CompiledUpgrades;

	void								Compile();
	void								Erase(FStructId Id);

private:
	void								SortCommits();
	void								CompileStruct(TArrayView<FOpsPtr> AllVersions);
	void								CheckRenames(const FPendingOps& Pending) const;
	void								CheckTypes(const FOps& Ops, const FVersionUpgrades& Version) const;
	void								CheckTypeOrder(FDeclId Id, const FVersionUpgrades& Version) const;
	const FVersionUpgrades*				FindLinked(FStructId Id, uint16 Version, const FPendingOps& Pending);
	FLinkPlan							PlanLink(const FPendingOps& Pending, FLooseParameter Member, const FMidDecomposition& Routes, const FOps& Ops, const FVersionUpgrades* Inner, uint16 DecompIdx);
	void								Link(const FOps& Version, const FPendingOps& Pending);
	const FVersionUpgrades*				Link(const FLinkPlan& Plan, const FOps& Ops, const FVersionUpgrades& Outer);
	const FEnumDecomposition*			Link(FEnumId Id, TConstArrayView<FMidDecomposedTarget> Decomp, const FOps& Ops);
};

} // namespace Ness::Upgrade