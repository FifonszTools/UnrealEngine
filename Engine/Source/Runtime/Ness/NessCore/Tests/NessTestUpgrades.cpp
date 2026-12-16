// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_TESTS
#include "NessCtti.h"
#include "NessIndex.h"
#include "NessInternalBind.h"
#include "NessInternalBuild.h"
#include "NessInternalDiff.h"
#include "NessInternalFormat.h"
#include "NessInternalRead.h"
#include "NessInternalTest.h"
#include "NessInternalUpgrade.h"
#include "NessDiff.h"
#include "NessBuild.h"
#include "NessBuildSchema.h"
#include "NessLoad.h"
#include "NessMount.h"
#include "NessRead.h"
#include "NessSave.h"
#include "NessUpgrade.h"
#include "NessVisualize.h"
#include "NessBindUECore.h"
#include "NessWrite.h"
#include "Containers/AnsiString.h"
#include "Containers/Map.h"
#include "Logging/StructuredLog.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/TestHarnessAdapter.h"

DEFINE_LOG_CATEGORY_STATIC(LogNessUpgradeTests, Log, All);

namespace Ness::Upgrade::Test
{

static TIdIndexer<FAnsiString>	GIds;
static FDebugIds				GDebug(GIds);
static FEnumDeclarations		GEnums(GDebug);
static FPredeclarations			GPredeclarations;
static FSchemaBindings			GSchemas(GDebug, GPredeclarations);
static FCustomBindingsBottom	GCustoms(GDebug, GPredeclarations);
static FTestDefaultStructs		GDefaults;
static FCustomBindingsOverlay	GDeltaCustoms(GCustoms);
static FBindDeclarations		GDeltaDeclarations(GEnums, {GSchemas, GDeltaCustoms});

struct FFixture
{
	FFixture() : Vis(GIds, "AnsiStr") {}
	DbgVis::FIdScope Vis;
};

struct FIds
{
	static FNameId				IndexName(FAnsiStringView Name)			{ return GIds.MakeName(Name); }
	static FMemberId			IndexMember(FAnsiStringView Name)		{ return GIds.NameMember(Name); }
	static FMemberId			IndexNumeral(uint16 Numeral)			{ return GIds.IndexMemberNumeral(Numeral); }
	static FNumeralSequence		IndexNumerals(uint32 N)					{ return GIds.IndexMemberNumerals(N); }
	static FConcreteTypenameId	IndexTypename(FAnsiStringView Name)		{ return GIds.NameType(Name); }
	static FConcreteTypenameId	IndexDecimal(uint64 Parameter)			{ return GIds.IndexTypenameDecimal(Parameter); }
	static FFlatScopeId			IndexScope(FAnsiStringView Name)		{ return GIds.NameScope(Name); }
	static FEnumId				IndexEnum(FType Type)					{ return GIds.IndexEnum(Type); }
	static FStructId			IndexStruct(FType Type)					{ return GIds.IndexStruct(Type); }
	template<class Typename>
	static inline FScopeId		GetOuterScope()							{ return NoId; }
	static FFlatScopeId 		IndexNamespace(FAnsiStringView Name)	{ return IndexScope(Name); }
	static FIdIndexerBase&		GetIndexer()							{ return GIds; }
};

struct FDefaultRuntime
{
	using Ids = FIds;
	template<class T> using CustomBindings = TCustomBind<T>;

	static FEnumDeclarations&		GetEnums()			{ return GEnums; }
	static FPredeclarations&		GetPredeclarations(){ return GPredeclarations; }
	static FSchemaBindings&			GetSchemas()		{ return GSchemas; }
	static FCustomBindings&			GetCustoms()		{ return GCustoms; }
	static IDefaultStructs*			GetDefaults()		{ return &GDefaults; }
	static FTestDefaultStructs*		EditDefaults()		{ return &GDefaults; }
};

////////////////////////////////////////////////////////////////////////////////////////////////

struct FUnboundDeclarations : IDeclarations
{
public:
	FUnboundDeclarations() : Enums(GDebug) {}

	const FStructDeclaration&				Declare(const char* Scope, const char* Name, std::initializer_list<const char*> MemberNames, TConstArrayView<FMemberSpec> MemberTypes, EMemberPresence Occupancy, FOptionalDeclId Super = NoId, uint16 Version = 0)
	{
		FDeclId Id = GIds.IndexDeclId(GIds.MakeType(Scope, Name));
		return *Structs.Emplace(Id, Ness::Declare({Id, Super, Version, Occupancy, NameMembers(MemberNames), MemberTypes}));	
	}

private:
	virtual const FEnumDeclaration*			Find(FEnumId Id) const override		{ return Enums.Find(Id); }
	virtual const FStructDeclaration*		Find(FStructId Id) const override	{ const FStructDeclarationPtr* Out = Structs.Find(FDeclId(Id)); return Out ? Out->GetReference() : nullptr; }
	virtual FDeclId							Lower(FBindId Id) const override	{ return LowerCast(Id); }

	FEnumDeclarations						Enums;
	TMap<FStructId, FStructDeclarationPtr>	Structs;

	static TArray<FMemberId> NameMembers(std::initializer_list<const char*> Members)
	{
		TArray<FMemberId> Out;
		Out.Reserve(Members.size());
		for (const char* Member : Members)
		{
			Out.Add(GIds.NameMember(Member));
		}
		return Out;
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

FAnsiStringView	ToStr(EMismatch Mismatch)
{
	switch (Mismatch)
	{
	case EMismatch::No:				return "no";
	case EMismatch::Inners:			return "inners of";
	case EMismatch::Remains:		return "remains of";
	case EMismatch::Type:			return "type of";
	case EMismatch::Duplicate:		return "duplicated";
	case EMismatch::Surplus:		return "surplus";
	case EMismatch::Unlisted:		return "unlisted";
	case EMismatch::Missing:		return "missing";
	case EMismatch::Stranded:		return "stranded";
	case EMismatch::Outdated:		return "outdated";
	case EMismatch::Future:			return "future";
	case EMismatch::Unknown:		return "unknown";
	case EMismatch::Length:			return "length of";
	}
	return "UNKNOWN MISMATCH";
}

static void CheckMismatches(TConstArrayView<FUpgradedInstance> Instances, FDebugPrinter Debug)
{
	for (FUpgradedInstance Instance : Instances)
	{
		if (Instance.Fixed)
		{
			continue;
		}

		TMap<FParameterId, FLooseType> Missing;
		TUtf8StringBuilder<256> Msg;
		for (FLooseMember Member : Instance.Loose)
		{
			EMismatch Mismatch = Member.GetValue().Meta.Mismatch;
			FParameterId Name = Member.GetName();
			if (Mismatch == EMismatch::No)
			{
				if (!Member)
				{
					Missing.Emplace(Name, Member.GetType()); 
				}
				continue;
			}

			if (Msg.Len())
			{
				Msg << ",\n  the ";
			}
			
			Msg << ToStr(Mismatch) << " '" << Debug.Print(Instance.Type, Name);
			if (const FLooseType* Expected = Missing.Find(Name))
			{
				Msg << "' from '" << Debug.Print(Member.GetType()) << "' to '" << Debug.Print(*Expected) << "'";
			}
			else
			{
				Msg << "' (" << Debug.Print(Member.GetType()) << ")";
			}
		}

		UE_LOGFMT(LogNessUpgradeTests, Fatal, "Missing upgrade(s) in '{Struct}' that transforms the {Msg}", Debug.Print(Instance.Type), Msg);
	}
}

// FBatchWriter/FBatchSaver helper
struct FSavedStruct
{
	FDeclId						Type;
	const FBuiltStruct*			Value;
};

class FBatchWriterBase
{
public:
	FBatchWriterBase(FScratchAllocator& InScratch) : Scratch(InScratch) {}
		
	void						SetRoots(TConstArrayView<FUpgradedInstance> Instances)
	{ 
		Roots.Empty(Instances.Num());
		for (FUpgradedInstance Instance : Instances)
		{
			check(Instance.Fixed);
			Roots.Emplace(Instance.Type, Instance.Fixed);
		}
	}

protected:
	TArray<FSavedStruct>		Roots;
	FScratchAllocator&			Scratch;

	TArray64<uint8>				Write(const IDeclarations& Types) const;
};

////////////////////////////////////////////////////////////////////////////////////////////////

// For untyped unit tests without load/save/bind layer
class FBatchWriter : public FBatchWriterBase
{
public:
	using FBatchWriterBase::FBatchWriterBase;

	FBuiltStruct*				Build(FMemberBuilder& Members, const FStructDeclaration& Decl) const	{ return Members.BuildAndReset(Scratch, Decl, GDebug); }
	void						BuildSuper(FMemberBuilder& Members, const FStructDeclaration& Super) const { Members.BuildSuperStruct(Scratch, Super, GDebug); }
	FTypedRange					BuildRange(FStructRangeBuilder& Structs, const FStructDeclaration& Decl) const { return Structs.BuildAndReset(Scratch, Decl, GDebug); }
	void						Save(FDeclId Type, const FBuiltStruct* Value)							{ Roots.Emplace(Type, Value); }
	TArray64<uint8>				Write() const															{ return FBatchWriterBase::Write(OldTypes); }
	using FBatchWriterBase::Write;
	
	FUnboundDeclarations		OldTypes;
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Temporarily bind obsolete test type to save it
struct ITempBinding { virtual ~ITempBinding() {} };
template<class T>
struct TTempBinding : ITempBinding, TScopedStructBinding<T, FDefaultRuntime> {};
using FTempBindingPtr = TUniquePtr<ITempBinding>;

// For typed unit tests using load/save/bind layer
class FBatchSaver : public FBatchWriterBase
{
public:
	using FBatchWriterBase::FBatchWriterBase;

	template<class InT>
	void						Save(InT&& Object, InT&& Default = {}) 
	{
		using T = std::remove_reference_t<InT>;
		FDualStructId Id = IndexStruct<FIds, T>();
		if (!GDeltaDeclarations.Find(Id))
		{
			Bind<T>();
		}
		Roots.Emplace(FDeclId(Id), SaveStructDelta(&Object, FBaseline(&Default), Id, {FBindContext{{GSchemas, GCustoms}, GNoDynamicIds}, Scratch}));
	}

	// Temporarily bind obsolete type during saving
	template<typename ObsoleteT>
	void Bind()
	{
		Obsoletes.Emplace(new TTempBinding<ObsoleteT>);
	}

	TArray64<uint8>				Write() const { return FBatchWriterBase::Write(GDeltaDeclarations); }

private:
	TArray<FTempBindingPtr>		Obsoletes;
};

////////////////////////////////////////////////////////////////////////////////////////////////

inline constexpr uint32 TestMagics[] = { 0xFEEDF00D, 0xABCD1234, 0xDADADAAA, 0x99887766, 0xF0F1F2F3 };

TArray64<uint8> FBatchWriterBase::Write(const IDeclarations& Types) const
{
	// Build partial schemas
	FSchemasBuilder SchemaBuilders(GIds, Types, Scratch, ESchemaFormat::InMemoryNames);
	for (FSavedStruct Root : Roots)
	{
		SchemaBuilders.NoteStructAndMembers(Root.Type, *Root.Value);
	}
	FBuiltSchemas Schemas = SchemaBuilders.Build(); 

	// Filter out declared but unused names and ids
	FWriter Writer(GIds, Types, Schemas, ESchemaFormat::InMemoryNames);

	// Write schemas
	TArray64<uint8> Out;
	TArray64<uint8> Tmp;
	WriteInt(Out, TestMagics[1]);
	Writer.WriteSchemas(/* Out */ Tmp);
	WriteAlignmentPadding<uint32>(Out);
	WriteInt(Out, IntCastChecked<uint32>(Tmp.Num()));
	WriteArray(Out, Tmp);
	Tmp.Reset();

	// Write roots
	WriteInt(Out, TestMagics[2]);
	for (FSavedStruct Root : Roots)
	{
		WriteInt(/* out */ Tmp, TestMagics[3]);
		WriteInt(/* out */ Tmp, Writer.GetWriteId(Root.Type).Get().Idx);
		Writer.WriteMembers(/* out */ Tmp, Root.Type, *Root.Value);
		WriteSkippableSlice(Out, Tmp);
		Tmp.Reset();
	}

	// Write object terminator
	WriteSkippableSlice(Out, TConstArrayView64<uint8>());
	WriteInt(Out, TestMagics[4]);
		
	return Out;
}

////////////////////////////////////////////////////////////////////////////////////////////////

class FBatchLoader
{
public:
	FBatchLoader(FMemoryView Data)
	{
		// Read schemas
		FByteReader It(Data);
		CHECK(It.Grab<uint32>() == TestMagics[1]);
		It.SkipAlignmentPadding<uint32>();
		uint32 SchemasSize = It.Grab<uint32>();
		FMemoryView SchemasView = It.GrabSlice(SchemasSize);
		Schemas = ValidateSchemas(SchemasView);
		FSchemaBatchId Batch = MountReadSchemas(Schemas);
		CHECK(It.Grab<uint32>() == TestMagics[2]);
		
		// Read roots
		while (uint64 NumBytes = It.GrabVarIntU())
		{	
			FByteReader RootIt(It.GrabSlice(NumBytes));
			CHECK(RootIt.Grab<uint32>() == TestMagics[3]);
			FStructSchemaId Schema = { RootIt.Grab<uint32>() };
			Roots.Add(FStructView::Make({ Schema, Batch }, RootIt, It.Peek()));
		}
		
		CHECK(It.Grab<uint32>() == TestMagics[4]);
		check(!Roots.IsEmpty());

		// Finally create load plans
		RuntimeIds = { IndexAllRuntimeIds(*Schemas, GIds) };
		TConstArrayView<FStructId> StructIds = FInnerIds{RuntimeIds}.GetStructIds(Schemas->NumStructSchemas);
		Plans = CreateLoadPlans(Batch, {GSchemas, GCustoms}, StructIds, ESchemaFormat::InMemoryNames);
	}

	~FBatchLoader()
	{
		UnmountReadSchemas(Roots[0].Schema.Batch);
	}
	
	const FSchemaBatch&					GetSchemas() const			{ return *Schemas; }
	TConstArrayView<FInnerId>			GetRuntimeIds() const		{ return RuntimeIds; }
	TConstArrayView<FStructView>		GetRoots() const			{ return Roots;	}

	template<class T>
	T Load(int32 Idx) const
	{
		T Out = {};
		LoadStruct(&Out, Roots[Idx].Values, Roots[Idx].Schema.Id, *Plans);
		return MoveTemp(Out);
	}

private:
	const FSchemaBatch*			Schemas = nullptr;
	TArray<FStructView>			Roots;
	TArray<FInnerId>			RuntimeIds;
	FLoadBatchPtr				Plans;
};

////////////////////////////////////////////////////////////////////////////////////////////////


static void Run(FHistory& History, void (*SaveOld)(FBatchSaver&), void (*TestNew)(FBatchLoader&))
{
	// Generate old data
	TArray64<uint8> OldData;
	{
		FScratchAllocator Scratch;
		FBatchSaver OldBatch(Scratch);
		SaveOld(OldBatch);
		OldData = OldBatch.Write();
	}

	TArray64<uint8> NewData;
	{
		// Mount old schemas
		FBatchLoader OldBatch(MakeMemoryView(OldData));

		// Upgrade old instances
		FBatchUpgrader Upgrader(OldBatch.GetSchemas(), OldBatch.GetRuntimeIds(), GIds);
		FBindDeclarations Declarations(GEnums, {GSchemas, GCustoms});
		CHECK(!Upgrader.MatchSchemas(Declarations));
		FScratchAllocator Scratch;
		TArray<FUpgradedInstance> NewRoots = Upgrader.Upgrade(OldBatch.GetRoots(), History, Scratch);
		CheckMismatches(NewRoots, FDebugPrinter(History.Ids, History.LooseIds));

		// Write new schemas and instances
		FBatchSaver NewBatch(Scratch);
		NewBatch.SetRoots(NewRoots);
		NewData = NewBatch.Write();
	}
	
	// Test new data
	FBatchLoader NewBatch(MakeMemoryView(NewData));
	TestNew(NewBatch);
}

// RunUntyped helper
struct FTestUpgrades
{
	FUnboundDeclarations&	NewTypes;
	FHistory&				History;
};

// RunUntyped helper
struct FUpgradedBatch
{
	TConstArrayView<FUpgradedInstance>		Roots;
	FLooseIndexers&							LooseIds;

	// @return an empty name for a super
	FAnsiString ResolveName(FDeclId Id, FLooseMember Member) const
	{
		const FOptionalMemberId Name = LooseIds.Get(Id).Resolve(Member.GetName());
		return Name ? FAnsiString(GIds.ResolveName(Name.Get().Id)) : FAnsiString();
	}
};

static void RunUntyped(void (*WriteUntyped)(FBatchWriter&), void (*ChronicleUntyped)(FTestUpgrades), void (*TestUntyped)(FUpgradedBatch))
{
	// Generate old data
	TArray64<uint8> OldData;
	{
		FScratchAllocator Scratch;
		FBatchWriter OldBatch(Scratch);
		WriteUntyped(OldBatch);
		OldData = OldBatch.Write();
	}

	// Register latest declarations and upgrade ops
	FUnboundDeclarations NewTypes;
	FHistoryPtr History = MakeHistory(NewTypes, GIds);
	ChronicleUntyped({NewTypes, *History});

	// Run upgrades
	FScratchAllocator Scratch;
	TArray<FUpgradedInstance> Roots;
	{
		// Mount old schemas
		FBatchLoader OldBatch(MakeMemoryView(OldData));

		// Upgrade old instances
		FBatchUpgrader Upgrader(OldBatch.GetSchemas(), OldBatch.GetRuntimeIds(), GIds);
		CHECK(!Upgrader.MatchSchemas(NewTypes));
		
		Roots = Upgrader.Upgrade(OldBatch.GetRoots(), *History, Scratch);
	}
	
	// The result can be saved, with schemas that match the latest declarations
	if (TArray<FUpgradedInstance> Fixed = Roots.FilterByPredicate([](const FUpgradedInstance& Root) { return !!Root.Fixed; }); !Fixed.IsEmpty())
	{
		FBatchWriter NewBatch(Scratch);
		NewBatch.SetRoots(Fixed);
		TArray64<uint8> NewData = NewBatch.Write(NewTypes);
		FBatchLoader Resaved(MakeMemoryView(NewData));
		FBatchUpgrader Rematcher(Resaved.GetSchemas(), Resaved.GetRuntimeIds(), GIds);
		CHECK(Rematcher.MatchSchemas(NewTypes));
	}
	
	// Finally test upgraded output
	TestUntyped({Roots, History->LooseIds});
}

////////////////////////////////////////////////////////////////////////////////////////////////

// Tests that everything was read
struct FTestMemberReader : public FMemberReader
{
	using FMemberReader::FMemberReader;
	
	~FTestMemberReader()
	{
		CHECK(MemberIdx == NumMembers); // Must read all members
		CHECK(RangeTypeIdx == NumRangeTypes); // Must read all ranges
#if DO_CHECK
		CHECK(InnerSchemaIdx == NumInnerSchemas); // Must read all schema ids
#endif
	}
};

template<typename OutType, typename InType>
TArray<OutType> MakeArray(const InType& Items)
{
	TArray<OutType> Out;
	Out.Reserve(IntCastChecked<int32>(Items.Num()));
	for (const auto& Item : Items)
	{
		Out.Emplace(Item);
	}
	return Out;
}


////////////////////////////////////////////////////////////////////////////////////////////////

template<class T>
struct TScopedStructUpgradeBinding 
{
	explicit TScopedStructUpgradeBinding(FHistory& Hist) : History(Hist)
	{
		Record(static_cast<TChroniclesOf<T>>(FChronicles(/* out */ History, Binding.DeclId)));
	}
	
	~TScopedStructUpgradeBinding()
	{
		EraseChroniclesOf(History, Binding.DeclId);
	}
	FHistory&									History;
	TScopedStructBinding<T, FDefaultRuntime>	Binding;
};

////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////

// No ordering impact - only helps compile out old upgraders
enum ERelease { R0, R1, R2, R3 };

enum class ERename0 : uint8 {Same, OldA, OldB1, OldB2};
enum class ERename : uint8 {Same, NewA, NewB};
enum class EFlagify : uint8 {A, B};
enum class EFlatten : uint8 {None, A, B, AB};
NESS_REFLECT_ENUM(Ness::Upgrade::Test, ERename0, Same, OldA, OldB1, OldB2);
NESS_REFLECT_ENUM(Ness::Upgrade::Test, ERename, Same, NewA, NewB);
NESS_REFLECT_ENUM(Ness::Upgrade::Test, EFlagify, A, B);
NESS_REFLECT_ENUM(Ness::Upgrade::Test, EFlatten, A, B, AB);
//
//template<> Ness::Upgrade::Chronicle<ERename>(FHistory& Out)
//{
//	FEnumChronicle Rename(Out, "", "ERename");
//
//	//Rename<R0>.Rename("OldA", "NewA");
//	//Rename<R0>.Rename("OldB1", "NewB");
//	//Rename<R0>.Rename("OldB2", "NewB");
//}
//
//template<> Ness::Upgrade::Chronicle<EFlagify>(FHistory& Out)
//{
//	FEnumChronicle Flagify(Out, "", "EFlagify");
//	Flagify.Record<R0>([](FEnumChronicle& Out)
//		{
//			//Out.
//		});
//	//Flagify<R0>.Flagify("None", {});
//	//Flagify<R0>.Flagify("AB", {"A", "B"});
//}
//
//template<> Ness::Upgrade::Chronicle<EFlatten>(FHistory& Out)
//{
//	FEnumChronicle Flatten(Out, "", "EFlatten");
//	//Flatten<R0>.Flatten({}, "None");
//	//Flatten<R0>.Flatten({"A", "B"}, "AB");
//}

////////////////////////////////////////////////////////////////////////////////////////////////

enum class EFlag : uint8 {None = 0, A = 8, B = 32, AB = 40};
NESS_REFLECT_ENUM(Ness::Upgrade::Test, EFlag, A, B);

struct FPoint { float X, Y; };
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FPoint, void, X, Y); 
inline bool operator==(FPoint A, FPoint B) { return A.X == B.X && A.Y == B.Y; }

struct FBasicOld
{
	uint32		Widen; // Could be handled automatically by loosen + fasten
	int32		Rename;
	uint16		Reorder; // Handled automatically by loosen + fasten
	double		Drop;
	double		Unchanged;
	bool		FlagA;
	bool		FlagB;
	float		PointX;
	float		PointY;
	FGuid		Guid; // Renamed to GuidRenamed to test struct renaming
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FBasicOld, void, Widen, Rename, Reorder, Drop, Unchanged, FlagA, FlagB, PointX, PointY, Guid); 

struct FBasic
{
	uint64		Widen;
	uint16		Reorder;
	int32		Renamed;
	double		Unchanged;
	EFlag		Flags;
	FPoint		Point;
	uint64		GuidAB; // Todo: Switch to uint64 Guid[2] once static array support is built out
	uint64		GuidCD;

	bool operator==(const FBasic&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FBasic, void, Widen, Reorder, Renamed, Unchanged, Flags, Point, GuidAB, GuidCD);


// Sugar-free API
void Record(TChroniclesOf<FBasic> Out)
{
	FChronicler BasicOld(Out, "Ness::Upgrade::Test", "FBasicOld");

	BasicOld.In<R1>([](IOps& Out)
	{	
		Out.Add({"Widen"_U32}, {"Widen"_U64}, [](FIns In, FOuts Out, FContext Ctx)
			{
				Out[0].U64() = In[0].U32();
			});
		
		Out.Add({"Rename"_S32}, {"Renamed"_S32}, [](FIns In, FOuts Out, FContext Ctx) 
			{ 
				Out[0].S32() = In[0].S32();
			});

		Out.Add({"Drop"_F64}, {}, [](FIns, FOuts, FContext) {});
		
		// Partial declaration of the members / enumerators that will be accessed
		// Note a chronicle might need multiple declarations for a type if it changed during chronicle
		FEnumeratorList AB = Out.ListFlags(FTypename{"Ness::Upgrade::Test", "EFlag"}, "A", "B");

		// Executed last if only FlagA or FlagB was sparsely saved
		Out.Add({~"FlagA"_B1, ~"FlagB"_B1}, {"Flags"_Enum(AB)}, [](FIns In, FOuts Out, FContext)
			{
				FOutFlags Flags = Out[0].EnumFlags();
				Flags[/* A */ 0] = In[/* FlagA */ 0].OptBool();
				Flags[/* B */ 1] = In[/* FlagB */ 1].OptBool();
			});
	});
	
	FChronicler Basic(Out, "Ness::Upgrade::Test", "FBasic");
	BasicOld.Rename<R1>(Basic.GetName());
	Basic.In<R1>([](IOps& Out)
	{
		// Partial declaration of the members / enumerators that will be accessed
		// Note a chronicle might need multiple declarations for a type if it changed during chronicle
		
		FMemberList XY = Out.ListMembers(FTypename{"Ness::Upgrade::Test", "FPoint"}, "X"_F32, "Y"_F32);
		Out.Add({ ~"PointX"_F32, ~"PointY"_F32 }, { "Point"_Struct(XY) }, [](FIns In, FOuts Out, FContext)
			{
				FOutMembers Point = Out[0].StructMembers();
				Point[/* X */ 0].F32() = In[/* PointX */ 0].OptF32().Get(0.f);
				Point[/* Y */ 1].F32() = In[/* PointY */ 1].OptF32().Get(0.f);
			});
		
		FStructId GuidId = Out.NameStruct({/*"/Script/CoreUObject"*/ "", "Guid"});
		Out.Add({"Guid"_Struct(GuidId)}, {"GuidRenamed"_Struct(GuidId)}, [](FIns In, FOuts Out, FContext Ctx) 
			{ 
				Out[0].Struct() = In[0].Struct();
			});

		FMemberList ABCD = Out.ListMembers(GuidId, "A"_U32, "B"_U32, "C"_U32, "D"_U32);
		Out.Add({ "GuidRenamed"_Struct(ABCD) }, { "GuidAB"_U64, "GuidCD"_U64 }, [](FIns In, FOuts Out, FContext)
			{
				FInMembers ABCD = In[0].StructMembers();

				uint64 A = ABCD[0].U32();
				uint64 B = ABCD[1].U32();
				uint64 C = ABCD[2].U32();
				uint64 D = ABCD[3].U32();
				
				Out[/* GuidAB */ 0].U64() = (A << 32) | B;
				Out[/* GuidCD */ 1].U64() = (C << 32) | D;
			});
	});
}

// Sugar / template sorcery (up to a few members) for type-safety & usability
//void Record(TChroniclesOf<FBasic> Out)
//{
//	FChronicler BasicOld(Out, "Ness::Upgrade::Test", "FBasicOld");	
//	BasicOld.In<R1>([](IOps& Out)
//	{
//		Out.Convert<uint32>("Widen"_U64);
//		Out.Rename("Rename"_S32, "Renamed");
//		Out.Drop("Drop"_F64);
//
//		FEnumFlagNames Flag = Out.NameFlags({"Ness::Upgrade::Test", "EFlag"}, {"A", "B"});
//		Out.Enumify({~"FlagA"_B1, ~"FlagB"_B1}, "Flags"_Enum(Flag));
//	});
//	
//	FChronicler Basic(Out, "Ness::Upgrade::Test", "FBasic");
//	BasicOld.Rename<R1>(Basic.GetName());
//	Basic.In<R1>([](IOps& Out)
//	{
//		FMemberList XY = Out.NameMembers({"Ness::Upgrade::Test", "FPoint"}, {"X"_F32, "Y"_F32});
//		Out.Structify({ ~"PointX"_F32, ~"PointY"_F32 }, "Point"_Struct(XY));
//		
//		FStructId GuidId = Out.NameStruct({/*"/Script/CoreUObject"*/ "", "Guid"});
//		Out.Rename("Guid"_Struct(GuidId), "GuidRenamed");
//
//		FMemberList ABCD = Out.NameMembers(GuidId, {"A"_U32, "B"_U32, "C"_U32, "D"_U32});
//		Out.Destructify("GuidRenamed"_Struct(ABCD), { "GuidAB"_U64, "GuidCD"_U64 }, 
//			[](uint32 A, uint32 B, uint32 C, uint32 D, TOut<2, uint64> Out, FContext Ctx)
//			{
//				Out[/* GuidAB */ 0].U64() = (A << 32) | B;
//				Out[/* GuidCD */ 1].U64() = (C << 32) | D;
//			});
//	});
//}


// Sugar-free but with type-checked inputs
//
// Can type-check inputs and outputs too if we specify number of input params, i.e. AddTypechecked<4>
//
//void Record(TChroniclesOf<FBasic> Out)
//{
//	FChronicler BasicOld(Out, "Ness::Upgrade::Test", "FBasicOld");
//
//	BasicOld.In<R1>([](IOps& Out)
//	{	
//		Out.AddTypechecked({"Widen"_U32}, {"Widen"_U64}, [](uint32 Widen, FOuts Out, FContext Ctx)
//			{
//				Out[0].U64() = Widen;
//			});
//		
//		Out.AddTypechecked({"Rename"_S32}, {"Renamed"_S32}, [](int32 Rename, FOuts Out, FContext Ctx) 
//			{ 
//				Out[0].S32() = Rename;
//			});
//
//		Out.AddTypechecked({"Drop"_F64}, {}, [](double Drop, FOuts, FContext) {});
//		
//		FEnumFlagNames AB = Out.NameFlags({"Ness::Upgrade::Test", "EFlag"}, {"A", "B"});
//		Out.AddTypechecked({~"FlagA"_B1, ~"FlagB"_B1}, {"Flags"_Enum(AB)}, 
//			[](TOptional<bool> FlagA, TOptional<bool> FlagB, FOuts Out, FContext)
//			{
//				FOutFlags& Flags = Out[0].EnumFlags();
//				Flags[/* A */ 0] = FlagA;
//				Flags[/* B */ 1] = FlagB;
//			});
//	});
//	
//	FChronicler Basic(Out, "Ness::Upgrade::Test", "FBasic");
//	BasicOld.Rename<R1>(Basic.GetName());
//	Basic.In<R1>([](IOps& Out)
//	{
//		// Partial declaration of the members / enumerators that will be accessed
//		// Note a chronicle might need multiple declarations for a type if it changed during chronicle
//		
//		FMemberList XY = Out.NameMembers({"Ness::Upgrade::Test", "FPoint"}, {"X"_F32, "Y"_F32});
//		Out.AddTypechecked({ ~"PointX"_F32, ~"PointY"_F32 }, { "Point"_Struct(XY) },
//			[](TOptional<float> PointX, TOptional<float> PointY, FOuts Out, FContext)
//			{
//				TOuts<2> Point = Out[0].StructMembers<2>();
//				Point[/* X */ 0].F32() = PointX.Get(0.f);
//				Point[/* Y */ 1].F32() = PointY.Get(0.f);
//			});
//		
//		FStructId GuidId = Out.NameStruct({/*"/Script/CoreUObject"*/ "", "Guid"});
//		Out.AddTypechecked({"Guid"_Struct(GuidId)}, {"GuidRenamed"_Struct(GuidId)}, [](FInStruct Guid, FOuts Out, FContext Ctx) 
//			{ 
//				Out[0].Struct() = Guid;
//			});
//
//		FMemberList ABCD = Out.NameMembers(GuidId, {"A"_U32, "B"_U32, "C"_U32, "D"_U32});
//		Out.AddTypechecked({ "GuidRenamed"_Struct(ABCD) }, { "GuidAB"_U64, "GuidCD"_U64 }, [](TIns<4> ABCD, FOuts Out, FContext)
//			{
//				uint64 A = ABCD[0].U32();
//				uint64 B = ABCD[1].U32();
//				uint64 C = ABCD[2].U32();
//				uint64 D = ABCD[3].U32();
//				
//				Out[/* GuidAB */ 0].U64() = (A << 32) | B;
//				Out[/* GuidCD */ 1].U64() = (C << 32) | D;
//			});
//	});
//}

////////////////////////////////////////////////////////////////////////////////////////////////

enum class EFlat : uint8 {A=3, B=9, C=0};
NESS_REFLECT_ENUM(Ness::Upgrade::Test, EFlat, A, B, C);

struct FStr
{
	TArray<char8_t> Data;
	bool operator==(const FStr&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FStr, void, Data);

struct FPoints
{
	TArray<float> Xs;
	TArray<float> Ys;
	bool operator==(const FPoints&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FPoints, void, Xs, Ys); 

// Test convert FRangesA into FRangesB and vice versa
struct FRangesA
{
	TArray<uint8>			Leaves;	// Int <-> Enum
	TArray<char8_t>			String; // Structify <-> Destructify
	TArray<FPoint>			Points; // SoA <-> AoS
	TArray<TArray<FPoint>>	Series; // Join <-> Split
	TArray<char>			Unterminated; // Add <-> Remove null terminator
	TArray<EFlat>			Sorted; // Reverse opaque enums
	TArray<EFlat>			Enums;	// A->B, B->C, C->A
	TArray<bool>			Bools;	// Negate
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FRangesA, void, Leaves, String, Points, Series, Unterminated, Sorted, Enums, Bools); 

struct FRangesB
{
	TArray<EFlag>			Leaves;
	FStr					String;
	FPoints					Points;
	TArray<FPoint>			Series;
	TArray<int32>			SeriesStarts; // Series indices
	TArray<char>			Terminated;
	TArray<EFlat>			Reversed;
	TArray<EFlat>			Cycled;
	TArray<bool>			Negated;
	bool operator==(const FRangesB&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FRangesB, void, Leaves, String, Points, Series, SeriesStarts, Terminated, Reversed, Cycled, Negated);

void Record(TChroniclesOf<FRangesB> Out)
{
	FChronicler RangesA(Out, "Ness::Upgrade::Test", "FRangesA"); // ~ registers chronicle once we've collected all member names
	
	RangesA.In<R0>([](IOps& Out)
	{
		FEnumeratorList AB = Out.ListFlags(FTypename{"Ness::Upgrade::Test", "EFlag"}, "A", "B");
		Out.Add({"Leaves"_U8s}, {"Leaves"_Enums(AB)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			TInItems<uint8> Ints = In[0].U8s().Items();
			TFiller<FOutFlags> Enums = Out[0].EnumsFlags(2).New(Ints.Num(), Ctx);
			for (uint8 Int : Ints)
			{
				Enums << uint64((/* A */ Int & 1) | (/* B */ Int & 2));
			}
		});
		
		FMemberList Data = Out.ListMembers(FTypename{"Ness::Upgrade::Test", "FStr"}, "Data"_Str);
		Out.Add({"String"_Str}, {"String"_Struct(Data)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/* String */ 0].StructMembers()[/* Data */ 0].Str() = In[/* String */ 0].Str();
		});
		
		FMemberList XY = Out.ListMembers(FTypename{"Ness::Upgrade::Test", "FPoint"}, "X"_F32, "Y"_F32);
		FMemberList XsYs = Out.ListMembers(FTypename{"Ness::Upgrade::Test", "FPoints"}, "Xs"_F32s, "Ys"_F32s);
		Out.Add({"Points"_Structs(XY)}, {"Points"_Struct(XsYs)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			TInItems<FInMembers> InPoints = In[0].StructsMembers(2).Items();
			FOutMembers OutPoints = Out[0].StructMembers();
			TFiller<float> Xs = OutPoints[0].F32s().New(InPoints.Num(), Ctx);
			TFiller<float> Ys = OutPoints[1].F32s().New(InPoints.Num(), Ctx);
			for (FInMembers XY : InPoints)
			{
				Xs << XY[0].F32();
				Ys << XY[1].F32();
			}
		});

		FStructId Point = Out.NameStruct({"Ness::Upgrade::Test", "FPoint"});
		Out.Add({"Series"_Structs(Point).Range()}, {"Series"_Structs(Point), "SeriesStarts"_S32s}, [](FIns In, FOuts Out, FContext Ctx)
		{
			TInItems<FInStruct, 2> InSeries = In[0].Range<FInStruct, 2>().Items();
			TFiller<int32> OutStarts = Out[1].S32s().New(InSeries.Num(), Ctx);
			int32 Start = 0;
			for (TInItems<FInStruct> InSerie : InSeries)
			{
				OutStarts << Start;
				Start += static_cast<int32>(InSerie.Num());
			}

			TFiller<FOutStruct> OutSeries = Out[0].Structs().New(Start, Ctx);
			for (TInItems<FInStruct> InSerie : InSeries)
			{
				OutSeries << InSerie;
			}
		});

		Out.Add({"Unterminated"_Str}, {"Terminated"_Str}, [](FIns In, FOuts Out, FContext Ctx)
		{
			TInItems<char8_t> Unterminated = In[0].Str().Items();
			TFiller<char8_t> Terminated = Out[0].Str().New(Unterminated.Num() + 1, Ctx);
			Terminated << Unterminated << '\0';
		});

		FOpaqueEnum Flat = Out.NameFlatEnum({"Ness::Upgrade::Test", "EFlat"});
		Out.Add({"Sorted"_Enums(Flat)}, {"Reversed"_Enums(Flat)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			TInItems<FInEnum> Sorted = In[0].Enums().Items();
			TOutItems<FOutEnum> Reversed = Out[0].Enums().New(Sorted.Num(), Ctx);
			for (uint64 Idx = Sorted.Num(); FInEnum Enum : Sorted)
			{
				Reversed[--Idx] = Enum;
			}
		});

		FEnumeratorList ABC = Out.ListEnumerators(FTypename{"Ness::Upgrade::Test", "EFlat"}, "A","B","C");
		Out.Add({"Enums"_Enums(ABC)}, {"Cycled"_Enums(ABC)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			TInItems<FInEnumerator> Enums = In[0].Enumerators(3).Items();
			TFiller<FOutEnumerator> Cycled = Out[0].Enumerators(3).New(Enums.Num(), Ctx);
			for (FInEnumerator Enum : Enums)
			{
				Cycled << static_cast<uint16>((Enum.GetIndex() + 1) % 3);
			}
		});

		Out.Add({"Bools"_Bools}, {"Negated"_Bools}, [](FIns In, FOuts Out, FContext Ctx)
		{
			TInItems<bool> Bools = In[0].Bools().Items();
			TFiller<bool> Negated = Out[0].Bools().New(Bools.Num(), Ctx);
			for (bool Bool : Bools)
			{
				Negated << !Bool;
			}
		});
	});
	RangesA.Rename<R0>({"Ness::Upgrade::Test", "FRangesB"});
}
		//Out.Transform("Leaves"_U8, "Leaves"_Enum(Flag)), [](uint8 In, FOutEnumFlag Out)
		//{
		//	Out[/* A */ 0] = In & 1;
		//	Out[/* B */ 1] = In & 2;
		//});

		//TEnum<2, R0> Flag(Out, "Ness::Upgrade::Test", "EFlag", {"A", "B"});
		//TStruct<2, R0> Point(Out, "Ness::Upgrade::Test", "FPoint", {"X", "Y"});
		//TStruct<2, R0> Points(Out, "Ness::Upgrade::Test", "FPoints", {"Xs", "Ys"});
		//TStruct<2, R0> Str(Out, "Ness::Upgrade::Test", "FStr", {"Data"});


	//		RangesA.Transform("Leaves"_U8, "Leaves"_Enum(Flag)),
	//	[](uint8 In, FOutEnum Out)
	//	{
	//		Out.EmitIf(/* A */ 0, !!(In & 1));
	//		Out.EmitIf(/* B */ 1, !!(In & 2));
	//	});
	//RangesA.Structify("String"_UTF8, "String"_Struct(Str));  // overload without lambda
	//RangesA.Structify("Points"_Range.Of(Point), "Points"_Struct(Points),
	//	[](FInStructs Points, FOutFloats Xs, FOutFloats Ys)
	//	{
	//		FFloatWriter XIt = Xs.Emit(In.Num());
	//		FFloatWriter YIt = Ys.Emit(In.Num());
	//		for (FInStruct Point : Points)
	//		{
	//			XIt.Add(Point[/* X */ 0].AsRequired<float>());
	//			YIt.Add(Point[/* Y */ 1].AsRequired<float>());
	//		}
	//	});

	//RangesA.Upgrade("Series"_Range.Nest().Of(Point), "Series"_Range.Of(Point), "SeriesLengths"_Range.Of<int32>(),
	//	[](FInNestedStructs SeriesOfSeries, FOutStructs Series, FOutI32s SeriesLengths)
	//	{
	//		FStructWriter SeriesIt = Series.Emit(SumNums(SeriesOfSeries));
	//		FI32Writer LengthsIt = SeriesLengths.Emit(SeriesOfSeries.Num());
	//		for (FInStructRange Points : SeriesOfSeries)
	//		{
	//			LengthsIt.Add(IntCastChecked<int32>(Points.Num()));
	//			for (FInStruct Point : Points)
	//			{
	//				SeriesIt.Add(Point);
	//			}
	//		}
	//	});

	//RangesA.Upgrade<FInUtf8s>("Unterminated", "Terminated"),
	//	[](FInUtf8s Unterminated, FOutUtf8s Terminated)
	//	{
	//		FUtf8s OutData = Terminated.Emit(Unterminated.Num() + 1);
	//		OutData.EmitSlice(0, Unterminated);
	//		OutData.EmitItem(Unterminated.Num, '\0');
	//	});
	//});

//// Sugar (move down)
//template<> Ness::Upgrade::Chronicle<FRangesB>(FUpgrades& Out)
//{
//	TEnum<2, R0> Flag(Out, "", "EFlag", {"A", "B"});
//	TStruct<2, R0> Point(Out, "", "FPoint", {"X", "Y"});
//	TStruct<2, R0> Points(Out, "", "FPoints", {"Xs", "Ys"});
//	TStruct<2, R0> Str(Out, "", "FStr", {"Data"});
//
//	FChronicle RangesB(Out, "", "FRangesB"); // ~ registers chronicle once we've collected all member names
//	
//	RangesB.Transform<FInEnum>(MakeIn(Flag, "Leaves"), "Leaves"),
//		[](FInEnum In, FOutU8 Out)
//		{
//			OutU8.Emit(uint8(In[/* A */ 0]) + uint8(In[/* B */ 1])*2);
//		});
//	RangesB.Destructify<FInUtf8s>(MakeInStruct("String"), "String"); // overload without lambda
//	
//	RangesB.Destructify<FInFloats, FInFloats>(MakeInStruct(Points, "Points"), MakeOutStructs(Point, "Points")),
//		[](FInFloats Xs, FInFloats Ys, FOutNestedStructs Points)
//		{
//			uint64 Num = Xs.Num();
//			if (Num != Ys.Num())
//			{
//				Ctx.LogDataLoss();
//				Num = FMath::Min(Xs.Num(), Ys.Num());
//			}
//
//			FStructsWriter Out = Points.Emit(Xs.Num());
//			for (uint64 Idx = 0; Idx < Num; ++Idx)
//			{
//				Out[Idx][0].Emit(Xs[Idx]);
//				Out[Idx][1].Emit(Ys[Idx]);
//			}
//		});
//	
//	RangesB.Upgrade<FInStructs, FI32s>(MakeIn(Point, "Series"), "SeriesLengths", MakeOutStructs(Point, "Series"),
//		[](FInStructs Series, FInI32s SeriesLengths, FOutStructs Out)
//		{
//			FStructWriter* OutIt = Out.Emit(SeriesOfSeries.Num()).GetData();
//			uint64 SeriesIdx = 0;
//			for (uint64 Len : SeriesOfSeries)
//			{
//				FOutStruct OutPoint = *OutIt++;
//				OutPoint[0].Emit(Series.Slice(SeriesIdx, Len));
//				SeriesIdx += Len;
//			}
//		});
//
//	RangesB.Upgrade<FInUtf8s>("Terminated", "Unterminated"),
//		[](FInUtf8s Terminated, FOutUtf8s Unterminated)
//		{
//			check(Terminated.Num());
//			check(Terminated.Last() == '\0');
//			FUtf8s OutData = Unterminated.Emit(Terminated.Num() - 1);
//			OutData.EmitSlice(0, Terminated, Terminated.Num() - 1);
//		});
//}


////////////////////////////////////////////////////////////////////////////////////////////////

struct FOne
{
	int I;
	bool operator==(const FOne&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FOne, void, I); 

struct FTwo
{
	int A = 0;
	int B = 0;
	bool operator==(const FTwo&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FTwo, void, A, B);

struct FThree
{
	int C;
	int D;
	int E;
	bool operator==(const FThree&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FThree, void, C, D, E);

struct FTwoTwo
{
	FTwo X;
	FTwo Y;
	bool operator==(const FTwoTwo&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FTwoTwo, void, X, Y); 

struct FExtractA
{
	FOne			One;
	FTwo			Split;
	FTwoTwo			Nested;
	TArray<FTwo>	AoS;
	FThree			Pieces;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FExtractA, void, One, Split, Nested, AoS, Pieces); 

struct FExtractB
{
	FOne			One;		// Empty
	int				Ten;		// One.I * 10
	FTwo			Split;		// Split.A (remainder)
	int				SplitB;		// Split.B (stolen)
	FTwoTwo			NestedXBYA;	// Nested.X.B and Nested.Y.A (remainder renamed)
	FTwo			NestedXAYB;	// Nested.X.A and Nested.Y.B (stolen)
	TArray<FTwo>	AoS;		// Dropped all A (loaded as zeroes)
	FTwo			PiecesCD;
	int				PiecesE;

	bool operator==(const FExtractB&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FExtractB, void, One, Ten, Split, SplitB, NestedXBYA, NestedXAYB, AoS, PiecesCD, PiecesE); 

void Record(TChroniclesOf<FExtractB> Out)
{
	FChronicler ExtractA(Out, "Ness::Upgrade::Test", "FExtractA"); // ~ registers chronicle once we've collected all member names
	
	ExtractA.In<R0>([](IOps& Out)
	{
		FMemberList I = Out.ListSomeMembers(FTypename{"Ness::Upgrade::Test", "FOne"}, "I"_S32);
		FMemberList A = Out.ListSomeMembers(FTypename{"Ness::Upgrade::Test", "FTwo"}, "A"_S32);
		FMemberList B = Out.ListSomeMembers(FTypename{"Ness::Upgrade::Test", "FTwo"}, "B"_S32);
		FMemberList AB = Out.ListMembers(FTypename{"Ness::Upgrade::Test", "FTwo"}, "A"_S32, "B"_S32);
		FMemberList C = Out.ListSomeMembers(FTypename{"Ness::Upgrade::Test", "FThree"}, "C"_S32);
		FMemberList D = Out.ListSomeMembers(FTypename{"Ness::Upgrade::Test", "FThree"}, "D"_S32);
		FMemberList E = Out.ListMembers(FTypename{"Ness::Upgrade::Test", "FThree"}, "E"_S32);
		FStructId TwoTwo = Out.NameStruct({"Ness::Upgrade::Test", "FTwoTwo"});
		FMemberList XAYB = Out.ListSomeMembers(TwoTwo, "X"_Struct(A), "Y"_Struct(B));

		Out.Add({"One"_Struct(I)}, {"OneTmp"_S32}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*OneTmp*/0].S32() = In[/*One*/0].StructMembers()[/*I*/0].S32();
		});

		// Test chaining output of previous op into another op
		Out.Add({"OneTmp"_S32}, {"Ten"_S32}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*Ten*/0].S32() = In[/*OneTmp*/0].S32() * 10;
		});

		Out.Add({"Split"_Struct(B)}, {"SplitB"_S32}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*SplitB*/0].S32() = In[/*Split*/0].StructMembers()[/*B*/0].S32();
		});

		//TODO: internal nested somemembers. move access to NameMembers / slice
		Out.Add({"Nested"_Struct(XAYB)}, {"NestedXAYB"_Struct(AB)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			FInMembers XY = In[/*Nested*/0].StructMembers();
			FOutMembers AB = Out[/*NestedXAYB*/0].StructMembers();
			AB[/*A*/0].S32() = XY[/*X*/0].StructMembers()[/*A*/0].S32();
			AB[/*B*/1].S32() = XY[/*Y*/1].StructMembers()[/*B*/0].S32();
		});

		Out.Add({"Nested"_Struct(TwoTwo)}, {"NestedXBYA"_Struct(TwoTwo)}, [](FIns In, FOuts Out, FContext Ctx)
			{
				Out[/*NestedXBYA*/0].Struct() = In[/*Nested*/0].Struct();	
			});
		
		Out.Add({"AoS"_Struct(A).Range()}, /* drop As */ {}, [](FIns In, FOuts Out, FContext Ctx){});

		// Test splitting Pieces into three individually accessed members using two different ops
		Out.Add({"Pieces"_Struct(C), "Pieces"_Struct(D)}, {"PiecesCD"_Struct(AB)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			FOutMembers AB = Out[/*PiecesCD*/0].StructMembers();
			AB[/*A*/0].S32() = In[/*Pieces*/0].StructMembers()[/*C*/0].S32();
			AB[/*B*/1].S32() = In[/*Pieces*/1].StructMembers()[/*D*/0].S32();
		});
		Out.Add({"Pieces"_Struct(E)}, {"PiecesE"_S32}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*E*/0].S32() = In[/*Pieces*/0].StructMembers()[/*E*/0].S32();
		});
	});
	ExtractA.Rename<R0>({"Ness::Upgrade::Test", "FExtractB"});
}

////////////////////////////////////////////////////////////////////////////////////////////////

struct FBools
{
	bool A;
	bool B;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FBools, void, A, B);

struct FBits
{
	uint32 Bits;
	bool operator==(const FBits&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FBits, void, Bits);

void Record(TChroniclesOf<FBits> Out)
{
	FChronicler Bools(Out, "Ness::Upgrade::Test", "FBools");
	Bools.In<R0>([](IOps& Out)
	{
		// Must wait for FInjectA's injection of C and D
		Out.Add({~"A"_Bool, ~"B"_Bool, ~"C"_Bool, ~"D"_Bool}, {"Bits"_U32}, [](FIns In, FOuts Out, FContext Ctx)
		{
			uint32 A{In[0].OptBool().Get(false)};
			uint32 B{In[1].OptBool().Get(false)};
			uint32 C{In[2].OptBool().Get(false)};
			uint32 D{In[3].OptBool().Get(false)};
			Out[/*Bits*/0].U32() = (A << 3) | (B << 2) | (C << 1 ) | D;
		});
	});
	Bools.Rename<R0>({"Ness::Upgrade::Test", "FBits"});
}

struct FInjectA
{
	FBools Inner;	// Renamed into FBits
	bool C;			// Injected into Inner
	bool D;			// Injected into Inner
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FInjectA, void, Inner, C, D); 

struct FInjectB
{
	FBits Inner;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FInjectB, void, Inner); 

void Record(TChroniclesOf<FInjectB> Out)
{
	FChronicler FInjectA(Out, "Ness::Upgrade::Test", "FInjectA");
	FInjectA.In<R0>([](IOps& Out)
	{
		// Must run or be flushed before FBools fuses ABCD into Bits
		FMemberList CD = Out.ListSomeMembers(FTypename{"Ness::Upgrade::Test", "FBools"}, ~"C"_Bool, ~"D"_Bool);
		Out.Add({~"C"_Bool, ~"D"_Bool}, {"Inner"_Struct(CD)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			FOutMembers Bools = Out[0].StructMembers();
			Bools[/*C*/0].Bool() = In[/*C*/0].OptBool();
			Bools[/*D*/1].Bool() = In[/*D*/1].OptBool();
		});
	});
	FInjectA.Rename<R0>({"Ness::Upgrade::Test", "FInjectB"});
}

////////////////////////////////////////////////////////////////////////////////////////////////

struct FOrderInner1
{
	bool A;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FOrderInner1, void, A);

struct FOrderInner2
{
	uint8 ABCD;
	bool operator==(const FOrderInner2&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FOrderInner2, void, ABCD);

void Record(TChroniclesOf<FOrderInner2> Out)
{
	FChronicler OrderInner1(Out, "Ness::Upgrade::Test", "FOrderInner1");
	OrderInner1.In<R0>([](IOps& Out)
	{
		// Shouldn't flush this op before the outer op that injects B 
		Out.Add({~"A"_Bool, ~"B"_Bool}, {"AB"_U8}, [](FIns In, FOuts Out, FContext Ctx)
		{
			uint8 A{In[0].OptBool().Get(false)};
			uint8 B{In[1].OptBool().Get(false)};
			Out[/*AB*/0].U8() = static_cast<uint8>((A << 1) | B);
		});

		// This should run last for FOrder1::X, who gets CD injected
		Out.Add({~"AB"_U8, ~"CD"_U8}, {"ABCD"_U8}, [](FIns In, FOuts Out, FContext Ctx)
		{
			uint8 AB{In[0].OptU8().Get(0)};
			uint8 CD{In[1].OptU8().Get(0)};
			Out[/*ABCD*/0].U8() = static_cast<uint8>((AB << 2) | CD);
		});
	});
	OrderInner1.Rename<R0>({"Ness::Upgrade::Test", "FOrderInner2"});
}

struct FOrder1
{
	FOrderInner1 X, Y;
	bool XB, YB;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FOrder1, void, X, Y, XB, YB); 

struct FOrder2
{
	FOrderInner2 X, Y;
	bool operator==(const FOrder2&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FOrder2, void, X, Y); 

void Record(TChroniclesOf<FOrder2> Out)
{
	FChronicler FOrder1(Out, "Ness::Upgrade::Test", "FOrder1");
	FOrder1.In<R0>([](IOps& Out)
	{
		FMemberList B = Out.ListSomeMembers(FTypename{"Ness::Upgrade::Test", "FOrderInner1"}, "B"_Bool);
		// NEVER parameter guarantees these two op are blocked
		// They should be the first two flushed
		Out.Add({~"YB"_Bool, ~"NEVER"_Bool}, {"Y"_Struct(B)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*Y*/0].StructMembers()[/*B*/0].Bool() = In[/*YB*/0].OptBool().GetValue();
		});
		Out.Add({~"XB"_Bool, ~"NEVER"_Bool}, {"X"_Struct(B)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*X*/0].StructMembers()[/*B*/0].Bool() = In[/*XB*/0].OptBool().GetValue();
		});
		
		// This should run after Y's A,B -> AB
		FMemberList AB = Out.ListSomeMembers(FTypename{"Ness::Upgrade::Test", "FOrderInner1"}, "AB"_U8);
		FMemberList CD = Out.ListSomeMembers(FTypename{"Ness::Upgrade::Test", "FOrderInner1"}, "CD"_U8);
		Out.Add({"Y"_Struct(AB)}, {"X"_Struct(CD)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*X*/0].StructMembers()[/*CD*/0].U8() = static_cast<uint8>(In[/*Y*/0].StructMembers()[/*AB*/0].U8());
		});
	});
	FOrder1.Rename<R0>({"Ness::Upgrade::Test", "FOrder2"});
}

////////////////////////////////////////////////////////////////////////////////////////////////

struct FBeamOld
{
	int32 Dim = 0;
	int32 Meters = 0;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FBeamOld, void, Dim, Meters);

struct FBeam
{
	int32 DimGlow = 0;
	int32 Cm = 0;
	bool operator==(const FBeam&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FBeam, void, DimGlow, Cm);

void Record(TChroniclesOf<FBeam> Out)
{
	FChronicler BeamOld(Out, "Ness::Upgrade::Test", "FBeamOld");
	BeamOld.In<R0>([](IOps& Out)
	{
		// Must wait for FLampOld to inject Glow
		Out.Add({~"Dim"_S32, ~"Glow"_S32}, {"DimGlow"_S32}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*DimGlow*/0].S32() = In[/*Dim*/0].OptS32().Get(0) * 1000 + In[/*Glow*/1].OptS32().Get(0);
		});

		// Added later but must be flushed first, FLampOld needs Cm to make Glow. Scale is never saved.
		Out.Add({~"Meters"_S32, ~"Scale"_S32}, {"Cm"_S32}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*Cm*/0].S32() = In[/*Meters*/0].OptS32().Get(0) * In[/*Scale*/1].OptS32().Get(100);
		});
	});
	BeamOld.Rename<R0>({"Ness::Upgrade::Test", "FBeam"});
}

struct FLampOld
{
	FBeamOld Beam;
	int32 Reach = 0; // Fused into Beam.DimGlow together with Beam.Cm
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FLampOld, void, Beam, Reach);

struct FLamp
{
	FBeam Beam;
	bool operator==(const FLamp&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FLamp, void, Beam);

void Record(TChroniclesOf<FLamp> Out)
{
	FChronicler LampOld(Out, "Ness::Upgrade::Test", "FLampOld");
	LampOld.In<R0>([](IOps& Out)
	{
		FStructId Beam = Out.NameStruct({"Ness::Upgrade::Test", "FBeamOld"});
		FMemberList Cm = Out.ListMembersToCopy(Beam, ~"Cm"_S32);
		FMemberList Glow = Out.ListSomeMembers(Beam, "Glow"_S32);
		Out.Add({~"Reach"_S32, ~"Beam"_Struct(Cm)}, {"Beam"_Struct(Glow)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			FInMembers Beam = In[/*Beam*/1].OptStructMembers();
			int32 Cm = Beam ? Beam[/*Cm*/0].OptS32().Get(0) : 0;
			Out[/*Beam*/0].StructMembers()[/*Glow*/0].S32() = In[/*Reach*/0].OptS32().Get(0) + Cm;
		});
	});
	LampOld.Rename<R0>({"Ness::Upgrade::Test", "FLamp"});
}

////////////////////////////////////////////////////////////////////////////////////////////////

struct FKnobOld
{
	int32 Level = 0;
	int32 Fine = 0;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FKnobOld, void, Level, Fine);

struct FKnob
{
	int32 Total = 0;
	bool operator==(const FKnob&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FKnob, void, Total);

void Record(TChroniclesOf<FKnob> Out)
{
	FChronicler KnobOld(Out, "Ness::Upgrade::Test", "FKnobOld");
	KnobOld.In<R0>([](IOps& Out)
	{
		Out.Add({~"Level"_S32, ~"Fine"_S32}, {"Total"_S32}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*Total*/0].S32() = In[/*Level*/0].OptS32().Get(0) * 100 + In[/*Fine*/1].OptS32().Get(0);
		});
	});
	KnobOld.Rename<R0>({"Ness::Upgrade::Test", "FKnob"});
}

struct FGearOld
{
	int32 Speed = 0;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FGearOld, void, Speed);

struct FGear
{
	int32 Speed = 0;
	int32 Torque = 0;
	bool operator==(const FGear&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FGear, void, Speed, Torque);

void Record(TChroniclesOf<FGear> Out)
{
	FChronicler GearOld(Out, "Ness::Upgrade::Test", "FGearOld");
	GearOld.In<R0>([](IOps& Out)
	{
		Out.Add({"Speed"_S32}, {"Speed"_S32, "Torque"_S32}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*Speed*/0].S32() = In[/*Speed*/0].S32() + 1;
			Out[/*Torque*/1].S32() = In[/*Speed*/0].S32() * 10;
		});
	});
	GearOld.Rename<R0>({"Ness::Upgrade::Test", "FGear"});
}

struct FAxleOld
{
	FGearOld Front;
	FGearOld Rear;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FAxleOld, void, Front, Rear);

struct FAxle
{
	FGear Front;
	FGear Rear;
	int32 FrontPower = 0;
	int32 RearPower = 0;
	bool operator==(const FAxle&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FAxle, void, Front, Rear, FrontPower, RearPower);

void Record(TChroniclesOf<FAxle> Out)
{
	FChronicler AxleOld(Out, "Ness::Upgrade::Test", "FAxleOld");
	AxleOld.In<R0>([](IOps& Out)
	{
		FStructId Gear = Out.NameStruct({"Ness::Upgrade::Test", "FGearOld"});

		// Extracting Torque waits for the gear's own op, so Speed is the speed that op outputs regardless of listing order
		Out.Add({"Front"_Struct(Out.ListSomeMembers(Gear, "Speed"_S32, "Torque"_S32))}, {"FrontPower"_S32}, [](FIns In, FOuts Out, FContext Ctx)
		{
			FInMembers Gear = In[/*Front*/0].StructMembers();
			Out[/*FrontPower*/0].S32() = Gear[/*Speed*/0].S32() * 100 + Gear[/*Torque*/1].S32();
		});
		Out.Add({"Rear"_Struct(Out.ListSomeMembers(Gear, "Torque"_S32, "Speed"_S32))}, {"RearPower"_S32}, [](FIns In, FOuts Out, FContext Ctx)
		{
			FInMembers Gear = In[/*Rear*/0].StructMembers();
			Out[/*RearPower*/0].S32() = Gear[/*Speed*/1].S32() * 100 + Gear[/*Torque*/0].S32();
		});
	});
	AxleOld.Rename<R0>({"Ness::Upgrade::Test", "FAxle"});
}

struct FDialOld
{
	int32 Ticks = 0;
	int32 Bonus = 0;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FDialOld, void, Ticks, Bonus);

struct FDial
{
	int32 Ticks = 0;
	int32 Bonus = 0;
	bool operator==(const FDial&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FDial, void, Ticks, Bonus);

void Record(TChroniclesOf<FDial> Out)
{
	// An op that reads and writes the same member needs a bump or rename, all ops can run again on upgraded data
	FChronicler DialOld(Out, "Ness::Upgrade::Test", "FDialOld");
	DialOld.In<R0>([](IOps& Out)
	{
		Out.Add({"Ticks"_S32}, {"Ticks"_S32}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*Ticks*/0].S32() = In[/*Ticks*/0].S32() * 2;
		});
	});
	DialOld.Rename<R0>({"Ness::Upgrade::Test", "FDial"});
}

struct FClockOld
{
	FDialOld Dial;
	int32 Extra = 0;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FClockOld, void, Dial, Extra);

struct FClock
{
	FDial Dial;
	bool operator==(const FClock&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FClock, void, Dial);

void Record(TChroniclesOf<FClock> Out)
{
	FChronicler ClockOld(Out, "Ness::Upgrade::Test", "FClockOld");
	ClockOld.In<R0>([](IOps& Out)
	{
		FMemberList Bonus = Out.ListSomeMembers(FTypename{"Ness::Upgrade::Test", "FDialOld"}, "Bonus"_S32);
		Out.Add({"Extra"_S32}, {"Dial"_Struct(Bonus)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*Dial*/0].StructMembers()[/*Bonus*/0].S32() = In[/*Extra*/0].S32();
		});
	});
	ClockOld.Rename<R0>({"Ness::Upgrade::Test", "FClock"});
}

// Structs without upgrades of their own, with a saved member that has its default value
struct FPlainJ { int32 X = 0; int32 Y = 0; bool operator==(const FPlainJ&) const = default; };
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FPlainJ, void, X, Y);
struct FPlainM { FPlainJ J; bool operator==(const FPlainM&) const = default; };
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FPlainM, void, J);
struct FPlainOOld { FPlainM M; int32 P = 0; };
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FPlainOOld, void, M, P);
struct FPlainO { FPlainM M; bool operator==(const FPlainO&) const = default; };
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FPlainO, void, M);
void Record(TChroniclesOf<FPlainO> Out)
{
	FChronicler Old(Out, "Ness::Upgrade::Test", "FPlainOOld");
	Old.In<R0>([](IOps& Out)
	{
		FMemberList X = Out.ListSomeMembers(FTypename{"Ness::Upgrade::Test", "FPlainJ"}, "X"_S32);
		FMemberList JX = Out.ListSomeMembers(FTypename{"Ness::Upgrade::Test", "FPlainM"}, "J"_Struct(X));
		Out.Add({"P"_S32}, {"M"_Struct(JX)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[0].StructMembers()[0].StructMembers()[0].S32() = In[0].S32();
		});
	});
	Old.Rename<R0>({"Ness::Upgrade::Test", "FPlainO"});
}

struct FPanelOld
{
	FKnobOld Knob;
	int32 Level = 0; // Overrides Knob.Level
	int32 Boost = 0; // Added to Knob.Fine
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FPanelOld, void, Knob, Level, Boost);

struct FPanel
{
	FKnob Knob;
	bool operator==(const FPanel&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FPanel, void, Knob);

void Record(TChroniclesOf<FPanel> Out)
{
	FChronicler PanelOld(Out, "Ness::Upgrade::Test", "FPanelOld");
	PanelOld.In<R0>([](IOps& Out)
	{
		FStructId Knob = Out.NameStruct({"Ness::Upgrade::Test", "FKnobOld"});

		// Injected Level has precedence over the Level saved in Knob
		FMemberList Level = Out.ListSomeMembers(Knob, "Level"_S32);
		Out.Add({"Level"_S32}, {"Knob"_Struct(Level)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*Knob*/0].StructMembers()[/*Level*/0].S32() = In[/*Level*/0].S32();
		});

		// Steal Fine before Knob's own op gets it, boost it and inject it again
		FMemberList Fine = Out.ListSomeMembers(Knob, ~"Fine"_S32);
		Out.Add({~"Boost"_S32, ~"Knob"_Struct(Fine)}, {"Knob"_Struct(Fine)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			FInMembers Knob = In[/*Knob*/1].OptStructMembers();
			int32 Fine = Knob ? Knob[/*Fine*/0].OptS32().Get(0) : 0;
			Out[/*Knob*/0].StructMembers()[/*Fine*/0].S32() = Fine + In[/*Boost*/0].OptS32().Get(0);
		});
	});
	PanelOld.Rename<R0>({"Ness::Upgrade::Test", "FPanel"});
}

struct FTowerOld
{
	FPanelOld Panel;
	int32 Level = 0; // Overrides Panel.Level and Panel.Knob.Level
	int32 Extra = 0; // Added to Panel.Knob.Fine
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FTowerOld, void, Panel, Level, Extra);

struct FTower
{
	FPanel Panel;
	int32 Total = 0; // Copy of Panel.Knob.Total
	bool operator==(const FTower&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FTower, void, Panel, Total);

void Record(TChroniclesOf<FTower> Out)
{
	FChronicler TowerOld(Out, "Ness::Upgrade::Test", "FTowerOld");
	TowerOld.In<R0>([](IOps& Out)
	{
		FStructId Panel = Out.NameStruct({"Ness::Upgrade::Test", "FPanelOld"});
		FStructId Knob = Out.NameStruct({"Ness::Upgrade::Test", "FKnobOld"});

		// Injected straight into the knob, has precedence over the Level that FPanelOld injects
		FMemberList KnobLevel = Out.ListSomeMembers(Panel, "Knob"_Struct(Out.ListSomeMembers(Knob, "Level"_S32)));
		Out.Add({"Level"_S32}, {"Panel"_Struct(KnobLevel)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*Panel*/0].StructMembers()[/*Knob*/0].StructMembers()[/*Level*/0].S32() = In[/*Level*/0].S32();
		});

		// Steal Fine before FPanelOld steals it. FPanelOld then steals what this injects.
		FMemberList KnobFine = Out.ListSomeMembers(Panel, ~"Knob"_Struct(Out.ListSomeMembers(Knob, ~"Fine"_S32)));
		Out.Add({~"Extra"_S32, ~"Panel"_Struct(KnobFine)}, {"Panel"_Struct(KnobFine)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			FInMembers Panel = In[/*Panel*/1].OptStructMembers();
			FInMembers Knob = Panel ? Panel[/*Knob*/0].OptStructMembers() : Panel;
			int32 Fine = Knob ? Knob[/*Fine*/0].OptS32().Get(0) : 0;
			Out[/*Panel*/0].StructMembers()[/*Knob*/0].StructMembers()[/*Fine*/0].S32() = Fine + In[/*Extra*/0].OptS32().Get(0);
		});

		// Copy the Total that the knob's own op makes from what FPanelOld and FTowerOld inject
		FMemberList KnobTotal = Out.ListMembersToCopy(Panel, "Knob"_Struct(Out.ListMembersToCopy(Knob, "Total"_S32)));
		Out.Add({"Panel"_Struct(KnobTotal)}, {"Total"_S32}, [](FIns In, FOuts Out, FContext Ctx)
		{
			Out[/*Total*/0].S32() = In[/*Panel*/0].StructMembers()[/*Knob*/0].StructMembers()[/*Total*/0].S32();
		});
	});
	TowerOld.Rename<R0>({"Ness::Upgrade::Test", "FTower"});
}

////////////////////////////////////////////////////////////////////////////////////////////////

struct FPairOld
{
	int32 A = 0;
	int32 B = 0;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FPairOld, void, A, B);

struct FPair
{
	int32 B2 = 0;
	bool operator==(const FPair&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FPair, void, B2);

void Record(TChroniclesOf<FPair> Out)
{
	FChronicler PairOld(Out, "Ness::Upgrade::Test", "FPairOld");
	PairOld.In<R0>([](IOps& Out)
	{
		Out.Add({"B"_S32}, {"B2"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].S32() * 2; });
		Out.Add({"A"_S32}, /* drop A */ {}, [](FIns In, FOuts Out, FContext) {});
	});
	PairOld.Rename<R0>({"Ness::Upgrade::Test", "FPair"});
}

struct FBagOld
{
	TArray<FPairOld> Arr;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FBagOld, void, Arr);

struct FRowsOld
{
	TArray<FBools>			Rows;	// Renamed into FBits, no op touches the range
	TArray<TArray<FBools>>	Grid;
	TArray<FPairOld>		Pairs;	// A is extracted, what remains is renamed into FPair
	FPairOld				Single;	// Put into a range
	TArray<FPairOld>		Firsts;	// The first one is taken out of the range
	FBagOld					Bag;	// Its range is extracted whole
	int32					Old = 0;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FRowsOld, void, Rows, Grid, Pairs, Single, Firsts, Bag, Old);

struct FRows
{
	TArray<FBits>			Rows;
	TArray<TArray<FBits>>	Grid;
	TArray<FPair>			Pairs;
	TArray<int32>			As;
	TArray<FPair>			Singles;
	FPair					First;
	TArray<FPair>			Bagged;
	int32					New = 0;
	bool operator==(const FRows&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FRows, void, Rows, Grid, Pairs, As, Singles, First, Bagged, New);

void Record(TChroniclesOf<FRows> Out)
{
	FChronicler RowsOld(Out, "Ness::Upgrade::Test", "FRowsOld");
	RowsOld.In<R0>([](IOps& Out)
	{
		Out.Add({"Old"_S32}, {"New"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].S32(); });

		FMemberList A = Out.ListSomeMembers(FTypename{"Ness::Upgrade::Test", "FPairOld"}, "A"_S32);
		Out.Add({"Pairs"_Structs(A)}, {"As"_S32s}, [](FIns In, FOuts Out, FContext Ctx)
		{
			TInItems<FInMembers> Pairs = In[0].StructsMembers(1).Items();
			TFiller<int32> As = Out[0].S32s().New(Pairs.Num(), Ctx);
			for (FInMembers Pair : Pairs)
			{
				As << Pair[0].S32();
			}
		});

		// Saved structs move between a single member and a range as they are and are upgraded where they end up
		FStructId PairOld = Out.NameStruct({"Ness::Upgrade::Test", "FPairOld"});
		Out.Add({"Single"_Struct(PairOld)}, {"Singles"_Structs(PairOld)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			TFiller<FOutStruct> Singles = Out[0].Structs().New(1, Ctx);
			Singles << In[0].Struct();
		});
		Out.Add({"Firsts"_Structs(PairOld)}, {~"First"_Struct(PairOld)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			TInItems<FInStruct> Firsts = In[0].Structs().Items();
			if (Firsts.Num() > 0)
			{
				Out[0].Struct() = *Firsts.begin();
			}
		});

		// A saved range that is extracted from an inner struct is loosened for the op like any other op input
		FMemberList Arr = Out.ListMembers(FTypename{"Ness::Upgrade::Test", "FBagOld"}, "Arr"_Structs(PairOld));
		Out.Add({"Bag"_Struct(Arr)}, {"Bagged"_Structs(PairOld)}, [](FIns In, FOuts Out, FContext Ctx)
		{
			TInItems<FInStruct> Items = In[0].StructMembers()[0].Structs().Items();
			TFiller<FOutStruct> Bagged = Out[0].Structs().New(Items.Num(), Ctx);
			Bagged << Items;
		});
	});
	RowsOld.Rename<R0>({"Ness::Upgrade::Test", "FRows"});
}

////////////////////////////////////////////////////////////////////////////////////////////////

struct FKeepOld
{
	TArray<FTwo>			Twos;
	TArray<EFlat>			Flats;
	TArray<TArray<FOne>>	Ones;
	int32					Old = 0;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FKeepOld, void, Twos, Flats, Ones, Old);

struct FKeep
{
	TArray<FTwo>			Twos;
	TArray<EFlat>			Flats;
	TArray<TArray<FOne>>	Ones;
	int32					New = 0;
	bool operator==(const FKeep&) const = default;
};
NESS_REFLECT_STRUCT(Ness::Upgrade::Test, FKeep, void, Twos, Flats, Ones, New);

void Record(TChroniclesOf<FKeep> Out)
{
	// No op touches the ranges
	FChronicler KeepOld(Out, "Ness::Upgrade::Test", "FKeepOld");
	KeepOld.In<R0>([](IOps& Out)
	{
		Out.Add({"Old"_S32}, {"New"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].S32(); });
	});
	KeepOld.Rename<R0>({"Ness::Upgrade::Test", "FKeep"});
}

////////////////////////////////////////////////////////////////////////////////////////////////

// Untyped test helpers

static FDeclId IndexDecl(FTypename Name)
{
	return GIds.IndexDeclId(GIds.MakeType(Name.Scope, Name.Name));
}

// Records one version of a struct
static void Chronicle(FHistory& History, FTypename Name, uint16 Version, void (*AddOps)(IOps&))
{
	FChronicles Chronicles(History, IndexDecl(Name));
	IOps& Ops = *Chronicles.CreateVersion(Name, Version);
	AddOps(Ops);
	Chronicles.CommitVersion(&Ops);
}

static bool IsLooseStruct(const FLooseMember& Member)
{
	return Member && Member.GetType().IsStruct() && !Member.GetValue().Meta.InnermostSchema;
}

static bool IsSourceStruct(const FLooseMember& Member)
{
	return Member && Member.GetType().IsStruct() && Member.GetValue().Meta.InnermostSchema;
}

// @return a set or mismatched member
static const FLooseMember* FindLoose(const FUpgradedBatch& Batch, FDeclId Id, TConstArrayView64<FLooseMember> Members, const char* Name)
{
	for (const FLooseMember& Member : Members)
	{
		if ((Member || Member.IsMismatch()) && Batch.ResolveName(Id, Member) == Name)
		{
			return &Member;
		}
	}
	return nullptr;
}

static const FLooseMember* FindLoose(const FUpgradedBatch& Batch, const FUpgradedInstance& Root, const char* Name)
{
	return FindLoose(Batch, Root.Type, TConstArrayView64<FLooseMember>(Root.Loose), Name);
}

static const FLooseMember* FindLoose(const FUpgradedBatch& Batch, const FLooseMember& Struct, const char* Name)
{
	CHECK(IsLooseStruct(Struct));
	return IsLooseStruct(Struct) ? FindLoose(Batch, Struct.GetType().InnermostId.Get().AsStructDeclId(), MakeArrayView64(Struct.GetValue().Data.Struct.Loose, Struct.GetValue().Meta.Num), Name) : nullptr;
}

// @return an unset member if the member is absent, which also fails the test
static const FLooseMember& GetLoose(const FLooseMember* Member)
{
	static const FLooseMember Absent(FLooseType{}, FLooseValue{});
	CHECK(Member);
	return Member ? *Member : Absent;
}

static const FLooseMember& GetLoose(const FUpgradedBatch& Batch, const FUpgradedInstance& Root, const char* Name)
{
	return GetLoose(FindLoose(Batch, Root, Name));
}

static const FLooseMember& GetLoose(const FUpgradedBatch& Batch, const FLooseMember& Struct, const char* Name)
{
	return GetLoose(FindLoose(Batch, Struct, Name));
}

static int32 GetS32(const FLooseMember& Member)
{
	CHECK(Member);
	return Member ? static_cast<int32>(Member.GetValue().Data.Arithmetic) : MIN_int32;
}

static EMismatch GetMismatch(const FLooseMember& Member)
{
	return Member.GetValue().Meta.Mismatch;
}

template<int32 Add, int32 Mul = 1>
static void Scale(FIns In, FOuts Out, FContext)
{
	Out[0].S32() = In[0].S32() * Mul + Add;
}

static void MoveStruct(FIns In, FOuts Out, FContext)
{
	Out[0].Struct() = In[0].Struct();
}

// Captureless test lambdas read their parameters from here
static uint16 GSavedVersion = 0;
static int32 GExpected[2] = {};

static void DeclareUnits(FUnboundDeclarations& Types, uint16 UnitVersion, const char* UnitName = "Unit")
{
	const FStructDeclaration& Unit = Types.Declare("Test", UnitName, {"Length"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, UnitVersion);
	Types.Declare("Test", "Holder", {"Unit"}, {FMemberSpec(Unit.Id)}, EMemberPresence::AllowSparse);
}

// Test.Unit:		v0 Length * 100, v1 Length + 1, v2 is final
// Test.OldUnit:	v0 Len -> Length * 100, renamed into Test.Unit v1
// Test.Holder:		has no upgrades, only its Unit member changes
static void ChronicleUnits(FTestUpgrades Upgrades)
{
	DeclareUnits(Upgrades.NewTypes, 2);

	// Recorded out of order and interleaved on purpose
	Chronicle(Upgrades.History, {"Test", "Unit"}, 1, [](IOps& Ops)
	{
		Ops.Add({"Length"_S32}, {"Length"_S32}, &Scale<1>);
		Ops.Bump(2);
	});
	Chronicle(Upgrades.History, {"Test", "OldUnit"}, 0, [](IOps& Ops)
	{
		Ops.Add({"Len"_S32}, {"Length"_S32}, &Scale<0, 100>);
		Ops.Rename({"Test", "Unit"}, 1);
	});
	Chronicle(Upgrades.History, {"Test", "Unit"}, 0, [](IOps& Ops)
	{
		Ops.Add({"Length"_S32}, {"Length"_S32}, &Scale<0, 100>);
		Ops.Bump(1);
	});
}

// Saves a Test.Holder with a unit of length 2 and a unit of length 3
static void SaveUnits(FBatchWriter& Batch, const char* UnitName, const char* LengthName, uint16 Version)
{
	const FStructDeclaration& Unit = Batch.OldTypes.Declare("Test", UnitName, {LengthName}, {SpecS32}, EMemberPresence::AllowSparse, NoId, Version);
	const FStructDeclaration& Holder = Batch.OldTypes.Declare("Test", "Holder", {"Unit"}, {FMemberSpec(Unit.Id)}, EMemberPresence::AllowSparse);

	FMemberBuilder Members;
	Members.Add(Unit.MemberNames[0], 2);
	FMemberBuilder Outer;
	Outer.AddStruct(Holder.MemberNames[0], Unit.Id, Batch.Build(Members, Unit));
	Batch.Save(Holder.Id, Batch.Build(Outer, Holder));

	Members.Add(Unit.MemberNames[0], 3);
	Batch.Save(Unit.Id, Batch.Build(Members, Unit));
}

// Checks the upgraded units against GExpected
static void TestUnits(FUpgradedBatch Batch)
{
	REQUIRE(Batch.Roots.Num() == 2);
	CHECK(Batch.Roots[0].Fixed);
	CHECK(Batch.Roots[0].Mismatch == EMismatch::No);
	const FLooseMember& Unit = GetLoose(Batch, Batch.Roots[0], "Unit");
	CHECK(Unit.GetType().InnermostVersion == 2);
	CHECK(GetS32(GetLoose(Batch, Unit, "Length")) == GExpected[0]);

	CHECK(Batch.Roots[1].Fixed);
	CHECK(Batch.Roots[1].Type == IndexDecl({"Test", "Unit"}));
	CHECK(GetS32(GetLoose(Batch, Batch.Roots[1], "Length")) == GExpected[1]);
}

// Checks that neither root was upgraded since the unit's version is mismatched
static void TestMismatchedUnits(FUpgradedBatch Batch, EMismatch Expected, const char* LengthName = "Length")
{
	REQUIRE(Batch.Roots.Num() == 2);
	CHECK(Batch.Roots[0].Fixed == nullptr);
	CHECK(Batch.Roots[0].Mismatch == EMismatch::Inners);
	CHECK(GetMismatch(GetLoose(Batch, Batch.Roots[0], "Unit")) == Expected);

	// The members are returned as they were when the upgrade stopped
	CHECK(Batch.Roots[1].Fixed == nullptr);
	CHECK(Batch.Roots[1].Mismatch == Expected);
	CHECK(GetS32(GetLoose(Batch, Batch.Roots[1], LengthName)) == 3);
}

////////////////////////////////////////////////////////////////////////////////////////////////

// Inheritance test helpers

// The super is the member without name
template<class RootOrStruct>
static const FLooseMember* FindSuper(const FUpgradedBatch& Batch, const RootOrStruct& In)
{
	return FindLoose(Batch, In, "");
}

template<class RootOrStruct>
static const FLooseMember& GetSuper(const FUpgradedBatch& Batch, const RootOrStruct& In)
{
	return GetLoose(Batch, In, "");
}

// A super is a static struct of its type, also when it was saved as a dynamic struct
static bool IsStructType(const FLooseMember& Member, FTypename Type, uint16 Version = 0)
{
	const FLooseType Expected = { .InnermostType = InnermostStaticStruct, .InnermostVersion = Version, .InnermostId = FInnerId(IndexDecl(Type)) };
	return Member.GetType().Compare(Expected);
}

static TConstArrayView<FBuiltMember> ViewMembers(const FBuiltStruct* Struct)
{
	CHECK(Struct);
	return Struct ? MakeArrayView(Struct->Members, Struct->NumMembers) : TConstArrayView<FBuiltMember>();
}

static const FBuiltMember* FindBuilt(const FBuiltStruct* Struct, const char* Name)
{
	const FMemberId Id = GIds.NameMember(Name);
	return ViewMembers(Struct).FindByPredicate([Id](const FBuiltMember& Member) { return Member.Name && Member.Name.Get() == Id; });
}

static int32 GetBuiltS32(const FBuiltStruct* Struct, const char* Name)
{
	const FBuiltMember* Member = FindBuilt(Struct, Name);
	CHECK(Member);
	return Member ? static_cast<int32>(Member->Value.Leaf) : MIN_int32;
}

static const FBuiltStruct* GetBuiltStruct(const FBuiltStruct* Struct, const char* Name)
{
	const FBuiltMember* Member = FindBuilt(Struct, Name);
	CHECK(Member);
	return Member ? Member->Value.Struct : nullptr;
}

static bool HasBuiltSuper(const FBuiltStruct* Struct)
{
	const TConstArrayView<FBuiltMember> Members = ViewMembers(Struct);
	return Members.Num() > 0 && IsSuper(Members[0].DeepType.Type);
}

// @return the built super, which must be of a type. Building skips the supers that have no members of their own.
static const FBuiltStruct* GetBuiltSuper(const FBuiltStruct* Struct, FTypename Type)
{
	const bool bOfType = HasBuiltSuper(Struct) && Struct->Members[0].DeepType.InnermostId == ToOptional(FInnerId(IndexDecl(Type)));
	CHECK(bOfType);
	return bOfType ? Struct->Members[0].Value.Struct : nullptr;
}

// Test.Low, Test.Mid : Test.Low and Test.Top : Test.Mid with an S32 member each
struct FLineage
{
	const FStructDeclaration&	Low;
	const FStructDeclaration&	Mid;
	const FStructDeclaration&	Top;
};

static FLineage DeclareLineage(FUnboundDeclarations& Types, const char* LowMember = "LInt", const char* MidMember = "MInt", const char* TopMember = "TInt")
{
	const FStructDeclaration& Low = Types.Declare("Test", "Low", {LowMember}, {SpecS32}, EMemberPresence::AllowSparse);
	const FStructDeclaration& Mid = Types.Declare("Test", "Mid", {MidMember}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id));
	const FStructDeclaration& Top = Types.Declare("Test", "Top", {TopMember}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Mid.Id));
	return {Low, Mid, Top};
}

// Adds the members of a Test.Top. A struct without value has no member, a save skips it if it is a super.
static void AddTop(FMemberBuilder& Members, const FBatchWriter& Batch, const FLineage& Types, TOptional<int32> L, TOptional<int32> M, TOptional<int32> T)
{
	if (L)
	{
		Members.Add(Types.Low.MemberNames[0], *L);
	}
	Batch.BuildSuper(Members, Types.Low);
	if (M)
	{
		Members.Add(Types.Mid.MemberNames[0], *M);
	}
	Batch.BuildSuper(Members, Types.Mid);
	if (T)
	{
		Members.Add(Types.Top.MemberNames[0], *T);
	}
}

static void SaveTop(FBatchWriter& Batch, const FLineage& Types, TOptional<int32> L, TOptional<int32> M, TOptional<int32> T)
{
	FMemberBuilder Members;
	AddTop(Members, Batch, Types, L, M, T);
	Batch.Save(Types.Top.Id, Batch.Build(Members, Types.Top));
}

// Saves five Test.Top that differ in which supers they have, the super of a Top is saved as a Mid or as a Low
static void SaveLineage(FBatchWriter& Batch, const FLineage& Types)
{
	SaveTop(Batch, Types, 1, 2, 3);					// 0: Top : Mid : Low
	SaveTop(Batch, Types, 4, NullOpt, 5);			// 1: Top : Low, Mid is skipped
	SaveTop(Batch, Types, NullOpt, NullOpt, 6);		// 2: Top
	SaveTop(Batch, Types, NullOpt, 8, 9);			// 3: Top : Mid
	SaveTop(Batch, Types, 10, 11, NullOpt);			// 4: Top : Mid : Low, Top has no member of its own
}

////////////////////////////////////////////////////////////////////////////////////////////////

TEST_CASE_NAMED(FNessUpgradeTest, "System::Ness::Upgrade", "[Ness][SmokeFilter]")
{
	FFixture Fixture;
	
	SECTION("Inject")
	{
		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		TScopedStructUpgradeBinding<FBits> FBits(*History);
		TScopedStructUpgradeBinding<FInjectB> InjectB(*History);

		// False members aren't saved, so this covers all combinations of missing members and missing inner struct
		Run(*History,
			[](FBatchSaver& Batch)
			{
				Batch.Bind<FBools>();
				for (bool A : {false, true})
					for (bool B : {false, true})
						for (bool C : {false, true})
							for (bool D : {false, true})
								Batch.Save(FInjectA{{A,B},C,D});
			},
			[](FBatchLoader& Batch)
			{
				for (uint32 I = 0; I < 16; ++I)
				{
					CHECK(Batch.Load<FInjectB>(I).Inner.Bits == I);
				}
			});
	}

	SECTION("Order")
	{
		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		TScopedStructUpgradeBinding<FOrderInner2> OrderInner2(*History);
		TScopedStructUpgradeBinding<FOrder2> Order2(*History);

		Run(*History,
			[](FBatchSaver& Batch)
			{
				Batch.Bind<FOrderInner1>();
				for (bool XA : {false, true})
					for (bool XB : {false, true})
						for (bool YA : {false, true})
							for (bool YB : {false, true})
								Batch.Save(FOrder1{{XA},{YA},XB,YB});
			},
			[](FBatchLoader& Batch)
			{
				for (uint8 I = 0; I < 16; ++I)
				{
					CHECK(Batch.Load<FOrder2>(I) == FOrder2{ .X = {I}, .Y = {0} });
				}
			});
	}

	SECTION("Reorder")
	{
		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		TScopedStructUpgradeBinding<FBeam> Beam(*History);
		TScopedStructUpgradeBinding<FLamp> Lamp(*History);

		// Zero members aren't saved
		Run(*History,
			[](FBatchSaver& Batch)
			{
				Batch.Bind<FBeamOld>();
				for (int32 Dim : {0, 3})
					for (int32 Meters : {0, 2})
						for (int32 Reach : {0, 5})
							Batch.Save(FLampOld{{Dim, Meters}, Reach});
			},
			[](FBatchLoader& Batch)
			{
				int32 Idx = 0;
				for (int32 Dim : {0, 3})
					for (int32 Meters : {0, 2})
						for (int32 Reach : {0, 5})
						{
							const int32 Cm = Meters * 100;
							CHECK(Batch.Load<FLamp>(Idx++).Beam == FBeam{ .DimGlow = Dim * 1000 + Reach + Cm, .Cm = Cm });
						}
			});
	}

	SECTION("Together")
	{
		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		TScopedStructUpgradeBinding<FGear> Gear(*History);
		TScopedStructUpgradeBinding<FAxle> Axle(*History);
		Run(*History,
			[](FBatchSaver& Batch)
			{
				Batch.Bind<FGearOld>();
				Batch.Save(FAxleOld{{3}, {5}});
			},
			[](FBatchLoader& Batch)
			{
				CHECK(Batch.Load<FAxle>(0) == FAxle{{}, {}, 430, 650});
			});
	}

	SECTION("Once")
	{
		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		TScopedStructUpgradeBinding<FDial> Dial(*History);
		TScopedStructUpgradeBinding<FClock> Clock(*History);
		Run(*History,
			[](FBatchSaver& Batch)
			{
				Batch.Bind<FDialOld>();
				Batch.Save(FClockOld{{3, 0}, 7});
			},
			[](FBatchLoader& Batch)
			{
				// The old dial's op doubles Ticks once, what remains of the dial is a renamed dial
				CHECK(Batch.Load<FClock>(0) == FClock{{6, 7}});
			});
	}

	SECTION("Rebound")
	{
		// Chronicles are erased with their binding, including what the dial's chronicles recorded for the old dial,
		// so both can be recorded again in the same history after it was used
		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		for (int32 Round = 0; Round < 2; ++Round)
		{
			TScopedStructUpgradeBinding<FDial> Dial(*History);
			TScopedStructUpgradeBinding<FClock> Clock(*History);
			Run(*History,
				[](FBatchSaver& Batch)
				{
					Batch.Bind<FDialOld>();
					Batch.Save(FClockOld{{3, 0}, 7});
				},
				[](FBatchLoader& Batch)
				{
					CHECK(Batch.Load<FClock>(0) == FClock{{6, 7}});
				});
		}
	}

	SECTION("Plain")
	{
		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		TScopedStructBinding<FPlainJ, FDefaultRuntime> J;
		TScopedStructBinding<FPlainM, FDefaultRuntime> M;
		TScopedStructUpgradeBinding<FPlainO> Plain(*History);
		Run(*History,
			[](FBatchSaver& Batch)
			{
				Batch.Save(FPlainOOld{{{0, 5}}, 7}); Batch.Save(FPlainOOld{{{3, 5}}, 7});
			},
			[](FBatchLoader& Batch)
			{
				CHECK(Batch.Load<FPlainO>(0) == FPlainO{{{7, 5}}}); CHECK(Batch.Load<FPlainO>(1) == FPlainO{{{7, 5}}});
			});
	}

	SECTION("Overload")
	{
		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		TScopedStructUpgradeBinding<FKnob> Knob(*History);
		TScopedStructUpgradeBinding<FPanel> Panel(*History);

		// Zero members aren't saved
		Run(*History,
			[](FBatchSaver& Batch)
			{
				Batch.Bind<FKnobOld>();
				for (int32 KnobLevel : {0, 1})
					for (int32 Fine : {0, 3})
						for (int32 Level : {0, 2})
							for (int32 Boost : {0, 4})
								Batch.Save(FPanelOld{{KnobLevel, Fine}, Level, Boost});
			},
			[](FBatchLoader& Batch)
			{
				int32 Idx = 0;
				for (int32 KnobLevel : {0, 1})
					for (int32 Fine : {0, 3})
						for (int32 Level : {0, 2})
							for (int32 Boost : {0, 4})
							{
								CHECK(Batch.Load<FPanel>(Idx++).Knob.Total == (Level ? Level : KnobLevel) * 100 + Fine + Boost);
							}
			});
	}

	SECTION("Nested")
	{
		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		TScopedStructUpgradeBinding<FKnob> Knob(*History);
		TScopedStructUpgradeBinding<FPanel> Panel(*History);
		TScopedStructUpgradeBinding<FTower> Tower(*History);

		// Zero members aren't saved
		Run(*History,
			[](FBatchSaver& Batch)
			{
				Batch.Bind<FKnobOld>();
				Batch.Bind<FPanelOld>();
				for (int32 KnobLevel : {0, 1})
					for (int32 Fine : {0, 3})
						for (int32 Level : {0, 2})
							for (int32 Boost : {0, 4})
								for (int32 TowerLevel : {0, 7})
									for (int32 Extra : {0, 50})
										Batch.Save(FTowerOld{{{KnobLevel, Fine}, Level, Boost}, TowerLevel, Extra});
			},
			[](FBatchLoader& Batch)
			{
				int32 Idx = 0;
				for (int32 KnobLevel : {0, 1})
					for (int32 Fine : {0, 3})
						for (int32 Level : {0, 2})
							for (int32 Boost : {0, 4})
								for (int32 TowerLevel : {0, 7})
									for (int32 Extra : {0, 50})
									{
										const int32 Total = (TowerLevel ? TowerLevel : Level ? Level : KnobLevel) * 100 + Fine + Boost + Extra;
										CHECK(Batch.Load<FTower>(Idx++) == FTower{ .Panel = {{Total}}, .Total = Total });
									}
			});
	}

	SECTION("Enums")
	{
	}

	SECTION("Basics")
	{
		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		TScopedStructUpgradeBinding<FBasic> Basic(*History);
		TScopedEnumDeclaration<EFlag, EEnumMode::Flag, FDefaultRuntime> Flag;
		TScopedStructBinding<FPoint, FDefaultRuntime> Point;

		Run(*History,
			[](FBatchSaver& Batch)
			{
				Batch.Save(FBasicOld{
					.Widen=1, .Rename=2, .Reorder=3, .Drop=4, .Unchanged=5, .FlagA=false, .FlagB=true, 
					.PointX=6.f, .PointY=7.f, .Guid=FGuid(0x01234567, 0x89ABCDEF,0,0xFFFFFFFF)});
			}, 
			[](FBatchLoader& Batch)
			{
				CHECK(Batch.Load<FBasic>(0) == FBasic{
					.Widen=1, .Reorder=3, .Renamed=2, .Unchanged=5, .Flags=EFlag::B, 
					.Point={6.f, 7.f}, .GuidAB=0x0123456789ABCDEF, .GuidCD=0xFFFFFFFF});
			});
	}

	SECTION("Ranges")
	{
		TScopedStructBinding<FPoint, FDefaultRuntime> Point;
		TScopedStructBinding<FPoints, FDefaultRuntime> Points;
		TScopedStructBinding<FStr, FDefaultRuntime> Str;
		TScopedEnumDeclaration<EFlat, EEnumMode::Flat, FDefaultRuntime> Flat;
		TScopedEnumDeclaration<EFlag, EEnumMode::Flag, FDefaultRuntime> Flag;

		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		TScopedStructUpgradeBinding<FRangesB> RangesB(*History);
		Run(*History,
			[](FBatchSaver& Batch)
			{
				Batch.Save(FRangesA{.Leaves = {0,1,2,3}, .String = {'h','i'}, .Points = {{1,5}, {2,6}, {3,7}}, 
									.Series = {{}, {{1,2}, {3,4}, {5,6}}, {}, {{7,8}}, {}},
									.Unterminated = {'l','o'}, .Sorted = {EFlat::A, EFlat::B, EFlat::C},
									.Enums = {EFlat::A, EFlat::C}, .Bools = {true, false, true} });
			}, 
			[](FBatchLoader& Batch)
			{
				FRangesB B = Batch.Load<FRangesB>(0);
				CHECK(B == FRangesB{.Leaves = {EFlag::None, EFlag::A, EFlag::B, EFlag::AB}, .String = {{'h', 'i',}}, .Points = {{1,2,3},{5,6,7}},
									.Series = {{1,2}, {3,4}, {5,6}, {7,8}}, .SeriesStarts = {0,0,3,3,4}, 
									.Terminated = {'l','o','\0'}, .Reversed = {EFlat::C, EFlat::B, EFlat::A},
									.Cycled = {EFlat::B, EFlat::A}, .Negated = {false, true, false}});
			});
	}
	
	SECTION("Versions")
	{
		SECTION("Bumps")
		{
			// Each saved version runs the ops of its own and later versions
			GSavedVersion = 0;
			GExpected[0] = 201;
			GExpected[1] = 301;
			RunUntyped([](FBatchWriter& Batch) { SaveUnits(Batch, "Unit", "Length", GSavedVersion); }, &ChronicleUnits, &TestUnits);

			GSavedVersion = 1;
			GExpected[0] = 3;
			GExpected[1] = 4;
			RunUntyped([](FBatchWriter& Batch) { SaveUnits(Batch, "Unit", "Length", GSavedVersion); }, &ChronicleUnits, &TestUnits);
		}

		SECTION("Renames")
		{
			// Renamed into version 1 of the new struct, which skips the ops of version 0
			GExpected[0] = 201;
			GExpected[1] = 301;
			RunUntyped([](FBatchWriter& Batch) { SaveUnits(Batch, "OldUnit", "Len", 0); }, &ChronicleUnits, &TestUnits);
		}

		SECTION("Parked")
		{
			// Test.Old is renamed into Test.Middle, which is renamed into Test.New
			// Test.Crate injects its Seed into its Part as the Stamp of a Test.Middle. Seed is saved before Part.
			// The middle that the injection creates gets the part once that has been renamed, with a member name that the middle didn't know of.
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Old = Batch.OldTypes.Declare("Test", "Old", {"Payload"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Crate = Batch.OldTypes.Declare("Test", "Crate", {"Seed", "Part"}, {SpecS32, FMemberSpec(Old.Id)}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(Old.MemberNames[0], 7);
				FMemberBuilder Outer;
				Outer.Add(Crate.MemberNames[0], 9);
				Outer.AddStruct(Crate.MemberNames[1], Old.Id, Batch.Build(Members, Old));
				Batch.Save(Crate.Id, Batch.Build(Outer, Crate));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& New = Upgrades.NewTypes.Declare("Test", "New", {"Stamp", "Payload"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Crate", {"Part"}, {FMemberSpec(New.Id)}, EMemberPresence::AllowSparse);

				Chronicle(Upgrades.History, {"Test", "Old"}, 0, [](IOps& Ops) { Ops.Rename({"Test", "Middle"}, 0); });
				Chronicle(Upgrades.History, {"Test", "Middle"}, 0, [](IOps& Ops) { Ops.Rename({"Test", "New"}, 0); });
				Chronicle(Upgrades.History, {"Test", "Crate"}, 0, [](IOps& Ops)
				{
					FMemberList Stamp = Ops.ListSomeMembers(FTypename{"Test", "Middle"}, "Stamp"_S32);
					Ops.Add({"Seed"_S32}, {"Part"_Struct(Stamp)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].S32() = In[0].S32(); });
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				const FLooseMember& Part = GetLoose(Batch, Batch.Roots[0], "Part");
				CHECK(Part.GetType().InnermostId.Get().AsStructDeclId() == IndexDecl({"Test", "New"}));
				CHECK(GetS32(GetLoose(Batch, Part, "Stamp")) == 9);
				CHECK(GetS32(GetLoose(Batch, Part, "Payload")) == 7);
			});
		}

		SECTION("Future")
		{
			RunUntyped([](FBatchWriter& Batch) { SaveUnits(Batch, "Unit", "Length", 3); }, &ChronicleUnits,
				[](FUpgradedBatch Batch) { TestMismatchedUnits(Batch, EMismatch::Future); });

			// A renamed struct has no version after the renamed one
			RunUntyped([](FBatchWriter& Batch) { SaveUnits(Batch, "OldUnit", "Len", 1); }, &ChronicleUnits,
				[](FUpgradedBatch Batch) { TestMismatchedUnits(Batch, EMismatch::Future, "Len"); });

			// A struct without members has a version too
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Marker = Batch.OldTypes.Declare("Test", "Marker", {}, {}, EMemberPresence::RequireAll, NoId, 3);
				FMemberBuilder Members;
				Batch.Save(Marker.Id, Batch.Build(Members, Marker));
			},
			[](FTestUpgrades Upgrades) { Upgrades.NewTypes.Declare("Test", "Marker", {}, {}, EMemberPresence::RequireAll, NoId, 2); },
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed == nullptr);
				CHECK(Batch.Roots[0].Mismatch == EMismatch::Future);
			});
		}

		SECTION("Outdated")
		{
			// The ops of version 0 are no longer relevant
			RunUntyped([](FBatchWriter& Batch) { SaveUnits(Batch, "Unit", "Length", 0); },
				[](FTestUpgrades Upgrades)
				{
					DeclareUnits(Upgrades.NewTypes, 2);
					Chronicle(Upgrades.History, {"Test", "Unit"}, 1, [](IOps& Ops)
					{
						Ops.Add({"Length"_S32}, {"Length"_S32}, &Scale<1>);
						Ops.Bump(2);
					});
				},
				[](FUpgradedBatch Batch) { TestMismatchedUnits(Batch, EMismatch::Outdated); });

			// Without upgrades only the declared version is known
			RunUntyped([](FBatchWriter& Batch) { SaveUnits(Batch, "Unit", "Length", 0); },
				[](FTestUpgrades Upgrades) { DeclareUnits(Upgrades.NewTypes, 2); },
				[](FUpgradedBatch Batch) { TestMismatchedUnits(Batch, EMismatch::Outdated); });
		}

		SECTION("Unknown")
		{
			// Test.Gone is neither declared nor has any upgrades
			RunUntyped([](FBatchWriter& Batch) { SaveUnits(Batch, "Gone", "Length", 0); },
				[](FTestUpgrades Upgrades) { DeclareUnits(Upgrades.NewTypes, 0, "Other"); },
				[](FUpgradedBatch Batch) { TestMismatchedUnits(Batch, EMismatch::Unknown); });

			// Nor is it known what its upgrades make of it when they neither rename it nor end at a declared version
			RunUntyped([](FBatchWriter& Batch) { SaveUnits(Batch, "Gone", "Length", 0); },
				[](FTestUpgrades Upgrades)
				{
					DeclareUnits(Upgrades.NewTypes, 0, "Other");
					Chronicle(Upgrades.History, {"Test", "Gone"}, 0, [](IOps& Ops) { Ops.Bump(1); });
				},
				[](FUpgradedBatch Batch) { TestMismatchedUnits(Batch, EMismatch::Unknown); });

			// Only the final step gives up on it, an op of a later version can still take it
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Gone = Batch.OldTypes.Declare("Test", "Gone", {"Length"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Keeper = Batch.OldTypes.Declare("Test", "Keeper", {"Old"}, {FMemberSpec(Gone.Id)}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(Gone.MemberNames[0], 2);
				FMemberBuilder Outer;
				Outer.AddStruct(Keeper.MemberNames[0], Gone.Id, Batch.Build(Members, Gone));
				Batch.Save(Keeper.Id, Batch.Build(Outer, Keeper));
			},
			[](FTestUpgrades Upgrades)
			{
				Upgrades.NewTypes.Declare("Test", "Keeper", {"Length"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 1);
				Chronicle(Upgrades.History, {"Test", "Keeper"}, 0, [](IOps& Ops) { Ops.Bump(1); });
				Chronicle(Upgrades.History, {"Test", "Keeper"}, 1, [](IOps& Ops)
				{
					FMemberList Length = Ops.ListMembers(FTypename{"Test", "Gone"}, "Length"_S32);
					Ops.Add({"Old"_Struct(Length)}, {"Length"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].S32(); });
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "Length")) == 2);
			});
		}

		SECTION("Members")
		{
			// Test.Part:	v0 X + 1, v1 X + 100 and Y + 10, v2 is final
			// Test.Whole:	v0 renames OldPart to Part as a v0 part, v1 extracts X from a v1 part, v2 is final
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Part = Batch.OldTypes.Declare("Test", "Part", {"X", "Y"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Whole = Batch.OldTypes.Declare("Test", "Whole", {"OldPart"}, {FMemberSpec(Part.Id)}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(Part.MemberNames[0], 1);
				Members.Add(Part.MemberNames[1], 2);
				FMemberBuilder Outer;
				Outer.AddStruct(Whole.MemberNames[0], Part.Id, Batch.Build(Members, Part));
				Batch.Save(Whole.Id, Batch.Build(Outer, Whole));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Part = Upgrades.NewTypes.Declare("Test", "Part", {"X", "Y"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse, NoId, 2);
				Upgrades.NewTypes.Declare("Test", "Whole", {"Part", "SeenX"}, {FMemberSpec(Part.Id), SpecS32}, EMemberPresence::AllowSparse, NoId, 2);

				Chronicle(Upgrades.History, {"Test", "Part"}, 0, [](IOps& Ops)
				{
					Ops.Add({"X"_S32}, {"X"_S32}, &Scale<1>);
					Ops.Bump(1);
				});
				Chronicle(Upgrades.History, {"Test", "Part"}, 1, [](IOps& Ops)
				{
					Ops.Add({"X"_S32}, {"X"_S32}, &Scale<100>);
					Ops.Add({"Y"_S32}, {"Y"_S32}, &Scale<10>);
					Ops.Bump(2);
				});
				Chronicle(Upgrades.History, {"Test", "Whole"}, 0, [](IOps& Ops)
				{
					// Gets the part as saved. The part it emits stays a v0 part, earlier steps don't upgrade members that no match of theirs wants.
					FStructId Part = Ops.NameStruct({"Test", "Part"});
					Ops.Add({"OldPart"_Struct(Part, 0)}, {"Part"_Struct(Part, 0)}, &MoveStruct);
					Ops.Bump(1);
				});
				Chronicle(Upgrades.History, {"Test", "Whole"}, 1, [](IOps& Ops)
				{
					// The part is upgraded a step to match, the extraction then takes X before the part's own v1 op
					FMemberList X = Ops.ListSomeMembers(FTypename{"Test", "Part"}, "X"_S32);
					Ops.Add({"Part"_Struct(X, 1)}, {"SeenX"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].S32(); });
					Ops.Bump(2);
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "SeenX")) == 2);

				// What remains of the part was upgraded by its v1 ops and then to its final version
				const FLooseMember& Part = GetLoose(Batch, Batch.Roots[0], "Part");
				CHECK(Part.GetType().InnermostVersion == 2);
				CHECK(GetS32(GetLoose(Batch, Part, "Y")) == 12);
				CHECK(FindLoose(Batch, Part, "X") == nullptr);
			});

			// Test.Sub:	v0 Z + 1, v1 is final
			// Test.Piece:	has one version and a Sub member
			// Test.Keep:	v0 extracts X from Piece, v1 extracts Y from the Sub of Piece as a v0 sub
			// Extracting from the piece in v0 doesn't finish the piece, v1 wants its sub as it was saved
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Sub = Batch.OldTypes.Declare("Test", "Sub", {"Y", "Z"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Piece = Batch.OldTypes.Declare("Test", "Piece", {"X", "Sub"}, {SpecS32, FMemberSpec(Sub.Id)}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Keep = Batch.OldTypes.Declare("Test", "Keep", {"Piece"}, {FMemberSpec(Piece.Id)}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(Sub.MemberNames[0], 2);
				Members.Add(Sub.MemberNames[1], 3);
				FMemberBuilder Middle;
				Middle.Add(Piece.MemberNames[0], 1);
				Middle.AddStruct(Piece.MemberNames[1], Sub.Id, Batch.Build(Members, Sub));
				FMemberBuilder Outer;
				Outer.AddStruct(Keep.MemberNames[0], Piece.Id, Batch.Build(Middle, Piece));
				Batch.Save(Keep.Id, Batch.Build(Outer, Keep));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Sub = Upgrades.NewTypes.Declare("Test", "Sub", {"Y", "Z"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse, NoId, 1);
				const FStructDeclaration& Piece = Upgrades.NewTypes.Declare("Test", "Piece", {"X", "Sub"}, {SpecS32, FMemberSpec(Sub.Id)}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Keep", {"Piece", "X", "Y"}, {FMemberSpec(Piece.Id), SpecS32, SpecS32}, EMemberPresence::AllowSparse, NoId, 1);

				Chronicle(Upgrades.History, {"Test", "Sub"}, 0, [](IOps& Ops)
				{
					Ops.Add({"Z"_S32}, {"Z"_S32}, &Scale<1>);
					Ops.Bump(1);
				});
				Chronicle(Upgrades.History, {"Test", "Keep"}, 0, [](IOps& Ops)
				{
					FMemberList X = Ops.ListSomeMembers(FTypename{"Test", "Piece"}, "X"_S32);
					Ops.Add({"Piece"_Struct(X)}, {"X"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].S32(); });
					Ops.Bump(1);
				});
				Chronicle(Upgrades.History, {"Test", "Keep"}, 1, [](IOps& Ops)
				{
					FMemberList Y = Ops.ListSomeMembers(FTypename{"Test", "Sub"}, "Y"_S32);
					FMemberList Sub = Ops.ListSomeMembers(FTypename{"Test", "Piece"}, "Sub"_Struct(Y, 0));
					Ops.Add({"Piece"_Struct(Sub)}, {"Y"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].StructMembers()[0].S32(); });
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "X")) == 1);
				CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "Y")) == 2);
				const FLooseMember& Sub = GetLoose(Batch, GetLoose(Batch, Batch.Roots[0], "Piece"), "Sub");
				CHECK(Sub.GetType().InnermostVersion == 1);
				CHECK(GetS32(GetLoose(Batch, Sub, "Z")) == 4);
				CHECK(FindLoose(Batch, Sub, "Y") == nullptr);
			});
		}

		SECTION("Chain")
		{
			// Test.Core:	v0 C + 1, v1 C + 10, v2 is final
			// Test.Shell:	extracts A from a v0 core, extracts B from what remains as a v1 core and injects Extra into that as D
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Core = Batch.OldTypes.Declare("Test", "Core", {"A", "B", "C"}, {SpecS32, SpecS32, SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Shell = Batch.OldTypes.Declare("Test", "Shell", {"Core", "Extra"}, {FMemberSpec(Core.Id), SpecS32}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(Core.MemberNames[0], 1);
				Members.Add(Core.MemberNames[1], 2);
				Members.Add(Core.MemberNames[2], 3);
				FMemberBuilder Outer;
				Outer.AddStruct(Shell.MemberNames[0], Core.Id, Batch.Build(Members, Core));
				Outer.Add(Shell.MemberNames[1], 4);
				Batch.Save(Shell.Id, Batch.Build(Outer, Shell));

				// Without a saved core the injection creates a v1 core
				Outer.Add(Shell.MemberNames[1], 5);
				Batch.Save(Shell.Id, Batch.Build(Outer, Shell));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Core = Upgrades.NewTypes.Declare("Test", "Core", {"C", "D"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse, NoId, 2);
				Upgrades.NewTypes.Declare("Test", "Shell", {"Core", "A", "B"}, {FMemberSpec(Core.Id), SpecS32, SpecS32}, EMemberPresence::AllowSparse);

				Chronicle(Upgrades.History, {"Test", "Core"}, 0, [](IOps& Ops)
				{
					Ops.Add({"C"_S32}, {"C"_S32}, &Scale<1>);
					Ops.Bump(1);
				});
				Chronicle(Upgrades.History, {"Test", "Core"}, 1, [](IOps& Ops)
				{
					Ops.Add({"C"_S32}, {"C"_S32}, &Scale<10>);
					Ops.Bump(2);
				});
				Chronicle(Upgrades.History, {"Test", "Shell"}, 0, [](IOps& Ops)
				{
					FStructId Core = Ops.NameStruct({"Test", "Core"});
					FMemberList A = Ops.ListSomeMembers(Core, "A"_S32);
					FMemberList B = Ops.ListSomeMembers(Core, "B"_S32);
					FMemberList D = Ops.ListSomeMembers(Core, "D"_S32);
					Ops.Add({"Core"_Struct(A, 0)}, {"A"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].S32(); });
					Ops.Add({"Core"_Struct(B, 1)}, {"B"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].S32(); });
					Ops.Add({"Extra"_S32}, {"Core"_Struct(D, 1)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].S32() = In[0].S32(); });
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 2);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "A")) == 1);
				CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "B")) == 2);
				const FLooseMember& Core = GetLoose(Batch, Batch.Roots[0], "Core");
				CHECK(Core.GetType().InnermostVersion == 2);
				CHECK(GetS32(GetLoose(Batch, Core, "C")) == 14);
				CHECK(GetS32(GetLoose(Batch, Core, "D")) == 4);

				CHECK(Batch.Roots[1].Fixed);
				const FLooseMember& Created = GetLoose(Batch, Batch.Roots[1], "Core");
				CHECK(Created.GetType().InnermostVersion == 2);
				CHECK(GetS32(GetLoose(Batch, Created, "D")) == 5);
				CHECK(FindLoose(Batch, Created, "C") == nullptr);
			});

			// The v0 core is parked for an op that never runs. When it retires, the extraction of A is settled and D is injected
			// while what remains of the core is still on its way. D must end up in that core instead of in a second one.
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Core = Batch.OldTypes.Declare("Test", "Core", {"A", "B", "C"}, {SpecS32, SpecS32, SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Shell = Batch.OldTypes.Declare("Test", "Shell", {"Core", "Extra"}, {FMemberSpec(Core.Id), SpecS32}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(Core.MemberNames[0], 1);
				Members.Add(Core.MemberNames[2], 3);
				FMemberBuilder Outer;
				Outer.AddStruct(Shell.MemberNames[0], Core.Id, Batch.Build(Members, Core));
				Batch.Save(Shell.Id, Batch.Build(Outer, Shell));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Core = Upgrades.NewTypes.Declare("Test", "Core", {"C", "D", "X"}, {SpecS32, SpecS32, SpecS32}, EMemberPresence::AllowSparse, NoId, 2);
				Upgrades.NewTypes.Declare("Test", "Shell", {"Core", "A"}, {FMemberSpec(Core.Id), SpecS32}, EMemberPresence::AllowSparse);

				Chronicle(Upgrades.History, {"Test", "Core"}, 0, [](IOps& Ops)
				{
					Ops.Add({"C"_S32}, {"C"_S32}, &Scale<1>);
					Ops.Bump(1);
				});
				Chronicle(Upgrades.History, {"Test", "Core"}, 1, [](IOps& Ops)
				{
					Ops.Add({"C"_S32}, {"C"_S32}, &Scale<10>);
					Ops.Bump(2);
				});
				Chronicle(Upgrades.History, {"Test", "Shell"}, 0, [](IOps& Ops)
				{
					FStructId Core = Ops.NameStruct({"Test", "Core"});
					FMemberList X = Ops.ListSomeMembers(Core, "X"_S32);
					FMemberList AB = Ops.ListSomeMembers(Core, "A"_S32, ~"B"_S32);
					FMemberList D = Ops.ListSomeMembers(Core, "D"_S32);
					Ops.Add({"Extra"_S32}, {"Core"_Struct(X, 0)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].S32() = In[0].S32(); });
					Ops.Add({"Core"_Struct(AB, 0)}, {"A"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].S32(); });
					Ops.Add({"A"_S32}, {"Core"_Struct(D, 1)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].S32() = In[0].S32(); });
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				const FLooseMember& Core = GetLoose(Batch, Batch.Roots[0], "Core");
				CHECK(Core.GetType().InnermostVersion == 2);
				CHECK(GetS32(GetLoose(Batch, Core, "C")) == 14);
				CHECK(GetS32(GetLoose(Batch, Core, "D")) == 1);
			});

			// Test.Part:	v0 bumps, v1 is final
			// Test.Shell:	v0 builds its Part as a v1 part from Seed and moves it to Result. Other ops write Early and Late into the Part
			//				as a v0 part, all of which the last op takes. v1 is final.
			// Only Seed is saved. Nothing can remain of a v0 part, so the v1 part doesn't wait for the op that could still write Late.
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Part = Batch.OldTypes.Declare("Test", "Part", {"X", "Y"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Shell = Batch.OldTypes.Declare("Test", "Shell", {"Part", "Seed", "Early", "Late"}, {FMemberSpec(Part.Id), SpecS32, SpecS32, SpecS32}, EMemberPresence::AllowSparse);

				FMemberBuilder Outer;
				Outer.Add(Shell.MemberNames[1], 7);
				Batch.Save(Shell.Id, Batch.Build(Outer, Shell));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Part = Upgrades.NewTypes.Declare("Test", "Part", {"V"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 1);
				Upgrades.NewTypes.Declare("Test", "Shell", {"Result"}, {FMemberSpec(Part.Id)}, EMemberPresence::AllowSparse, NoId, 1);

				Chronicle(Upgrades.History, {"Test", "Part"}, 0, [](IOps& Ops) { Ops.Bump(1); });
				Chronicle(Upgrades.History, {"Test", "Shell"}, 0, [](IOps& Ops)
				{
					FStructId Part = Ops.NameStruct({"Test", "Part"});
					FMemberList X = Ops.ListSomeMembers(Part, "X"_S32);
					FMemberList Y = Ops.ListSomeMembers(Part, "Y"_S32);
					FMemberList V = Ops.ListSomeMembers(Part, "V"_S32);
					FMemberList XY = Ops.ListMembers(Part, "X"_S32, "Y"_S32);
					Ops.Add({"Early"_S32}, {"Part"_Struct(X, 0)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].S32() = In[0].S32(); });
					Ops.Add({"Seed"_S32}, {"Part"_Struct(V, 1)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].S32() = In[0].S32(); });
					Ops.Add({"Part"_Struct(Part, 1)}, {"Result"_Struct(Part, 1)}, &MoveStruct);
					Ops.Add({"Late"_S32}, {"Part"_Struct(Y, 0)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].S32() = In[0].S32(); });
					Ops.Add({"Part"_Struct(XY, 0)}, {}, [](FIns In, FOuts Out, FContext) {});
					Ops.Bump(1);
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(GetS32(GetLoose(Batch, GetLoose(Batch, Batch.Roots[0], "Result"), "V")) == 7);
			});
		}

		SECTION("Replaced")
		{
			// Test.Bolt:	v0 X + 1, v1 is final
			// Test.Nut:	one version, builds its Bolt as a v1 bolt from Seed
			// Test.Rig:	one version, injects its Spare, a v0 bolt, into its Nut as Bolt
			// The injected bolt replaces the one that the nut built, although that is at a later version
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Bolt = Batch.OldTypes.Declare("Test", "Bolt", {"X"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Nut = Batch.OldTypes.Declare("Test", "Nut", {"Seed"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Rig = Batch.OldTypes.Declare("Test", "Rig", {"Nut", "Spare"}, {FMemberSpec(Nut.Id), FMemberSpec(Bolt.Id)}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(Nut.MemberNames[0], 10);
				FMemberBuilder Outer;
				Outer.AddStruct(Rig.MemberNames[0], Nut.Id, Batch.Build(Members, Nut));
				Members.Add(Bolt.MemberNames[0], 5);
				Outer.AddStruct(Rig.MemberNames[1], Bolt.Id, Batch.Build(Members, Bolt));
				Batch.Save(Rig.Id, Batch.Build(Outer, Rig));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Bolt = Upgrades.NewTypes.Declare("Test", "Bolt", {"X"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 1);
				const FStructDeclaration& Nut = Upgrades.NewTypes.Declare("Test", "Nut", {"Bolt"}, {FMemberSpec(Bolt.Id)}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Rig", {"Nut"}, {FMemberSpec(Nut.Id)}, EMemberPresence::AllowSparse);

				Chronicle(Upgrades.History, {"Test", "Bolt"}, 0, [](IOps& Ops)
				{
					Ops.Add({"X"_S32}, {"X"_S32}, &Scale<1>);
					Ops.Bump(1);
				});
				Chronicle(Upgrades.History, {"Test", "Nut"}, 0, [](IOps& Ops)
				{
					FMemberList X = Ops.ListMembers(FTypename{"Test", "Bolt"}, "X"_S32);
					Ops.Add({"Seed"_S32}, {"Bolt"_Struct(X, 1)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].S32() = In[0].S32(); });
				});
				Chronicle(Upgrades.History, {"Test", "Rig"}, 0, [](IOps& Ops)
				{
					FStructId Bolt = Ops.NameStruct({"Test", "Bolt"});
					FMemberList NutBolt = Ops.ListSomeMembers(FTypename{"Test", "Nut"}, "Bolt"_Struct(Bolt, 0));
					Ops.Add({"Spare"_Struct(Bolt, 0)}, {"Nut"_Struct(NutBolt)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].Struct() = In[0].Struct(); });
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				const FLooseMember& Bolt = GetLoose(Batch, GetLoose(Batch, Batch.Roots[0], "Nut"), "Bolt");
				CHECK(Bolt.GetType().InnermostVersion == 1);
				CHECK(GetS32(GetLoose(Batch, Bolt, "X")) == 6);
			});

			// Test.Tee:	v0 V + 1, v1 is final
			// Test.Ess:	one version, moves its X to Held as a v1 tee
			// Test.Oh:		one version, extracts Held from its Ess and then injects its Spare into the Ess as X, both as v1 tees
			// The saved X is a v0 tee. It is upgraded for the op of Ess, which comes before the mark, instead of being replaced right away.
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Tee = Batch.OldTypes.Declare("Test", "Tee", {"V"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Ess = Batch.OldTypes.Declare("Test", "Ess", {"X"}, {FMemberSpec(Tee.Id)}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Oh = Batch.OldTypes.Declare("Test", "Oh", {"Ess", "Spare"}, {FMemberSpec(Ess.Id), FMemberSpec(Tee.Id)}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(Tee.MemberNames[0], 1);
				FMemberBuilder Middle;
				Middle.AddStruct(Ess.MemberNames[0], Tee.Id, Batch.Build(Members, Tee));
				FMemberBuilder Outer;
				Outer.AddStruct(Oh.MemberNames[0], Ess.Id, Batch.Build(Middle, Ess));
				Members.Add(Tee.MemberNames[0], 5);
				Outer.AddStruct(Oh.MemberNames[1], Tee.Id, Batch.Build(Members, Tee));
				Batch.Save(Oh.Id, Batch.Build(Outer, Oh));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Tee = Upgrades.NewTypes.Declare("Test", "Tee", {"V"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 1);
				const FStructDeclaration& Ess = Upgrades.NewTypes.Declare("Test", "Ess", {"X", "Held"}, {FMemberSpec(Tee.Id), FMemberSpec(Tee.Id)}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Oh", {"Ess", "Got"}, {FMemberSpec(Ess.Id), FMemberSpec(Tee.Id)}, EMemberPresence::AllowSparse);

				Chronicle(Upgrades.History, {"Test", "Tee"}, 0, [](IOps& Ops)
				{
					Ops.Add({"V"_S32}, {"V"_S32}, &Scale<1>);
					Ops.Bump(1);
				});
				Chronicle(Upgrades.History, {"Test", "Ess"}, 0, [](IOps& Ops)
				{
					FStructId Tee = Ops.NameStruct({"Test", "Tee"});
					Ops.Add({"X"_Struct(Tee, 1)}, {"Held"_Struct(Tee, 1)}, &MoveStruct);
				});
				Chronicle(Upgrades.History, {"Test", "Oh"}, 0, [](IOps& Ops)
				{
					FStructId Tee = Ops.NameStruct({"Test", "Tee"});
					FMemberList Held = Ops.ListSomeMembers(FTypename{"Test", "Ess"}, "Held"_Struct(Tee, 1));
					FMemberList X = Ops.ListSomeMembers(FTypename{"Test", "Ess"}, "X"_Struct(Tee, 1));
					Ops.Add({"Ess"_Struct(Held)}, {"Got"_Struct(Tee, 1)}, [](FIns In, FOuts Out, FContext) { Out[0].Struct() = In[0].StructMembers()[0].Struct(); });
					Ops.Add({"Spare"_Struct(Tee, 1)}, {"Ess"_Struct(X)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].Struct() = In[0].Struct(); });
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(GetS32(GetLoose(Batch, GetLoose(Batch, Batch.Roots[0], "Got"), "V")) == 2);
				const FLooseMember& Ess = GetLoose(Batch, Batch.Roots[0], "Ess");
				CHECK(GetS32(GetLoose(Batch, GetLoose(Batch, Ess, "X"), "V")) == 6);
				CHECK(FindLoose(Batch, Ess, "Held") == nullptr);
			});
	
			// Test.Tee:	v0 V + 1, v1 is final
			// Test.Ess:	one version without ops
			// Test.Oh:		v0 injects its Spare into the Ess as X, as a v1 tee, and bumps. v1 is final.
			// Nothing in v0 finishes the saved X, a v0 tee. It is upgraded since the injection replaces a v1 tee.
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Tee = Batch.OldTypes.Declare("Test", "Tee", {"V"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Ess = Batch.OldTypes.Declare("Test", "Ess", {"X"}, {FMemberSpec(Tee.Id)}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Oh = Batch.OldTypes.Declare("Test", "Oh", {"Ess", "Spare"}, {FMemberSpec(Ess.Id), FMemberSpec(Tee.Id)}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(Tee.MemberNames[0], 1);
				FMemberBuilder Middle;
				Middle.AddStruct(Ess.MemberNames[0], Tee.Id, Batch.Build(Members, Tee));
				FMemberBuilder Outer;
				Outer.AddStruct(Oh.MemberNames[0], Ess.Id, Batch.Build(Middle, Ess));
				Members.Add(Tee.MemberNames[0], 5);
				Outer.AddStruct(Oh.MemberNames[1], Tee.Id, Batch.Build(Members, Tee));
				Batch.Save(Oh.Id, Batch.Build(Outer, Oh));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Tee = Upgrades.NewTypes.Declare("Test", "Tee", {"V"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 1);
				const FStructDeclaration& Ess = Upgrades.NewTypes.Declare("Test", "Ess", {"X"}, {FMemberSpec(Tee.Id)}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Oh", {"Ess"}, {FMemberSpec(Ess.Id)}, EMemberPresence::AllowSparse, NoId, 1);

				Chronicle(Upgrades.History, {"Test", "Tee"}, 0, [](IOps& Ops)
				{
					Ops.Add({"V"_S32}, {"V"_S32}, &Scale<1>);
					Ops.Bump(1);
				});
				Chronicle(Upgrades.History, {"Test", "Oh"}, 0, [](IOps& Ops)
				{
					FStructId Tee = Ops.NameStruct({"Test", "Tee"});
					FMemberList X = Ops.ListSomeMembers(FTypename{"Test", "Ess"}, "X"_Struct(Tee, 1));
					Ops.Add({"Spare"_Struct(Tee, 1)}, {"Ess"_Struct(X)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].Struct() = In[0].Struct(); });
					Ops.Bump(1);
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(GetS32(GetLoose(Batch, GetLoose(Batch, GetLoose(Batch, Batch.Roots[0], "Ess"), "X"), "V")) == 6);
			});

			// Test.Tee:	v0 V + 1, v1 is final
			// Test.OldTee:	moves W to V and is renamed to a v1 tee
			// Test.Ess:	one version without ops
			// Test.Oh:		v0 builds Spare, a v0 tee, from its Seed, injects it into the Ess as X and bumps. v1 is final.
			// The saved X is an old tee, which is no stage of a v0 tee but becomes a later one. It is upgraded and replaced.
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& OldTee = Batch.OldTypes.Declare("Test", "OldTee", {"W"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Ess = Batch.OldTypes.Declare("Test", "Ess", {"X"}, {FMemberSpec(OldTee.Id)}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Oh = Batch.OldTypes.Declare("Test", "Oh", {"Ess", "Seed"}, {FMemberSpec(Ess.Id), SpecS32}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(OldTee.MemberNames[0], 1);
				FMemberBuilder Middle;
				Middle.AddStruct(Ess.MemberNames[0], OldTee.Id, Batch.Build(Members, OldTee));
				FMemberBuilder Outer;
				Outer.AddStruct(Oh.MemberNames[0], Ess.Id, Batch.Build(Middle, Ess));
				Outer.Add(Oh.MemberNames[1], 5);
				Batch.Save(Oh.Id, Batch.Build(Outer, Oh));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Tee = Upgrades.NewTypes.Declare("Test", "Tee", {"V"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 1);
				const FStructDeclaration& Ess = Upgrades.NewTypes.Declare("Test", "Ess", {"X"}, {FMemberSpec(Tee.Id)}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Oh", {"Ess"}, {FMemberSpec(Ess.Id)}, EMemberPresence::AllowSparse, NoId, 1);

				Chronicle(Upgrades.History, {"Test", "Tee"}, 0, [](IOps& Ops)
				{
					Ops.Add({"V"_S32}, {"V"_S32}, &Scale<1>);
					Ops.Bump(1);
				});
				Chronicle(Upgrades.History, {"Test", "OldTee"}, 0, [](IOps& Ops)
				{
					Ops.Add({"W"_S32}, {"V"_S32}, &Scale<0>);
					Ops.Rename({"Test", "Tee"}, 1);
				});
				Chronicle(Upgrades.History, {"Test", "Oh"}, 0, [](IOps& Ops)
				{
					FStructId Tee = Ops.NameStruct({"Test", "Tee"});
					FMemberList V = Ops.ListMembers(Tee, "V"_S32);
					FMemberList X = Ops.ListSomeMembers(FTypename{"Test", "Ess"}, "X"_Struct(Tee, 0));
					Ops.Add({"Seed"_S32}, {"Spare"_Struct(V, 0)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].S32() = In[0].S32(); });
					Ops.Add({"Spare"_Struct(Tee, 0)}, {"Ess"_Struct(X)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].Struct() = In[0].Struct(); });
					Ops.Bump(1);
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				const FLooseMember& X = GetLoose(Batch, GetLoose(Batch, Batch.Roots[0], "Ess"), "X");
				CHECK(X.GetType().InnermostVersion == 1);
				CHECK(GetS32(GetLoose(Batch, X, "V")) == 6);
			});
		}

		SECTION("Layers")
		{
			// Test.Sub:	v0 bumps, v1 is final
			// Test.Inner:	one version, takes all of its Sub as a v0 sub and sets Sum to its B
			// Test.Middle:	one version, extracts the Sub of its Inner whole as a v1 sub and keeps it as Got
			// Test.Outer:	one version, extracts Got from its Middle as Kept and writes B into the Sub of the Inner of its Middle as a v0 sub
			// The outer op waits for the op of the middle. It writes into an earlier type than the one that op took, which creates a new sub.
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Sub = Batch.OldTypes.Declare("Test", "Sub", {"C"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 1);
				const FStructDeclaration& Inner = Batch.OldTypes.Declare("Test", "Inner", {"Sub"}, {FMemberSpec(Sub.Id)}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Middle = Batch.OldTypes.Declare("Test", "Middle", {"Inner"}, {FMemberSpec(Inner.Id)}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Outer = Batch.OldTypes.Declare("Test", "Outer", {"Middle", "Old"}, {FMemberSpec(Middle.Id), SpecS32}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(Sub.MemberNames[0], 5);
				FMemberBuilder InnerMembers;
				InnerMembers.AddStruct(Inner.MemberNames[0], Sub.Id, Batch.Build(Members, Sub));
				FMemberBuilder MiddleMembers;
				MiddleMembers.AddStruct(Middle.MemberNames[0], Inner.Id, Batch.Build(InnerMembers, Inner));
				FMemberBuilder OuterMembers;
				OuterMembers.AddStruct(Outer.MemberNames[0], Middle.Id, Batch.Build(MiddleMembers, Middle));
				OuterMembers.Add(Outer.MemberNames[1], 7);
				Batch.Save(Outer.Id, Batch.Build(OuterMembers, Outer));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Sub = Upgrades.NewTypes.Declare("Test", "Sub", {"C"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 1);
				const FStructDeclaration& Inner = Upgrades.NewTypes.Declare("Test", "Inner", {"Sum", "Sub"}, {SpecS32, FMemberSpec(Sub.Id)}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Middle = Upgrades.NewTypes.Declare("Test", "Middle", {"Inner", "Got"}, {FMemberSpec(Inner.Id), FMemberSpec(Sub.Id)}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Outer", {"Middle", "Kept"}, {FMemberSpec(Middle.Id), FMemberSpec(Sub.Id)}, EMemberPresence::AllowSparse);

				Chronicle(Upgrades.History, {"Test", "Sub"}, 0, [](IOps& Ops) { Ops.Bump(1); });
				Chronicle(Upgrades.History, {"Test", "Inner"}, 0, [](IOps& Ops)
				{
					FMemberList B = Ops.ListMembers(FTypename{"Test", "Sub"}, "B"_S32);
					Ops.Add({"Sub"_Struct(B, 0)}, {"Sum"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].S32(); });
				});
				Chronicle(Upgrades.History, {"Test", "Middle"}, 0, [](IOps& Ops)
				{
					FStructId Sub = Ops.NameStruct({"Test", "Sub"});
					FMemberList Whole = Ops.ListSomeMembers(FTypename{"Test", "Inner"}, "Sub"_Struct(Sub, 1));
					Ops.Add({"Inner"_Struct(Whole)}, {"Got"_Struct(Sub, 1)}, [](FIns In, FOuts Out, FContext) { Out[0].Struct() = In[0].StructMembers()[0].Struct(); });
				});
				Chronicle(Upgrades.History, {"Test", "Outer"}, 0, [](IOps& Ops)
				{
					FStructId Sub = Ops.NameStruct({"Test", "Sub"});
					FMemberList B = Ops.ListSomeMembers(Sub, "B"_S32);
					FMemberList InnerSub = Ops.ListSomeMembers(FTypename{"Test", "Inner"}, "Sub"_Struct(B, 0));
					FMemberList Got = Ops.ListSomeMembers(FTypename{"Test", "Middle"}, "Got"_Struct(Sub, 1));
					FMemberList MiddleInner = Ops.ListSomeMembers(FTypename{"Test", "Middle"}, "Inner"_Struct(InnerSub));
					Ops.Add({"Middle"_Struct(Got), "Old"_S32}, {"Middle"_Struct(MiddleInner), "Kept"_Struct(Sub, 1)}, [](FIns In, FOuts Out, FContext)
					{
						Out[0].StructMembers()[0].StructMembers()[0].StructMembers()[0].S32() = In[1].S32();
						Out[1].Struct() = In[0].StructMembers()[0].Struct();
					});
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				// The saved sub needs no upgrade and stays saved
				CHECK(GetLoose(Batch, Batch.Roots[0], "Kept").GetValue().Meta.InnermostSchema);
				const FLooseMember& Middle = GetLoose(Batch, Batch.Roots[0], "Middle");
				CHECK(FindLoose(Batch, Middle, "Got") == nullptr);
				const FLooseMember& Inner = GetLoose(Batch, Middle, "Inner");
				CHECK(GetS32(GetLoose(Batch, Inner, "Sum")) == 7);
				CHECK(FindLoose(Batch, Inner, "Sub") == nullptr);
			});
		}

		SECTION("Nested")
		{
			// Test.Part:	v0 bumps, v1 is final
			// Test.Middle:	one version without ops
			// Test.Outer:	v0 extracts A from the Part of its Middle as a v0 part, writes Seed into it as C, extracts B from what remains
			//				as a v1 part and bumps. v1 is final.
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Part = Batch.OldTypes.Declare("Test", "Part", {"A", "B"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Middle = Batch.OldTypes.Declare("Test", "Middle", {"Part"}, {FMemberSpec(Part.Id)}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Outer = Batch.OldTypes.Declare("Test", "Outer", {"Middle", "Seed"}, {FMemberSpec(Middle.Id), SpecS32}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(Part.MemberNames[0], 1);
				Members.Add(Part.MemberNames[1], 2);
				FMemberBuilder MiddleMembers;
				MiddleMembers.AddStruct(Middle.MemberNames[0], Part.Id, Batch.Build(Members, Part));
				FMemberBuilder OuterMembers;
				OuterMembers.AddStruct(Outer.MemberNames[0], Middle.Id, Batch.Build(MiddleMembers, Middle));
				OuterMembers.Add(Outer.MemberNames[1], 9);
				Batch.Save(Outer.Id, Batch.Build(OuterMembers, Outer));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Part = Upgrades.NewTypes.Declare("Test", "Part", {"C"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 1);
				const FStructDeclaration& Middle = Upgrades.NewTypes.Declare("Test", "Middle", {"Part"}, {FMemberSpec(Part.Id)}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Outer", {"Middle", "GotA", "GotB"}, {FMemberSpec(Middle.Id), SpecS32, SpecS32}, EMemberPresence::AllowSparse, NoId, 1);

				Chronicle(Upgrades.History, {"Test", "Part"}, 0, [](IOps& Ops) { Ops.Bump(1); });
				Chronicle(Upgrades.History, {"Test", "Outer"}, 0, [](IOps& Ops)
				{
					FStructId Part = Ops.NameStruct({"Test", "Part"});
					FMemberList A = Ops.ListSomeMembers(Part, "A"_S32);
					FMemberList B = Ops.ListSomeMembers(Part, "B"_S32);
					FMemberList C = Ops.ListSomeMembers(Part, "C"_S32);
					FMemberList MiddleA = Ops.ListSomeMembers(FTypename{"Test", "Middle"}, "Part"_Struct(A, 0));
					FMemberList MiddleB = Ops.ListSomeMembers(FTypename{"Test", "Middle"}, "Part"_Struct(B, 1));
					FMemberList MiddleC = Ops.ListSomeMembers(FTypename{"Test", "Middle"}, "Part"_Struct(C, 0));
					Ops.Add({"Middle"_Struct(MiddleA)}, {"GotA"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].StructMembers()[0].S32(); });
					Ops.Add({"Seed"_S32}, {"Middle"_Struct(MiddleC)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].StructMembers()[0].S32() = In[0].S32(); });
					Ops.Add({"Middle"_Struct(MiddleB)}, {"GotB"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].StructMembers()[0].S32(); });
					Ops.Bump(1);
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "GotA")) == 1);
				CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "GotB")) == 2);
				const FLooseMember& Part = GetLoose(Batch, GetLoose(Batch, Batch.Roots[0], "Middle"), "Part");
				CHECK(Part.GetType().InnermostVersion == 1);
				CHECK(GetS32(GetLoose(Batch, Part, "C")) == 9);
			});
		}

		SECTION("Emitted")
		{
			// An op emits an earlier version of a struct whose saved version matches its declaration.
			// The ops of that earlier version extract from a saved struct that also matches.
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Leaf = Batch.OldTypes.Declare("Test", "Leaf", {"X"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Widget = Batch.OldTypes.Declare("Test", "Widget", {"W"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 1);
				const FStructDeclaration& Maker = Batch.OldTypes.Declare("Test", "Maker", {"Leaf"}, {FMemberSpec(Leaf.Id)}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(Widget.MemberNames[0], 9);
				Batch.Save(Widget.Id, Batch.Build(Members, Widget));

				Members.Add(Leaf.MemberNames[0], 7);
				FMemberBuilder Outer;
				Outer.AddStruct(Maker.MemberNames[0], Leaf.Id, Batch.Build(Members, Leaf));
				Batch.Save(Maker.Id, Batch.Build(Outer, Maker));
			},
			[](FTestUpgrades Upgrades)
			{
				Upgrades.NewTypes.Declare("Test", "Leaf", {"X"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Widget = Upgrades.NewTypes.Declare("Test", "Widget", {"W"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 1);
				Upgrades.NewTypes.Declare("Test", "Maker", {"Made"}, {FMemberSpec(Widget.Id)}, EMemberPresence::AllowSparse);

				Chronicle(Upgrades.History, {"Test", "Widget"}, 0, [](IOps& Ops)
				{
					FMemberList X = Ops.ListMembers(FTypename{"Test", "Leaf"}, "X"_S32);
					Ops.Add({"Leaf"_Struct(X)}, {"W"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].S32(); });
					Ops.Bump(1);
				});
				Chronicle(Upgrades.History, {"Test", "Maker"}, 0, [](IOps& Ops)
				{
					FStructId Leaf = Ops.NameStruct({"Test", "Leaf"});
					FMemberList OldWidget = Ops.ListMembers(FTypename{"Test", "Widget"}, "Leaf"_Struct(Leaf));
					Ops.Add({"Leaf"_Struct(Leaf)}, {"Made"_Struct(OldWidget, 0)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].Struct() = In[0].Struct(); });
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 2);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(Batch.Roots[1].Fixed);
				const FLooseMember& Made = GetLoose(Batch, Batch.Roots[1], "Made");
				CHECK(Made.GetType().InnermostVersion == 1);
				CHECK(GetS32(GetLoose(Batch, Made, "W")) == 7);
			});

			// Test.Part:	v0 moves X to Y and bumps, v1 is final
			// Test.Maker:	one version, builds a Box from Seed whose Part is a v0 part, listing the members of both
			// The part inside the built box is upgraded like any other v0 part
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Maker = Batch.OldTypes.Declare("Test", "Maker", {"Seed"}, {SpecS32}, EMemberPresence::AllowSparse);
				FMemberBuilder Members;
				Members.Add(Maker.MemberNames[0], 7);
				Batch.Save(Maker.Id, Batch.Build(Members, Maker));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Part = Upgrades.NewTypes.Declare("Test", "Part", {"Y"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 1);
				const FStructDeclaration& Box = Upgrades.NewTypes.Declare("Test", "Box", {"Part"}, {FMemberSpec(Part.Id)}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Maker", {"Box"}, {FMemberSpec(Box.Id)}, EMemberPresence::AllowSparse);

				Chronicle(Upgrades.History, {"Test", "Part"}, 0, [](IOps& Ops)
				{
					Ops.Add({"X"_S32}, {"Y"_S32}, &Scale<0>);
					Ops.Bump(1);
				});
				Chronicle(Upgrades.History, {"Test", "Maker"}, 0, [](IOps& Ops)
				{
					FMemberList X = Ops.ListMembers(FTypename{"Test", "Part"}, "X"_S32);
					FMemberList BoxPart = Ops.ListMembers(FTypename{"Test", "Box"}, "Part"_Struct(X, 0));
					Ops.Add({"Seed"_S32}, {"Box"_Struct(BoxPart)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].StructMembers()[0].S32() = In[0].S32(); });
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				const FLooseMember& Part = GetLoose(Batch, GetLoose(Batch, Batch.Roots[0], "Box"), "Part");
				CHECK(Part.GetType().InnermostVersion == 1);
				CHECK(GetS32(GetLoose(Batch, Part, "Y")) == 7);
			});
		}
	}

	SECTION("Incomplete")
	{
		// Test.Pair requires both its members. The ops of Test.Owner write Seed into a new Temp as A and move Temp whole to Result.
		// The result is found to lack B before it is fastened.
		RunUntyped([](FBatchWriter& Batch)
		{
			const FStructDeclaration& Owner = Batch.OldTypes.Declare("Test", "Owner", {"Seed"}, {SpecS32}, EMemberPresence::AllowSparse);
			FMemberBuilder Members;
			Members.Add(Owner.MemberNames[0], 7);
			Batch.Save(Owner.Id, Batch.Build(Members, Owner));
		},
		[](FTestUpgrades Upgrades)
		{
			const FStructDeclaration& Pair = Upgrades.NewTypes.Declare("Test", "Pair", {"A", "B"}, {SpecS32, SpecS32}, EMemberPresence::RequireAll);
			Upgrades.NewTypes.Declare("Test", "Owner", {"Result"}, {FMemberSpec(Pair.Id)}, EMemberPresence::AllowSparse);

			Chronicle(Upgrades.History, {"Test", "Owner"}, 0, [](IOps& Ops)
			{
				FStructId Pair = Ops.NameStruct({"Test", "Pair"});
				FMemberList A = Ops.ListSomeMembers(Pair, "A"_S32);
				Ops.Add({"Seed"_S32}, {"Temp"_Struct(A)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].S32() = In[0].S32(); });
				Ops.Add({"Temp"_Struct(Pair)}, {"Result"_Struct(Pair)}, &MoveStruct);
			});
		},
		[](FUpgradedBatch Batch)
		{
			REQUIRE(Batch.Roots.Num() == 1);
			CHECK(Batch.Roots[0].Fixed == nullptr);
			CHECK(Batch.Roots[0].Mismatch == EMismatch::Inners);
			const FLooseMember& Result = GetLoose(Batch, Batch.Roots[0], "Result");
			CHECK(GetMismatch(Result) == EMismatch::Inners);
			CHECK(GetS32(GetLoose(Batch, Result, "A")) == 7);
			CHECK(GetMismatch(GetLoose(Batch, Result, "B")) == EMismatch::Missing);
		});

		// The same goes for the structs of a range. Saved pairs are upgraded but still lack B, and an op makes ranges that it doesn't fill.
		// A range can't have a struct that isn't there, neither when it's fastened nor when an op lists the members of its structs.
		RunUntyped([](FBatchWriter& Batch)
		{
			const FStructDeclaration& Pair = Batch.OldTypes.Declare("Test", "Pair", {"A"}, {SpecS32}, EMemberPresence::AllowSparse);
			const FStructDeclaration& Owner = Batch.OldTypes.Declare("Test", "Owner", {"Pairs", "Seed"}, {FMemberSpec(ESizeType::S32, FMemberSpec(Pair.Id)), SpecS32}, EMemberPresence::AllowSparse);
			for (int32 Seed : {2, 0, -2})
			{
				const int32 Num = FMath::Max(Seed, 0);
				FStructRangeBuilder Pairs(Num);
				for (int32 Idx = 0; Idx < Num; ++Idx)
				{
					Pairs[Idx].Add(Pair.MemberNames[0], Idx + 1);
				}
				FMemberBuilder Members;
				Members.AddRange(Owner.MemberNames[0], Batch.BuildRange(Pairs, Pair));
				Members.Add(Owner.MemberNames[1], Seed);
				Batch.Save(Owner.Id, Batch.Build(Members, Owner));
			}
		},
		[](FTestUpgrades Upgrades)
		{
			const FStructDeclaration& Pair = Upgrades.NewTypes.Declare("Test", "Pair", {"A", "B"}, {SpecS32, SpecS32}, EMemberPresence::RequireAll, NoId, 1);
			const FMemberSpec Pairs(ESizeType::S32, FMemberSpec(Pair.Id));
			Upgrades.NewTypes.Declare("Test", "Owner", {"Pairs", "Made", "Sum"}, {Pairs, Pairs, SpecS32}, EMemberPresence::AllowSparse);

			Chronicle(Upgrades.History, {"Test", "Pair"}, 0, [](IOps& Ops) { Ops.Bump(1); });
			Chronicle(Upgrades.History, {"Test", "Owner"}, 0, [](IOps& Ops)
			{
				FStructId Pair = Ops.NameStruct({"Test", "Pair"});
				Ops.Add({"Seed"_S32}, {"Made"_Structs(Pair), "Temp"_Structs(Pair)}, [](FIns In, FOuts Out, FContext Ctx)
				{
					Out[0].Structs().New(FMath::Max(In[0].S32(), 0), Ctx);
					Out[1].Structs().New(FMath::Max(-In[0].S32(), 0), Ctx);
				});
				FMemberList A = Ops.ListMembers(Pair, "A"_S32);
				Ops.Add({"Temp"_Structs(A)}, {"Sum"_S32}, [](FIns In, FOuts Out, FContext)
				{
					int32 Sum = 0;
					for (FInMembers Item : In[0].StructsMembers(1).Items())
					{
						Sum += Item[0].S32();
					}
					Out[0].S32() = Sum;
				});
			});
		},
		[](FUpgradedBatch Batch)
		{
			REQUIRE(Batch.Roots.Num() == 3);
			CHECK(Batch.Roots[0].Fixed == nullptr);
			CHECK(Batch.Roots[0].Mismatch == EMismatch::Inners);
			const FLooseValue Pairs = GetLoose(Batch, Batch.Roots[0], "Pairs").GetValue();
			CHECK(Pairs.Meta.Mismatch == EMismatch::Inners);
			CHECK(Pairs.Data.Range.Structs.Loose[1].Meta.Mismatch == EMismatch::Inners);
			const FLooseValue Made = GetLoose(Batch, Batch.Roots[0], "Made").GetValue();
			CHECK(Made.Meta.Mismatch == EMismatch::Inners);
			CHECK(Made.Data.Range.Structs.Loose[1].Meta.Mismatch == EMismatch::Missing);

			// Ranges without structs lack nothing
			CHECK(Batch.Roots[1].Fixed);
			CHECK(GetLoose(Batch, Batch.Roots[1], "Pairs").GetValue().Meta.Num == 0);
			CHECK(GetLoose(Batch, Batch.Roots[1], "Made").GetValue().Meta.Num == 0);
			CHECK(GetS32(GetLoose(Batch, Batch.Roots[1], "Sum")) == 0);

			// The second op doesn't get a range with absent structs
			CHECK(Batch.Roots[2].Fixed == nullptr);
			CHECK(Batch.Roots[2].Mismatch == EMismatch::Inners);
			const FLooseValue Temp = GetLoose(Batch, Batch.Roots[2], "Temp").GetValue();
			CHECK(Temp.Meta.Mismatch == EMismatch::Inners);
			CHECK(Temp.Data.Range.Structs.Loose[1].Meta.Mismatch == EMismatch::Missing);
			CHECK(FindLoose(Batch, Batch.Roots[2].Type, TConstArrayView64<FLooseMember>(Batch.Roots[2].Loose), "Sum") == nullptr);
		});
	}

	SECTION("Unset")
	{
		// Test.Shell: one version. Builds its Part by listing its members if Seed is positive and emits a Part without members if Seed is -1.
		// A struct that the op assigned nothing to is not emitted.
		RunUntyped([](FBatchWriter& Batch)
		{
			const FStructDeclaration& Shell = Batch.OldTypes.Declare("Test", "Shell", {"Seed"}, {SpecS32}, EMemberPresence::AllowSparse);
			for (int32 Seed : {7, 0, -1, -2})
			{
				FMemberBuilder Members;
				Members.Add(Shell.MemberNames[0], Seed);
				Batch.Save(Shell.Id, Batch.Build(Members, Shell));
			}
		},
		[](FTestUpgrades Upgrades)
		{
			const FStructDeclaration& Sub = Upgrades.NewTypes.Declare("Test", "Sub", {"W"}, {SpecS32}, EMemberPresence::AllowSparse);
			const FStructDeclaration& Part = Upgrades.NewTypes.Declare("Test", "Part", {"V", "Sub"}, {SpecS32, FMemberSpec(Sub.Id)}, EMemberPresence::AllowSparse);
			Upgrades.NewTypes.Declare("Test", "Shell", {"Part"}, {FMemberSpec(Part.Id)}, EMemberPresence::AllowSparse);

			Chronicle(Upgrades.History, {"Test", "Shell"}, 0, [](IOps& Ops)
			{
				FMemberList W = Ops.ListMembers(FTypename{"Test", "Sub"}, "W"_S32);
				FMemberList V = Ops.ListMembers(FTypename{"Test", "Part"}, "V"_S32, "Sub"_Struct(W));
				Ops.Add({"Seed"_S32}, {~"Part"_Struct(V)}, [](FIns In, FOuts Out, FContext)
				{
					FOutMembers Part = Out[0].StructMembers();
					if (In[0].S32() > 0)
					{
						Part[0].S32() = In[0].S32();
					}
					else if (In[0].S32() == -1)
					{
						Part = EmptyStruct;
					}
					else if (In[0].S32() == -2)
					{
						// Assigning EmptyStruct also drops what was assigned before, also in a struct listed inside
						Part[0].S32() = 5;
						Part[1].StructMembers()[0].S32() = 6;
						Part = EmptyStruct;
					}
				});
			});
		},
		[](FUpgradedBatch Batch)
		{
			REQUIRE(Batch.Roots.Num() == 4);
			CHECK(Batch.Roots[0].Fixed);
			const FLooseMember& Part = GetLoose(Batch, Batch.Roots[0], "Part");
			CHECK(GetS32(GetLoose(Batch, Part, "V")) == 7);
			CHECK(FindLoose(Batch, Part, "Sub") == nullptr);

			CHECK(Batch.Roots[1].Fixed);
			CHECK(FindLoose(Batch, Batch.Roots[1].Type, TConstArrayView64<FLooseMember>(Batch.Roots[1].Loose), "Part") == nullptr);

			CHECK(Batch.Roots[2].Fixed);
			const FLooseMember& Empty = GetLoose(Batch, Batch.Roots[2], "Part");
			CHECK(FindLoose(Batch, Empty, "V") == nullptr);

			CHECK(Batch.Roots[3].Fixed);
			const FLooseMember& Emptied = GetLoose(Batch, Batch.Roots[3], "Part");
			CHECK(FindLoose(Batch, Emptied, "V") == nullptr);
			CHECK(FindLoose(Batch, Emptied, "Sub") == nullptr);
		});
	}

	SECTION("Lines")
	{
		// Test.Line: one version, takes X from the points of its Points and puts them in Xs
		static const auto SaveLine = [](FBatchWriter& Batch, const FStructDeclaration& Point, const FStructDeclaration& Line, const TArray<int32>& Xs, bool bPoints)
		{
			FMemberBuilder Members;
			if (bPoints)
			{
				FStructRangeBuilder Points(Xs.Num());
				for (int32 Idx = 0; Idx < Xs.Num(); ++Idx)
				{
					if (Xs[Idx]) // Else the point is saved without X
					{
						Points[Idx].Add(Point.MemberNames[0], Xs[Idx]);
					}
					Points[Idx].Add(Point.MemberNames[1], 10 * Xs[Idx]);
				}
				Members.AddRange(Line.MemberNames[0], Batch.BuildRange(Points, Point));
			}
			Members.Add(Line.MemberNames[1], 1);
			Batch.Save(Line.Id, Batch.Build(Members, Line));
		};

		RunUntyped([](FBatchWriter& Batch)
		{
			const FStructDeclaration& Point = Batch.OldTypes.Declare("Test", "Point", {"X", "Y"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse);
			const FStructDeclaration& Line = Batch.OldTypes.Declare("Test", "Line", {"Points", "Old"}, {FMemberSpec(ESizeType::S32, FMemberSpec(Point.Id)), SpecS32}, EMemberPresence::AllowSparse);
			SaveLine(Batch, Point, Line, {1, 3}, true);
			SaveLine(Batch, Point, Line, {}, true);		// A range without points
			SaveLine(Batch, Point, Line, {}, false);	// No range
			SaveLine(Batch, Point, Line, {1, 0}, true);	// The second point has no X
		},
		[](FTestUpgrades Upgrades)
		{
			const FStructDeclaration& Point = Upgrades.NewTypes.Declare("Test", "Point", {"Y"}, {SpecS32}, EMemberPresence::AllowSparse);
			Upgrades.NewTypes.Declare("Test", "Line", {"Points", "Xs"}, {FMemberSpec(ESizeType::S32, FMemberSpec(Point.Id)), FMemberSpec(ESizeType::S32, SpecS32)}, EMemberPresence::AllowSparse);

			Chronicle(Upgrades.History, {"Test", "Line"}, 0, [](IOps& Ops)
			{
				FMemberList X = Ops.ListSomeMembers(FTypename{"Test", "Point"}, "X"_S32);
				Ops.Add({"Points"_Structs(X)}, {"Xs"_S32s}, [](FIns In, FOuts Out, FContext Ctx)
				{
					TInItems<FInMembers> Points = In[0].StructsMembers(1).Items();
					TFiller<int32> Xs = Out[0].S32s().New(Points.Num(), Ctx);
					for (FInMembers Point : Points)
					{
						Xs << Point[0].S32();
					}
				});
				Ops.Add({"Old"_S32}, {}, [](FIns, FOuts, FContext) {});
			});
		},
		[](FUpgradedBatch Batch)
		{
			REQUIRE(Batch.Roots.Num() == 4);
			CHECK(Batch.Roots[0].Fixed);
			CHECK(GetLoose(Batch, Batch.Roots[0], "Xs").GetValue().Meta.Num == 2);
			CHECK(GetLoose(Batch, Batch.Roots[0], "Points").GetValue().Meta.Num == 2);

			// A range without points is still a range: the op gets it and makes a range without numbers, and what remains is a range
			CHECK(Batch.Roots[1].Fixed);
			CHECK(GetLoose(Batch, Batch.Roots[1], "Xs").GetValue().Meta.Num == 0);
			CHECK(GetLoose(Batch, Batch.Roots[1], "Points").GetValue().Meta.Num == 0);

			// Without a range the op doesn't run
			CHECK(Batch.Roots[2].Fixed);
			const TConstArrayView64<FLooseMember> Members(Batch.Roots[2].Loose);
			CHECK(FindLoose(Batch, Batch.Roots[2].Type, Members, "Xs") == nullptr);
			CHECK(FindLoose(Batch, Batch.Roots[2].Type, Members, "Points") == nullptr);

			// The op needs X of every point. It doesn't run when only some have it, and what it would have got stops as a mismatch.
			CHECK(Batch.Roots[3].Fixed == nullptr);
			CHECK(Batch.Roots[3].Mismatch == EMismatch::Inners);
			int32 NumMissing = 0;
			for (const FLooseMember& Member : Batch.Roots[3].Loose)
			{
				NumMissing += GetMismatch(Member) == EMismatch::Missing && Batch.ResolveName(Batch.Roots[3].Type, Member) == "Points" && Member.GetValue().Meta.Num == 2;
				CHECK(Batch.ResolveName(Batch.Roots[3].Type, Member) != "Xs");
			}
			CHECK(NumMissing == 1);
		});

		// When the op lists X as optional, a point without it is as good as one with it
		RunUntyped([](FBatchWriter& Batch)
		{
			const FStructDeclaration& Point = Batch.OldTypes.Declare("Test", "Point", {"X", "Y"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse);
			const FStructDeclaration& Line = Batch.OldTypes.Declare("Test", "Line", {"Points", "Old"}, {FMemberSpec(ESizeType::S32, FMemberSpec(Point.Id)), SpecS32}, EMemberPresence::AllowSparse);
			SaveLine(Batch, Point, Line, {0, 1, 3}, true);
			SaveLine(Batch, Point, Line, {0, 0}, true);
		},
		[](FTestUpgrades Upgrades)
		{
			const FStructDeclaration& Point = Upgrades.NewTypes.Declare("Test", "Point", {"Y"}, {SpecS32}, EMemberPresence::AllowSparse);
			Upgrades.NewTypes.Declare("Test", "Line", {"Points", "Count", "Sum"}, {FMemberSpec(ESizeType::S32, FMemberSpec(Point.Id)), SpecS32, SpecS32}, EMemberPresence::AllowSparse);

			Chronicle(Upgrades.History, {"Test", "Line"}, 0, [](IOps& Ops)
			{
				FMemberList X = Ops.ListSomeMembers(FTypename{"Test", "Point"}, ~"X"_S32);
				Ops.Add({"Points"_Structs(X)}, {"Count"_S32, "Sum"_S32}, [](FIns In, FOuts Out, FContext)
				{
					TInItems<FInMembers> Points = In[0].StructsMembers(1).Items();
					int32 Sum = 0;
					for (FInMembers Point : Points)
					{
						Sum += Point[0].OptS32().Get(0);
					}
					Out[0].S32() = static_cast<int32>(Points.Num());
					Out[1].S32() = Sum;
				});
				Ops.Add({"Old"_S32}, {}, [](FIns, FOuts, FContext) {});
			});
		},
		[](FUpgradedBatch Batch)
		{
			REQUIRE(Batch.Roots.Num() == 2);
			CHECK(Batch.Roots[0].Fixed);
			CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "Count")) == 3);
			CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "Sum")) == 4);
			CHECK(GetLoose(Batch, Batch.Roots[0], "Points").GetValue().Meta.Num == 3);

			// Also when no point has X
			CHECK(Batch.Roots[1].Fixed);
			CHECK(GetS32(GetLoose(Batch, Batch.Roots[1], "Count")) == 2);
			CHECK(GetS32(GetLoose(Batch, Batch.Roots[1], "Sum")) == 0);
			CHECK(GetLoose(Batch, Batch.Roots[1], "Points").GetValue().Meta.Num == 2);
		});
	}

	SECTION("Built")
	{
		// Test.Cell:	v0 moves X * 10 to V and bumps, v1 is final
		// Test.Grid:	one version, builds a range of v0 cells and a range of ranges of them from Seed, listing the members of the cells
		// The built cells are upgraded like any other v0 cell
		RunUntyped([](FBatchWriter& Batch)
		{
			const FStructDeclaration& Grid = Batch.OldTypes.Declare("Test", "Grid", {"Seed"}, {SpecS32}, EMemberPresence::AllowSparse);
			for (int32 Seed : {3, 0, -1})
			{
				FMemberBuilder Members;
				Members.Add(Grid.MemberNames[0], Seed);
				Batch.Save(Grid.Id, Batch.Build(Members, Grid));
			}
		},
		[](FTestUpgrades Upgrades)
		{
			const FStructDeclaration& Cell = Upgrades.NewTypes.Declare("Test", "Cell", {"V", "Tags"}, {SpecS32, FMemberSpec(ESizeType::S32, SpecS32)}, EMemberPresence::AllowSparse, NoId, 1);
			const FMemberSpec Cells(ESizeType::S32, FMemberSpec(Cell.Id));
			Upgrades.NewTypes.Declare("Test", "Grid", {"Cells", "Rows"}, {Cells, FMemberSpec(ESizeType::S32, Cells)}, EMemberPresence::AllowSparse);

			Chronicle(Upgrades.History, {"Test", "Cell"}, 0, [](IOps& Ops)
			{
				Ops.Add({"X"_S32}, {"V"_S32}, &Scale<0, 10>);
				Ops.Bump(1);
			});
			Chronicle(Upgrades.History, {"Test", "Grid"}, 0, [](IOps& Ops)
			{
				FMemberList X = Ops.ListMembers(FTypename{"Test", "Cell"}, "X"_S32, ~"Tags"_S32s);
				Ops.Add({"Seed"_S32}, {"Cells"_Structs(X, 0), ~"Rows"_Structs(X, 0).Range()}, [](FIns In, FOuts Out, FContext Ctx)
				{
					const int32 Seed = In[0].S32();
					TOutItems<FOutMembers> Cells = Out[0].StructsMembers(2).New(Seed < 0 ? 2 : Seed, Ctx);
					if (Seed < 0)
					{
						Cells[0] = EmptyStruct; // The second cell is assigned nothing
					}
					else if (Seed > 0)
					{
						for (int32 Idx = 0; Idx < Seed; ++Idx)
						{
							Cells[Idx][0].S32() = Idx + 1;
						}
						TFiller<int32> Tags = Cells[0][1].S32s().New(2, Ctx);
						Tags << 7 << 8;

						TFiller<FOutMembers, 2> Rows = Out[1].Range<FOutMembers, 2>(2).New(2, Ctx);
						Rows.AddRange().New(1, Ctx)[0][0].S32() = Seed;
						Rows.AddRange().New(0, Ctx);
					}
				});
			});
		},
		[](FUpgradedBatch Batch)
		{
			static const auto FindInCell = [](const FUpgradedBatch& Batch, FLooseValue Cell, const char* Name)
			{
				return FindLoose(Batch, IndexDecl({"Test", "Cell"}), MakeArrayView64(Cell.Data.Struct.Loose, Cell.Meta.Num), Name);
			};

			REQUIRE(Batch.Roots.Num() == 3);
			CHECK(Batch.Roots[0].Fixed);
			const FLooseMember& Cells = GetLoose(Batch, Batch.Roots[0], "Cells");
			CHECK(Cells.GetType().InnermostVersion == 1);
			REQUIRE(Cells.GetValue().Meta.Num == 3);
			const FLooseValue* Built = Cells.GetValue().Data.Range.Structs.Loose;
			CHECK(GetS32(GetLoose(FindInCell(Batch, Built[0], "V"))) == 10);
			const FLooseValue Tags = GetLoose(FindInCell(Batch, Built[0], "Tags")).GetValue();
			REQUIRE(Tags.Meta.Num == 2);
			CHECK(static_cast<const int32*>(Tags.Data.Range.Arithmetics.Loose)[1] == 8);
			CHECK(GetS32(GetLoose(FindInCell(Batch, Built[2], "V"))) == 30);
			CHECK(FindInCell(Batch, Built[2], "Tags") == nullptr);
			const FLooseValue Rows = GetLoose(Batch, Batch.Roots[0], "Rows").GetValue();
			REQUIRE(Rows.Meta.Num == 2);
			REQUIRE(Rows.Data.Range.Ranges[0].Num == 1);
			CHECK(GetS32(GetLoose(FindInCell(Batch, Rows.Data.Range.Ranges[0].Data.Structs.Loose[0], "V"))) == 30);
			CHECK(Rows.Data.Range.Ranges[1].Num == 0);

			// A range without cells is still emitted, a range that the op didn't create isn't
			CHECK(Batch.Roots[1].Fixed);
			CHECK(GetLoose(Batch, Batch.Roots[1], "Cells").GetValue().Meta.Num == 0);
			CHECK(FindLoose(Batch, Batch.Roots[1].Type, TConstArrayView64<FLooseMember>(Batch.Roots[1].Loose), "Rows") == nullptr);

			// A cell that was assigned EmptyStruct is a cell without members. A range can't have a cell that was assigned nothing.
			CHECK(Batch.Roots[2].Fixed == nullptr);
			CHECK(Batch.Roots[2].Mismatch == EMismatch::Inners);
			const FLooseValue Unfilled = GetLoose(Batch, Batch.Roots[2], "Cells").GetValue();
			CHECK(Unfilled.Meta.Mismatch == EMismatch::Inners);
			REQUIRE(Unfilled.Meta.Num == 2);
			CHECK(Unfilled.Data.Range.Structs.Loose[0].Meta.IsSet);
			CHECK(Unfilled.Data.Range.Structs.Loose[0].Meta.Mismatch == EMismatch::No);
			for (const FLooseMember& Member : MakeArrayView64(Unfilled.Data.Range.Structs.Loose[0].Data.Struct.Loose, Unfilled.Data.Range.Structs.Loose[0].Meta.Num))
			{
				CHECK(!Member);
			}
			CHECK(Unfilled.Data.Range.Structs.Loose[1].Meta.Mismatch == EMismatch::Missing);
		});
	}

	SECTION("Zipped")
	{
		// Test.Mesh: one version, writes a Width into each Mat of its Mats, one per Seed, and its Shadow into every Mat.
		// Writes go into the mats that are there, they don't create any. It also builds a Grid of mats, which get the Shadow too.
		RunUntyped([](FBatchWriter& Batch)
		{
			const FStructDeclaration& Mat = Batch.OldTypes.Declare("Test", "Mat", {"Slot"}, {SpecS32}, EMemberPresence::AllowSparse);
			const FStructDeclaration& Mesh = Batch.OldTypes.Declare("Test", "Mesh", {"Seed", "Shadow", "Mats"}, {SpecS32, SpecS32, FMemberSpec(ESizeType::S32, FMemberSpec(Mat.Id))}, EMemberPresence::AllowSparse);
			struct FSaved { int32 NumMats; int32 Seed; };
			for (FSaved Saved : {FSaved{2, 2}, FSaved{2, 1}, FSaved{-1, 2}})
			{
				FMemberBuilder Members;
				Members.Add(Mesh.MemberNames[0], Saved.Seed);
				Members.Add(Mesh.MemberNames[1], 5);
				if (Saved.NumMats >= 0)
				{
					FStructRangeBuilder Mats(Saved.NumMats);
					for (int32 Idx = 0; Idx < Saved.NumMats; ++Idx)
					{
						Mats[Idx].Add(Mat.MemberNames[0], Idx + 1);
					}
					Members.AddRange(Mesh.MemberNames[2], Batch.BuildRange(Mats, Mat));
				}
				Batch.Save(Mesh.Id, Batch.Build(Members, Mesh));
			}
		},
		[](FTestUpgrades Upgrades)
		{
			const FStructDeclaration& Mat = Upgrades.NewTypes.Declare("Test", "Mat", {"Slot", "Width", "Shadow"}, {SpecS32, SpecS32, SpecS32}, EMemberPresence::AllowSparse);
			const FMemberSpec Mats(ESizeType::S32, FMemberSpec(Mat.Id));
			Upgrades.NewTypes.Declare("Test", "Mesh", {"Mats", "Grid"}, {Mats, FMemberSpec(ESizeType::S32, Mats)}, EMemberPresence::AllowSparse);

			Chronicle(Upgrades.History, {"Test", "Mesh"}, 0, [](IOps& Ops)
			{
				FStructId Mat = Ops.NameStruct({"Test", "Mat"});
				Ops.Add({"Seed"_S32}, {"Mats"_Structs(Ops.ListSomeMembers(Mat, "Width"_S32)), "Grid"_Structs(Ops.ListMembers(Mat, "Slot"_S32)).Range()}, [](FIns In, FOuts Out, FContext Ctx)
				{
					TOutItems<FOutMembers> Widths = Out[0].StructsMembers(1).New(In[0].S32(), Ctx);
					for (int32 Idx = 0; Idx < In[0].S32(); ++Idx)
					{
						Widths[Idx][0].S32() = 10 * (Idx + 1);
					}

					// One range of Seed mats, one without mats and one with one mat
					TFiller<FOutMembers, 2> Grid = Out[1].Range<FOutMembers, 2>(1).New(3, Ctx);
					for (FOutMembers Cell : Grid.AddRange().New(In[0].S32(), Ctx))
					{
						Cell[0].S32() = 1;
					}
					Grid.AddRange().New(0, Ctx);
					Grid.AddRange().New(1, Ctx)[0][0].S32() = 2;
				});
				FMemberList Shadow = Ops.ListSomeMembers(Mat, "Shadow"_S32);
				Ops.Add({"Shadow"_S32, ~"Mats"_StructsNum(Mat), "Grid"_StructsNum(Mat).Range()}, {~"Mats"_Structs(Shadow), "Grid"_Structs(Shadow).Range()}, [](FIns In, FOuts Out, FContext Ctx)
				{
					if (TOptional<uint64> Num = In[1].OptStructsNum())
					{
						for (FOutMembers Mat : Out[0].StructsMembers(1).New(*Num, Ctx))
						{
							Mat[0].S32() = In[0].S32();
						}
					}

					TInStructsNum<2> RangeNums = In[2].StructsNum<2>();
					TFiller<FOutMembers, 2> Grid = Out[1].Range<FOutMembers, 2>(1).New(RangeNums.Num(), Ctx);
					for (uint64 Num : RangeNums)
					{
						for (FOutMembers Cell : Grid.AddRange().New(Num, Ctx))
						{
							Cell[0].S32() = In[0].S32();
						}
					}
				});
			});
		},
		[](FUpgradedBatch Batch)
		{
			static const auto CountStopped = [](const FUpgradedInstance& Root)
			{
				int32 Out = 0;
				for (const FLooseMember& Member : Root.Loose)
				{
					Out += GetMismatch(Member) == EMismatch::Length;
				}
				return Out;
			};
			static const auto FindStopped = [](const FUpgradedInstance& Root) -> const FLooseMember*
			{
				for (const FLooseMember& Member : Root.Loose)
				{
					if (GetMismatch(Member) == EMismatch::Length)
					{
						return &Member;
					}
				}
				return nullptr;
			};
			static const auto FindInMat = [](const FUpgradedBatch& Batch, FLooseValue Mats, int32 Idx, const char* Name)
			{
				const FLooseValue Mat = Mats.Data.Range.Structs.Loose[Idx];
				return FindLoose(Batch, IndexDecl({"Test", "Mat"}), MakeArrayView64(Mat.Data.Struct.Loose, Mat.Meta.Num), Name);
			};
			static const auto GetInMat = [](const FUpgradedBatch& Batch, FLooseValue Mats, int32 Idx, const char* Name)
			{
				return GetS32(GetLoose(FindInMat(Batch, Mats, Idx, Name)));
			};

			REQUIRE(Batch.Roots.Num() == 3);
			CHECK(Batch.Roots[0].Fixed);
			const FLooseValue Mats = GetLoose(Batch, Batch.Roots[0], "Mats").GetValue();
			REQUIRE(Mats.Meta.Num == 2);
			CHECK(GetInMat(Batch, Mats, 1, "Slot") == 2);
			CHECK(GetInMat(Batch, Mats, 0, "Width") == 10);
			CHECK(GetInMat(Batch, Mats, 1, "Width") == 20);
			CHECK(GetInMat(Batch, Mats, 0, "Shadow") == 5);
			CHECK(GetInMat(Batch, Mats, 1, "Shadow") == 5);
			const FLooseValue Grid = GetLoose(Batch, Batch.Roots[0], "Grid").GetValue();
			REQUIRE((Grid.Meta.Num == 3 && Grid.Data.Range.Ranges[0].Num == 2 && Grid.Data.Range.Ranges[1].Num == 0 && Grid.Data.Range.Ranges[2].Num == 1));
			const FLooseValue Cells = {{}, {.Range = Grid.Data.Range.Ranges[0].Data}};
			CHECK(GetInMat(Batch, Cells, 0, "Slot") == 1);
			CHECK(GetInMat(Batch, Cells, 0, "Shadow") == 5);
			CHECK(GetInMat(Batch, Cells, 1, "Shadow") == 5);
			const FLooseValue LastCells = {{}, {.Range = Grid.Data.Range.Ranges[2].Data}};
			CHECK(GetInMat(Batch, LastCells, 0, "Slot") == 2);
			CHECK(GetInMat(Batch, LastCells, 0, "Shadow") == 5);

			// One width for two mats stops the width as a mismatch. The mats still get the shadow.
			CHECK(Batch.Roots[1].Fixed == nullptr);
			CHECK(CountStopped(Batch.Roots[1]) == 1);
			const FLooseValue Unwidened = GetLoose(Batch, Batch.Roots[1], "Mats").GetValue();
			REQUIRE(Unwidened.Meta.Num == 2);
			for (int32 Idx : {0, 1})
			{
				CHECK(FindInMat(Batch, Unwidened, Idx, "Width") == nullptr);
				CHECK(GetInMat(Batch, Unwidened, Idx, "Shadow") == 5);
			}
			const FLooseValue StoppedWidth = GetLoose(FindStopped(Batch.Roots[1])).GetValue();
			REQUIRE(StoppedWidth.Meta.Num == 1);
			CHECK(GetInMat(Batch, StoppedWidth, 0, "Width") == 10);

			// Without mats there is nothing to write into. The widths stop as a mismatch and the shadow only reaches the grid.
			CHECK(Batch.Roots[2].Fixed == nullptr);
			CHECK(CountStopped(Batch.Roots[2]) == 1);
			const FLooseMember& Stopped = GetLoose(Batch, Batch.Roots[2], "Mats");
			CHECK(GetMismatch(Stopped) == EMismatch::Length);
			REQUIRE(Stopped.GetValue().Meta.Num == 2);
			for (int32 Idx : {0, 1})
			{
				CHECK(Stopped.GetValue().Data.Range.Structs.Loose[Idx].Meta.IsSet);
				CHECK(GetInMat(Batch, Stopped.GetValue(), Idx, "Width") == 10 * (Idx + 1));
			}
			const FLooseValue ShadowedGrid = GetLoose(Batch, Batch.Roots[2], "Grid").GetValue();
			REQUIRE((ShadowedGrid.Meta.Num == 3 && ShadowedGrid.Data.Range.Ranges[0].Num == 2));
			const FLooseValue ShadowedCells = {{}, {.Range = ShadowedGrid.Data.Range.Ranges[0].Data}};
			CHECK(GetInMat(Batch, ShadowedCells, 1, "Shadow") == 5);
		});
	}

	SECTION("Stranded")
	{
		// An op that lacks a required input doesn't run and the inputs it got go no further
		RunUntyped([](FBatchWriter& Batch)
		{
			const FStructDeclaration& Pair = Batch.OldTypes.Declare("Test", "Pair", {"P", "Q", "S"}, {SpecS32, SpecS32, SpecS32}, EMemberPresence::AllowSparse);
			FMemberBuilder Members;
			Members.Add(Pair.MemberNames[0], 1);
			Members.Add(Pair.MemberNames[2], 3);
			Batch.Save(Pair.Id, Batch.Build(Members, Pair));
		},
		[](FTestUpgrades Upgrades)
		{
			Upgrades.NewTypes.Declare("Test", "Pair", {"R", "S"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse);
			Chronicle(Upgrades.History, {"Test", "Pair"}, 0, [](IOps& Ops)
			{
				Ops.Add({"P"_S32, "Q"_S32}, {"R"_S32}, [](FIns, FOuts, FContext) { CHECK(false); });
			});
		},
		[](FUpgradedBatch Batch)
		{
			REQUIRE(Batch.Roots.Num() == 1);
			CHECK(Batch.Roots[0].Fixed == nullptr);
			CHECK(Batch.Roots[0].Mismatch == EMismatch::Inners);
			CHECK(GetMismatch(GetLoose(Batch, Batch.Roots[0], "S")) == EMismatch::No);
			CHECK(GetMismatch(GetLoose(Batch, Batch.Roots[0], "P")) == EMismatch::Stranded);
			CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "P")) == 1);
			CHECK(GetMismatch(GetLoose(Batch, Batch.Roots[0], "Q")) == EMismatch::Missing);
			CHECK(!GetLoose(Batch, Batch.Roots[0], "Q"));
		});
	}

	SECTION("Dense")
	{
		// A struct that requires all its members is mismatched if the upgrade doesn't produce one of them
		static const auto SaveSolids = [](FBatchWriter& Batch)
		{
			const FStructDeclaration& Solid = Batch.OldTypes.Declare("Test", "Solid", {"P", "Q"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse);
			FMemberBuilder Members;
			Members.Add(Solid.MemberNames[0], 1);
			Batch.Save(Solid.Id, Batch.Build(Members, Solid));
			Members.Add(Solid.MemberNames[0], 2);
			Members.Add(Solid.MemberNames[1], 3);
			Batch.Save(Solid.Id, Batch.Build(Members, Solid));
		};
		static const auto TestSolids = [](FUpgradedBatch Batch)
		{
			REQUIRE(Batch.Roots.Num() == 2);
			CHECK(Batch.Roots[0].Fixed == nullptr);
			CHECK(Batch.Roots[0].Mismatch == EMismatch::Inners);
			CHECK(GetMismatch(GetLoose(Batch, Batch.Roots[0], "P")) == EMismatch::No);
			CHECK(GetMismatch(GetLoose(Batch, Batch.Roots[0], "Q")) == EMismatch::Missing);

			CHECK(Batch.Roots[1].Fixed);
			CHECK(GetS32(GetLoose(Batch, Batch.Roots[1], "Q")) == 3);
		};

		RunUntyped([](FBatchWriter& Batch) { SaveSolids(Batch); },
		[](FTestUpgrades Upgrades)
		{
			Upgrades.NewTypes.Declare("Test", "Solid", {"P", "Q"}, {SpecS32, SpecS32}, EMemberPresence::RequireAll, NoId, 1);
			Chronicle(Upgrades.History, {"Test", "Solid"}, 0, [](IOps& Ops) { Ops.Bump(1); });
		},
		[](FUpgradedBatch Batch) { TestSolids(Batch); });

		// The same without a version bump, a sparse save doesn't match a declaration that requires all members
		RunUntyped([](FBatchWriter& Batch) { SaveSolids(Batch); },
		[](FTestUpgrades Upgrades) { Upgrades.NewTypes.Declare("Test", "Solid", {"P", "Q"}, {SpecS32, SpecS32}, EMemberPresence::RequireAll); },
		[](FUpgradedBatch Batch) { TestSolids(Batch); });

		// What remains of a decomposed struct is only checked if it ends up in the upgraded struct, here an op drops it
		RunUntyped([](FBatchWriter& Batch)
		{
			const FStructDeclaration& Vec = Batch.OldTypes.Declare("Test", "Vec", {"X", "Y"}, {SpecS32, SpecS32}, EMemberPresence::RequireAll);
			const FStructDeclaration& Owner = Batch.OldTypes.Declare("Test", "Owner", {"V"}, {FMemberSpec(Vec.Id)}, EMemberPresence::AllowSparse);
			FMemberBuilder Members;
			Members.Add(Vec.MemberNames[0], 1);
			Members.Add(Vec.MemberNames[1], 2);
			FMemberBuilder Outer;
			Outer.AddStruct(Owner.MemberNames[0], Vec.Id, Batch.Build(Members, Vec));
			Batch.Save(Owner.Id, Batch.Build(Outer, Owner));
		},
		[](FTestUpgrades Upgrades)
		{
			Upgrades.NewTypes.Declare("Test", "Vec", {"X", "Y"}, {SpecS32, SpecS32}, EMemberPresence::RequireAll);
			Upgrades.NewTypes.Declare("Test", "Owner", {"X"}, {SpecS32}, EMemberPresence::AllowSparse);
			Chronicle(Upgrades.History, {"Test", "Owner"}, 0, [](IOps& Ops)
			{
				FStructId Vec = Ops.NameStruct({"Test", "Vec"});
				FMemberList X = Ops.ListSomeMembers(Vec, "X"_S32);
				Ops.Add({"V"_Struct(X)}, {"X"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].S32(); });
				Ops.Add({"V"_Struct(Vec)}, /* drop the rest */ {}, [](FIns In, FOuts Out, FContext) {});
			});
		},
		[](FUpgradedBatch Batch)
		{
			REQUIRE(Batch.Roots.Num() == 1);
			CHECK(Batch.Roots[0].Fixed);
			CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "X")) == 1);
		});
	}

	SECTION("Untouched")
	{
		// Saved ranges that no op touches are rebuilt as they are, also ranges of structs that have no upgrades
		TScopedStructBinding<FOne, FDefaultRuntime> One;
		TScopedStructBinding<FTwo, FDefaultRuntime> Two;
		TScopedEnumDeclaration<EFlat, EEnumMode::Flat, FDefaultRuntime> Flat;

		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		TScopedStructUpgradeBinding<FKeep> Keep(*History);
		Run(*History,
			[](FBatchSaver& Batch)
			{
				Batch.Save(FKeepOld{.Twos = {{1,2}, {3,4}}, .Flats = {EFlat::B, EFlat::C, EFlat::A}, .Ones = {{{5}, {6}}, {}, {{7}}}, .Old = 8});
				Batch.Save(FKeepOld{});
			},
			[](FBatchLoader& Batch)
			{
				CHECK(Batch.Load<FKeep>(0) == FKeep{.Twos = {{1,2}, {3,4}}, .Flats = {EFlat::B, EFlat::C, EFlat::A}, .Ones = {{{5}, {6}}, {}, {{7}}}, .New = 8});
				CHECK(Batch.Load<FKeep>(1) == FKeep{});
			});
	}


	SECTION("Inheritance")
	{
		SECTION("Kept")
		{
			// Only Test.Top changes, its supers stay saved and are rebuilt without being loosened
			RunUntyped([](FBatchWriter& Batch) { SaveLineage(Batch, DeclareLineage(Batch.OldTypes, "LInt", "MInt", "TOld")); },
			[](FTestUpgrades Upgrades)
			{
				DeclareLineage(Upgrades.NewTypes, "LInt", "MInt", "TNew");
				Chronicle(Upgrades.History, {"Test", "Top"}, 0, [](IOps& Ops) { Ops.Add({"TOld"_S32}, {"TNew"_S32}, &Scale<0>); });
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 5);
				for (const FUpgradedInstance& Root : Batch.Roots)
				{
					CHECK(Root.Fixed);
					CHECK(Root.Mismatch == EMismatch::No);
				}

				// The super comes first and is a Test.Mid, also the one that was saved as a Test.Low
				for (int32 Idx : {0, 1, 3, 4})
				{
					const FLooseMember& Super = GetSuper(Batch, Batch.Roots[Idx]);
					CHECK(IsSourceStruct(Super));
					CHECK(IsStructType(Super, {"Test", "Mid"}));
					CHECK(&Super == &Batch.Roots[Idx].Loose[0]);
				}
				CHECK(FindSuper(Batch, Batch.Roots[2]) == nullptr);

				const FBuiltStruct* Top0 = Batch.Roots[0].Fixed;
				const FBuiltStruct* Mid0 = GetBuiltSuper(Top0, {"Test", "Mid"});
				CHECK(GetBuiltS32(Top0, "TNew") == 3);
				CHECK(GetBuiltS32(Mid0, "MInt") == 2);
				CHECK(GetBuiltS32(GetBuiltSuper(Mid0, {"Test", "Low"}), "LInt") == 1);

				// The skipped Test.Mid is skipped again
				const FBuiltStruct* Top1 = Batch.Roots[1].Fixed;
				CHECK(GetBuiltS32(Top1, "TNew") == 5);
				CHECK(GetBuiltS32(GetBuiltSuper(Top1, {"Test", "Low"}), "LInt") == 4);

				CHECK(!HasBuiltSuper(Batch.Roots[2].Fixed));
				CHECK(GetBuiltS32(Batch.Roots[2].Fixed, "TNew") == 6);

				const FBuiltStruct* Mid3 = GetBuiltSuper(Batch.Roots[3].Fixed, {"Test", "Mid"});
				CHECK(GetBuiltS32(Mid3, "MInt") == 8);
				CHECK(!HasBuiltSuper(Mid3));

				const FBuiltStruct* Top4 = Batch.Roots[4].Fixed;
				CHECK(ViewMembers(Top4).Num() == 1);
				CHECK(GetBuiltS32(GetBuiltSuper(GetBuiltSuper(Top4, {"Test", "Mid"}), {"Test", "Low"}), "LInt") == 10);
			});
		}

		SECTION("Chain")
		{
			// Only Test.Low changes, the structs that inherit it are upgraded too
			static const auto ChronicleLow = [](FTestUpgrades Upgrades)
			{
				DeclareLineage(Upgrades.NewTypes, "LNew");
				Chronicle(Upgrades.History, {"Test", "Low"}, 0, [](IOps& Ops) { Ops.Add({"LOld"_S32}, {"LNew"_S32}, &Scale<100>); });
			};

			RunUntyped([](FBatchWriter& Batch) { SaveLineage(Batch, DeclareLineage(Batch.OldTypes, "LOld")); },
			[](FTestUpgrades Upgrades) { ChronicleLow(Upgrades); },
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 5);
				for (const FUpgradedInstance& Root : Batch.Roots)
				{
					CHECK(Root.Fixed);
				}

				const FLooseMember& Mid0 = GetSuper(Batch, Batch.Roots[0]);
				CHECK(GetS32(GetLoose(Batch, Mid0, "MInt")) == 2);
				CHECK(GetS32(GetLoose(Batch, GetSuper(Batch, Mid0), "LNew")) == 101);
				CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "TInt")) == 3);

				// The Test.Mid that the save skipped is upgraded like any other, it only has a super
				const FLooseMember& Mid1 = GetSuper(Batch, Batch.Roots[1]);
				CHECK(IsStructType(Mid1, {"Test", "Mid"}));
				CHECK(FindLoose(Batch, Mid1, "MInt") == nullptr);
				CHECK(GetS32(GetLoose(Batch, GetSuper(Batch, Mid1), "LNew")) == 104);

				// ...and is skipped again when built
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[1].Fixed, {"Test", "Low"}), "LNew") == 104);
				CHECK(GetBuiltS32(GetBuiltSuper(GetBuiltSuper(Batch.Roots[4].Fixed, {"Test", "Mid"}), {"Test", "Low"}), "LNew") == 110);
				CHECK(!HasBuiltSuper(Batch.Roots[2].Fixed));
				CHECK(!HasBuiltSuper(GetBuiltSuper(Batch.Roots[3].Fixed, {"Test", "Mid"})));
			});

			// The super of a saved Test.Top is a Test.Low or a Test.Mid, and no saved Mid has a Low. The Mid thus match their
			// declaration and stay saved, while the Top with a Low is still upgraded.
			RunUntyped([](FBatchWriter& Batch)
			{
				const FLineage Types = DeclareLineage(Batch.OldTypes, "LOld");
				SaveTop(Batch, Types, 4, NullOpt, 5);
				SaveTop(Batch, Types, NullOpt, 8, 9);
			},
			[](FTestUpgrades Upgrades) { ChronicleLow(Upgrades); },
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 2);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[0].Fixed, {"Test", "Low"}), "LNew") == 104);

				CHECK(Batch.Roots[1].Fixed);
				CHECK(IsSourceStruct(GetSuper(Batch, Batch.Roots[1])));
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[1].Fixed, {"Test", "Mid"}), "MInt") == 8);
			});

			// Only Test.Mid changes, which every saved Test.Top skipped. It is still upgraded as the super of the Top.
			RunUntyped([](FBatchWriter& Batch) { SaveTop(Batch, DeclareLineage(Batch.OldTypes), 4, NullOpt, 5); },
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Low = Upgrades.NewTypes.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Mid = Upgrades.NewTypes.Declare("Test", "Mid", {"MInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id), 1);
				Upgrades.NewTypes.Declare("Test", "Top", {"TInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Mid.Id));
				Chronicle(Upgrades.History, {"Test", "Mid"}, 0, [](IOps& Ops) { Ops.Bump(1); });
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				const FLooseMember& Mid = GetSuper(Batch, Batch.Roots[0]);
				CHECK(IsStructType(Mid, {"Test", "Mid"}, 1));
				CHECK(IsSourceStruct(GetSuper(Batch, Mid)));
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[0].Fixed, {"Test", "Low"}), "LInt") == 4);
			});

			// Test.D : Test.C : Test.B : Test.A, where the save skipped both C and B
			static const auto DeclareFour = [](FUnboundDeclarations& Types, const char* AMember) -> TStaticArray<const FStructDeclaration*, 4>
			{
				const FStructDeclaration& A = Types.Declare("Test", "A", {AMember}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& B = Types.Declare("Test", "B", {"BInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(A.Id));
				const FStructDeclaration& C = Types.Declare("Test", "C", {"CInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(B.Id));
				const FStructDeclaration& D = Types.Declare("Test", "D", {"DInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(C.Id));
				return {&A, &B, &C, &D};
			};
			RunUntyped([](FBatchWriter& Batch)
			{
				const TStaticArray<const FStructDeclaration*, 4> Types = DeclareFour(Batch.OldTypes, "AOld");
				FMemberBuilder Members;
				Members.Add(Types[0]->MemberNames[0], 1);
				Batch.BuildSuper(Members, *Types[0]);
				Batch.BuildSuper(Members, *Types[1]);
				Batch.BuildSuper(Members, *Types[2]);
				Members.Add(Types[3]->MemberNames[0], 2);
				Batch.Save(Types[3]->Id, Batch.Build(Members, *Types[3]));
			},
			[](FTestUpgrades Upgrades)
			{
				DeclareFour(Upgrades.NewTypes, "ANew");
				Chronicle(Upgrades.History, {"Test", "A"}, 0, [](IOps& Ops) { Ops.Add({"AOld"_S32}, {"ANew"_S32}, &Scale<100>); });
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				const FLooseMember& C = GetSuper(Batch, Batch.Roots[0]);
				const FLooseMember& B = GetSuper(Batch, C);
				CHECK(IsStructType(C, {"Test", "C"}));
				CHECK(IsStructType(B, {"Test", "B"}));
				CHECK(GetS32(GetLoose(Batch, GetSuper(Batch, B), "ANew")) == 101);
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[0].Fixed, {"Test", "A"}), "ANew") == 101);
				CHECK(GetBuiltS32(Batch.Roots[0].Fixed, "DInt") == 2);
			});

			// No saved Test.Top has inherited members. Nothing was saved that the unmatched Test.Low could change,
			// so the Top match their declaration and aren't upgraded at all.
			RunUntyped([](FBatchWriter& Batch)
			{
				const FLineage Types = DeclareLineage(Batch.OldTypes, "LOld");
				SaveTop(Batch, Types, NullOpt, NullOpt, 6);

				FMemberBuilder Members;
				Members.Add(Types.Low.MemberNames[0], 7);
				Batch.Save(Types.Low.Id, Batch.Build(Members, Types.Low));
			},
			[](FTestUpgrades Upgrades) { ChronicleLow(Upgrades); },
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 2);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(Batch.Roots[0].Loose.IsEmpty());
				CHECK(GetBuiltS32(Batch.Roots[0].Fixed, "TInt") == 6);

				CHECK(Batch.Roots[1].Fixed);
				CHECK(GetBuiltS32(Batch.Roots[1].Fixed, "LNew") == 107);
			});
		}

		SECTION("Nested")
		{
			// Structs with supers are upgraded alike as members and in ranges
			RunUntyped([](FBatchWriter& Batch)
			{
				const FLineage Types = DeclareLineage(Batch.OldTypes, "LOld");
				const FStructDeclaration& Holder = Batch.OldTypes.Declare("Test", "Holder", {"One", "Many"},
					{FMemberSpec(Types.Top.Id), FMemberSpec(ESizeType::S32, FMemberSpec(Types.Top.Id))}, EMemberPresence::AllowSparse);

				FMemberBuilder One;
				AddTop(One, Batch, Types, 1, 2, 3);
				FStructRangeBuilder Many(2);
				AddTop(Many[0], Batch, Types, 4, NullOpt, 5);
				AddTop(Many[1], Batch, Types, NullOpt, 8, 9);

				FMemberBuilder Members;
				Members.AddStruct(Holder.MemberNames[0], Types.Top.Id, Batch.Build(One, Types.Top));
				Members.AddRange(Holder.MemberNames[1], Batch.BuildRange(Many, Types.Top));
				Batch.Save(Holder.Id, Batch.Build(Members, Holder));
			},
			[](FTestUpgrades Upgrades)
			{
				const FLineage Types = DeclareLineage(Upgrades.NewTypes, "LNew");
				Upgrades.NewTypes.Declare("Test", "Holder", {"One", "Many"},
					{FMemberSpec(Types.Top.Id), FMemberSpec(ESizeType::S32, FMemberSpec(Types.Top.Id))}, EMemberPresence::AllowSparse);
				Chronicle(Upgrades.History, {"Test", "Low"}, 0, [](IOps& Ops) { Ops.Add({"LOld"_S32}, {"LNew"_S32}, &Scale<100>); });
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				REQUIRE(Batch.Roots[0].Fixed);

				const FBuiltStruct* One = GetBuiltStruct(Batch.Roots[0].Fixed, "One");
				CHECK(GetBuiltS32(One, "TInt") == 3);
				CHECK(GetBuiltS32(GetBuiltSuper(GetBuiltSuper(One, {"Test", "Mid"}), {"Test", "Low"}), "LNew") == 101);

				const FBuiltMember* Many = FindBuilt(Batch.Roots[0].Fixed, "Many");
				REQUIRE((Many && Many->Value.Range));
				const TConstArrayView64<const FBuiltStruct*> Items = Many->Value.Range->AsStructs();
				REQUIRE(Items.Num() == 2);
				CHECK(GetBuiltS32(GetBuiltSuper(Items[0], {"Test", "Low"}), "LNew") == 104);
				CHECK(GetBuiltS32(Items[0], "TInt") == 5);
				CHECK(GetBuiltS32(GetBuiltSuper(Items[1], {"Test", "Mid"}), "MInt") == 8);
				CHECK(GetBuiltS32(Items[1], "TInt") == 9);
			});
		}

		SECTION("Members")
		{
			// The struct members of a Test.Top keep their types and values, whichever super was saved before them
			struct FTypes
			{
				FLineage					Lineage;
				const FStructDeclaration&	Inner;
				const FStructDeclaration&	Other;
			};
			struct FSupers
			{
				TOptional<int32>			L;
				TOptional<int32>			M;
			};

			static const auto Declare = [](FUnboundDeclarations& Types, const char* InnerMember) -> FTypes
			{
				const FStructDeclaration& Inner = Types.Declare("Test", "Inner", {InnerMember}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Other = Types.Declare("Test", "Other", {"OInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Low = Types.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Mid = Types.Declare("Test", "Mid", {"MInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id));
				const FStructDeclaration& Top = Types.Declare("Test", "Top", {"A", "B"}, {FMemberSpec(Inner.Id), FMemberSpec(Other.Id)}, EMemberPresence::AllowSparse, ToOptional(Mid.Id));
				return {{Low, Mid, Top}, Inner, Other};
			};

			static const auto Save = [](FBatchWriter& Batch, std::initializer_list<FSupers> Supers)
			{
				const FTypes Types = Declare(Batch.OldTypes, "IOld");
				for (FSupers Super : Supers)
				{
					FMemberBuilder A, B, Members;
					A.Add(Types.Inner.MemberNames[0], 7);
					B.Add(Types.Other.MemberNames[0], 8);
					AddTop(Members, Batch, Types.Lineage, Super.L, Super.M, NullOpt);
					Members.AddStruct(Types.Lineage.Top.MemberNames[0], Types.Inner.Id, Batch.Build(A, Types.Inner));
					Members.AddStruct(Types.Lineage.Top.MemberNames[1], Types.Other.Id, Batch.Build(B, Types.Other));
					Batch.Save(Types.Lineage.Top.Id, Batch.Build(Members, Types.Lineage.Top));
				}
			};

			static const auto ChronicleInner = [](FTestUpgrades Upgrades)
			{
				Declare(Upgrades.NewTypes, "INew");
				Chronicle(Upgrades.History, {"Test", "Inner"}, 0, [](IOps& Ops) { Ops.Add({"IOld"_S32}, {"INew"_S32}, &Scale<100>); });
			};

			static const auto Test = [](FUpgradedBatch Batch)
			{
				for (const FUpgradedInstance& Root : Batch.Roots)
				{
					REQUIRE(Root.Fixed);
					CHECK(GetBuiltS32(GetBuiltStruct(Root.Fixed, "A"), "INew") == 107);
					CHECK(GetBuiltS32(GetBuiltStruct(Root.Fixed, "B"), "OInt") == 8);
				}
			};

			// No super, the direct super, a skipped super, and both of the latter which makes the super dynamic
			RunUntyped([](FBatchWriter& Batch) { Save(Batch, {{NullOpt, NullOpt}}); }, ChronicleInner, Test);
			RunUntyped([](FBatchWriter& Batch) { Save(Batch, {{1, 2}}); }, ChronicleInner, Test);
			RunUntyped([](FBatchWriter& Batch) { Save(Batch, {{1, NullOpt}}); }, ChronicleInner, Test);
			RunUntyped([](FBatchWriter& Batch) { Save(Batch, {{1, 2}, {1, NullOpt}}); }, ChronicleInner, Test);
		}

		SECTION("Versions")
		{
			// A super has its own versions and renames. Test.Mid is bumped and Test.Low is renamed to Test.Base, Test.Top has no upgrades.
			RunUntyped([](FBatchWriter& Batch) { SaveLineage(Batch, DeclareLineage(Batch.OldTypes)); },
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Base = Upgrades.NewTypes.Declare("Test", "Base", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Mid = Upgrades.NewTypes.Declare("Test", "Mid", {"MInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Base.Id), 1);
				Upgrades.NewTypes.Declare("Test", "Top", {"TInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Mid.Id));

				Chronicle(Upgrades.History, {"Test", "Low"}, 0, [](IOps& Ops)
				{
					Ops.Add({"LInt"_S32}, {"LInt"_S32}, &Scale<100>);
					Ops.Rename({"Test", "Base"}, 0);
				});
				Chronicle(Upgrades.History, {"Test", "Mid"}, 0, [](IOps& Ops)
				{
					Ops.Add({"MInt"_S32}, {"MInt"_S32}, &Scale<0, 10>);
					Ops.Bump(1);
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 5);
				for (const FUpgradedInstance& Root : Batch.Roots)
				{
					CHECK(Root.Fixed);
				}

				const FLooseMember& Mid0 = GetSuper(Batch, Batch.Roots[0]);
				CHECK(IsStructType(Mid0, {"Test", "Mid"}, 1));
				CHECK(IsStructType(GetSuper(Batch, Mid0), {"Test", "Base"}));

				const FBuiltStruct* BuiltMid0 = GetBuiltSuper(Batch.Roots[0].Fixed, {"Test", "Mid"});
				CHECK(GetBuiltS32(BuiltMid0, "MInt") == 20);
				CHECK(GetBuiltS32(GetBuiltSuper(BuiltMid0, {"Test", "Base"}), "LInt") == 101);
				CHECK(GetBuiltS32(Batch.Roots[0].Fixed, "TInt") == 3);

				// The skipped Test.Mid is bumped too
				CHECK(IsStructType(GetSuper(Batch, Batch.Roots[1]), {"Test", "Mid"}, 1));
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[1].Fixed, {"Test", "Base"}), "LInt") == 104);
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[3].Fixed, {"Test", "Mid"}), "MInt") == 80);
			});
		}

		SECTION("Moves")
		{
			// Test.Top moves the MInt of its super into itself and its own TInt into its super.
			// It does the same whether a save has a Test.Mid, skipped it or has no super at all.
			RunUntyped([](FBatchWriter& Batch) { SaveLineage(Batch, DeclareLineage(Batch.OldTypes)); },
			[](FTestUpgrades Upgrades)
			{
				DeclareLineage(Upgrades.NewTypes, "LInt", "FromTop", "FromMid");
				Chronicle(Upgrades.History, {"Test", "Top"}, 0, [](IOps& Ops)
				{
					FStructId Mid = Ops.NameStruct({"Test", "Mid"});
					Ops.Add({SuperStruct(Ops.ListSomeMembers(Mid, "MInt"_S32))}, {"FromMid"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].S32(); });
					Ops.Add({"TInt"_S32}, {SuperStruct(Ops.ListSomeMembers(Mid, "FromTop"_S32))}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].S32() = In[0].S32(); });
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 5);
				for (const FUpgradedInstance& Root : Batch.Roots)
				{
					CHECK(Root.Fixed);
				}

				// The Test.Low inside the decomposed Test.Mid stays saved
				const FLooseMember& Mid0 = GetSuper(Batch, Batch.Roots[0]);
				CHECK(IsSourceStruct(GetSuper(Batch, Mid0)));
				const FBuiltStruct* BuiltMid0 = GetBuiltSuper(Batch.Roots[0].Fixed, {"Test", "Mid"});
				CHECK(GetBuiltS32(Batch.Roots[0].Fixed, "FromMid") == 2);
				CHECK(GetBuiltS32(BuiltMid0, "FromTop") == 3);
				CHECK(GetBuiltS32(GetBuiltSuper(BuiltMid0, {"Test", "Low"}), "LInt") == 1);

				// Injected into the Test.Mid that the save skipped, which then is built
				const FBuiltStruct* BuiltMid1 = GetBuiltSuper(Batch.Roots[1].Fixed, {"Test", "Mid"});
				CHECK(FindBuilt(Batch.Roots[1].Fixed, "FromMid") == nullptr);
				CHECK(GetBuiltS32(BuiltMid1, "FromTop") == 5);
				CHECK(GetBuiltS32(GetBuiltSuper(BuiltMid1, {"Test", "Low"}), "LInt") == 4);

				// Injected into a new Test.Mid
				const FBuiltStruct* BuiltMid2 = GetBuiltSuper(Batch.Roots[2].Fixed, {"Test", "Mid"});
				CHECK(GetBuiltS32(BuiltMid2, "FromTop") == 6);
				CHECK(!HasBuiltSuper(BuiltMid2));

				CHECK(GetBuiltS32(Batch.Roots[3].Fixed, "FromMid") == 8);
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[3].Fixed, {"Test", "Mid"}), "FromTop") == 9);

				// The Test.Mid that lost its only member is skipped when built
				CHECK(GetBuiltS32(Batch.Roots[4].Fixed, "FromMid") == 11);
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[4].Fixed, {"Test", "Low"}), "LInt") == 10);
			});

			// Test.Top moves the LInt of the super of its super into itself. The saved Top matches its new declaration, which only adds
			// a member, so its version is bumped to make the op run.
			RunUntyped([](FBatchWriter& Batch) { SaveLineage(Batch, DeclareLineage(Batch.OldTypes)); },
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Low = Upgrades.NewTypes.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Mid = Upgrades.NewTypes.Declare("Test", "Mid", {"MInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id));
				Upgrades.NewTypes.Declare("Test", "Top", {"TInt", "FromLow"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse, ToOptional(Mid.Id), 1);

				Chronicle(Upgrades.History, {"Test", "Top"}, 0, [](IOps& Ops)
				{
					FMemberList Low = Ops.ListSomeMembers(FTypename{"Test", "Low"}, "LInt"_S32);
					FMemberList Mid = Ops.ListSomeMembers(FTypename{"Test", "Mid"}, SuperStruct(Low));
					Ops.Add({SuperStruct(Mid)}, {"FromLow"_S32}, [](FIns In, FOuts Out, FContext) { Out[0].S32() = In[0].StructMembers()[0].StructMembers()[0].S32(); });
					Ops.Bump(1);
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 5);
				for (const FUpgradedInstance& Root : Batch.Roots)
				{
					CHECK(Root.Fixed);
				}

				// Test.Low is left without members and is skipped when built
				const FBuiltStruct* BuiltMid0 = GetBuiltSuper(Batch.Roots[0].Fixed, {"Test", "Mid"});
				CHECK(GetBuiltS32(Batch.Roots[0].Fixed, "FromLow") == 1);
				CHECK(GetBuiltS32(Batch.Roots[0].Fixed, "TInt") == 3);
				CHECK(GetBuiltS32(BuiltMid0, "MInt") == 2);
				CHECK(!HasBuiltSuper(BuiltMid0));

				// Extracted via the Test.Mid that the save skipped
				CHECK(GetBuiltS32(Batch.Roots[1].Fixed, "FromLow") == 4);
				CHECK(!HasBuiltSuper(Batch.Roots[1].Fixed));

				CHECK(FindBuilt(Batch.Roots[2].Fixed, "FromLow") == nullptr);
				CHECK(FindBuilt(Batch.Roots[3].Fixed, "FromLow") == nullptr);
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[3].Fixed, {"Test", "Mid"}), "MInt") == 8);
				CHECK(GetBuiltS32(Batch.Roots[4].Fixed, "FromLow") == 10);
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[4].Fixed, {"Test", "Mid"}), "MInt") == 11);
			});
		}

		SECTION("Inject")
		{
			// Test.Top moves its TInt into the super of its super, creating the supers that a save skipped or lacks
			RunUntyped([](FBatchWriter& Batch) { SaveLineage(Batch, DeclareLineage(Batch.OldTypes)); },
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Low = Upgrades.NewTypes.Declare("Test", "Low", {"LInt", "FromTop"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Mid = Upgrades.NewTypes.Declare("Test", "Mid", {"MInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id));
				Upgrades.NewTypes.Declare("Test", "Top", {"TInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Mid.Id), 1);

				Chronicle(Upgrades.History, {"Test", "Top"}, 0, [](IOps& Ops)
				{
					FMemberList Low = Ops.ListSomeMembers(FTypename{"Test", "Low"}, "FromTop"_S32);
					FMemberList Mid = Ops.ListSomeMembers(FTypename{"Test", "Mid"}, SuperStruct(Low));
					Ops.Add({"TInt"_S32}, {SuperStruct(Mid)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].StructMembers()[0].S32() = In[0].S32(); });
					Ops.Bump(1);
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 5);
				for (const FUpgradedInstance& Root : Batch.Roots)
				{
					CHECK(Root.Fixed);
					CHECK(FindBuilt(Root.Fixed, "TInt") == nullptr);
				}

				const FBuiltStruct* Mid0 = GetBuiltSuper(Batch.Roots[0].Fixed, {"Test", "Mid"});
				const FBuiltStruct* Low0 = GetBuiltSuper(Mid0, {"Test", "Low"});
				CHECK(GetBuiltS32(Mid0, "MInt") == 2);
				CHECK(GetBuiltS32(Low0, "LInt") == 1);
				CHECK(GetBuiltS32(Low0, "FromTop") == 3);

				// Injected via the Test.Mid that the save skipped, which is skipped again
				const FBuiltStruct* Low1 = GetBuiltSuper(Batch.Roots[1].Fixed, {"Test", "Low"});
				CHECK(GetBuiltS32(Low1, "LInt") == 4);
				CHECK(GetBuiltS32(Low1, "FromTop") == 5);

				// Injected into a new Test.Low via a new Test.Mid
				const FBuiltStruct* Low2 = GetBuiltSuper(Batch.Roots[2].Fixed, {"Test", "Low"});
				CHECK(ViewMembers(Low2).Num() == 1);
				CHECK(GetBuiltS32(Low2, "FromTop") == 6);

				const FBuiltStruct* Mid3 = GetBuiltSuper(Batch.Roots[3].Fixed, {"Test", "Mid"});
				CHECK(GetBuiltS32(Mid3, "MInt") == 8);
				CHECK(GetBuiltS32(GetBuiltSuper(Mid3, {"Test", "Low"}), "FromTop") == 9);

				// Nothing to inject
				const FBuiltStruct* Low4 = GetBuiltSuper(GetBuiltSuper(Batch.Roots[4].Fixed, {"Test", "Mid"}), {"Test", "Low"});
				CHECK(ViewMembers(Low4).Num() == 1);
				CHECK(GetBuiltS32(Low4, "LInt") == 10);
			});
		}

		SECTION("Reparent")
		{
			// Test.Top : Test.Low becomes Test.Top : Test.Mid : Test.Low. Its op makes the old super the super of its new super.
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Low = Batch.OldTypes.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Top = Batch.OldTypes.Declare("Test", "Top", {"TInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id));

				FMemberBuilder Members;
				Members.Add(Low.MemberNames[0], 1);
				Batch.BuildSuper(Members, Low);
				Members.Add(Top.MemberNames[0], 2);
				Batch.Save(Top.Id, Batch.Build(Members, Top));

				Members.Add(Top.MemberNames[0], 3);
				Batch.Save(Top.Id, Batch.Build(Members, Top));
			},
			[](FTestUpgrades Upgrades)
			{
				DeclareLineage(Upgrades.NewTypes);
				Chronicle(Upgrades.History, {"Test", "Top"}, 0, [](IOps& Ops)
				{
					FStructId Low = Ops.NameStruct({"Test", "Low"});
					FMemberList Mid = Ops.ListMembers(FTypename{"Test", "Mid"}, SuperStruct(Low));
					Ops.Add({SuperStruct(Low)}, {SuperStruct(Mid)}, [](FIns In, FOuts Out, FContext) { Out[0].StructMembers()[0].Struct() = In[0].Struct(); });
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 2);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(Batch.Roots[1].Fixed);

				// The saved Test.Low is moved as it is
				const FLooseMember& Mid = GetSuper(Batch, Batch.Roots[0]);
				CHECK(IsStructType(Mid, {"Test", "Mid"}));
				CHECK(IsSourceStruct(GetSuper(Batch, Mid)));

				// The new Test.Mid has no members of its own and is skipped when built
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[0].Fixed, {"Test", "Low"}), "LInt") == 1);
				CHECK(GetBuiltS32(Batch.Roots[0].Fixed, "TInt") == 2);

				CHECK(FindSuper(Batch, Batch.Roots[1]) == nullptr);
				CHECK(GetBuiltS32(Batch.Roots[1].Fixed, "TInt") == 3);
			});

			// Test.Top : Test.Mid : Test.Low becomes Test.Top : Test.Low. Its op takes its old super apart, keeping the MInt.
			RunUntyped([](FBatchWriter& Batch) { SaveLineage(Batch, DeclareLineage(Batch.OldTypes)); },
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Low = Upgrades.NewTypes.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Mid", {"MInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id));
				Upgrades.NewTypes.Declare("Test", "Top", {"TInt", "MInt"}, {SpecS32, SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id));

				Chronicle(Upgrades.History, {"Test", "Top"}, 0, [](IOps& Ops)
				{
					FStructId Low = Ops.NameStruct({"Test", "Low"});
					FMemberList Mid = Ops.ListMembers(FTypename{"Test", "Mid"}, ~SuperStruct(Low), ~"MInt"_S32);
					Ops.Add({SuperStruct(Mid)}, {~SuperStruct(Low), ~"MInt"_S32}, [](FIns In, FOuts Out, FContext)
					{
						FInMembers Members = In[0].StructMembers();
						Out[0].Struct() = Members[0].OptStruct();
						Out[1].S32() = Members[1].OptS32();
					});
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 5);
				for (const FUpgradedInstance& Root : Batch.Roots)
				{
					CHECK(Root.Fixed);
				}

				// The saved Test.Low is moved as it is, also the one that was saved in place of a skipped Test.Mid
				for (int32 Idx : {0, 1, 4})
				{
					const FLooseMember& Low = GetSuper(Batch, Batch.Roots[Idx]);
					CHECK(IsSourceStruct(Low));
					CHECK(IsStructType(Low, {"Test", "Low"}));
				}

				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[0].Fixed, {"Test", "Low"}), "LInt") == 1);
				CHECK(GetBuiltS32(Batch.Roots[0].Fixed, "MInt") == 2);
				CHECK(GetBuiltS32(Batch.Roots[0].Fixed, "TInt") == 3);

				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[1].Fixed, {"Test", "Low"}), "LInt") == 4);
				CHECK(FindBuilt(Batch.Roots[1].Fixed, "MInt") == nullptr);
				CHECK(GetBuiltS32(Batch.Roots[1].Fixed, "TInt") == 5);

				CHECK(ViewMembers(Batch.Roots[2].Fixed).Num() == 1);
				CHECK(GetBuiltS32(Batch.Roots[2].Fixed, "TInt") == 6);

				CHECK(!HasBuiltSuper(Batch.Roots[3].Fixed));
				CHECK(GetBuiltS32(Batch.Roots[3].Fixed, "MInt") == 8);
				CHECK(GetBuiltS32(Batch.Roots[3].Fixed, "TInt") == 9);

				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[4].Fixed, {"Test", "Low"}), "LInt") == 10);
				CHECK(GetBuiltS32(Batch.Roots[4].Fixed, "MInt") == 11);
			});
		}

		SECTION("Renamed")
		{
			// A renamed struct keeps its super
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Low = Batch.OldTypes.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& OldTop = Batch.OldTypes.Declare("Test", "OldTop", {"TInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id));

				FMemberBuilder Members;
				Members.Add(Low.MemberNames[0], 1);
				Batch.BuildSuper(Members, Low);
				Members.Add(OldTop.MemberNames[0], 2);
				Batch.Save(OldTop.Id, Batch.Build(Members, OldTop));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Low = Upgrades.NewTypes.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Top", {"TInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id));
				Chronicle(Upgrades.History, {"Test", "OldTop"}, 0, [](IOps& Ops) { Ops.Rename({"Test", "Top"}, 0); });
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(Batch.Roots[0].Type == IndexDecl({"Test", "Top"}));
				CHECK(IsSourceStruct(GetSuper(Batch, Batch.Roots[0])));
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[0].Fixed, {"Test", "Low"}), "LInt") == 1);
				CHECK(GetBuiltS32(Batch.Roots[0].Fixed, "TInt") == 2);
			});

			// A super is renamed, also where a save skipped it
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Low = Batch.OldTypes.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& OldMid = Batch.OldTypes.Declare("Test", "OldMid", {"MInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id));
				const FStructDeclaration& Top = Batch.OldTypes.Declare("Test", "Top", {"TInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(OldMid.Id));
				SaveLineage(Batch, {Low, OldMid, Top});
			},
			[](FTestUpgrades Upgrades)
			{
				DeclareLineage(Upgrades.NewTypes);
				Chronicle(Upgrades.History, {"Test", "OldMid"}, 0, [](IOps& Ops) { Ops.Rename({"Test", "Mid"}, 0); });
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 5);
				for (const FUpgradedInstance& Root : Batch.Roots)
				{
					CHECK(Root.Fixed);
				}

				CHECK(GetBuiltS32(GetBuiltSuper(GetBuiltSuper(Batch.Roots[0].Fixed, {"Test", "Mid"}), {"Test", "Low"}), "LInt") == 1);
				CHECK(IsStructType(GetSuper(Batch, Batch.Roots[1]), {"Test", "Mid"}));
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[1].Fixed, {"Test", "Low"}), "LInt") == 4);
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[3].Fixed, {"Test", "Mid"}), "MInt") == 8);
			});
		}

		SECTION("Composition")
		{
			// Test.Top stops inheriting Test.Mid and has it as a member instead. The saved super is moved as it is, and a
			// Test.Mid that the save skipped is built as a Test.Mid since only supers are skipped.
			RunUntyped([](FBatchWriter& Batch) { SaveLineage(Batch, DeclareLineage(Batch.OldTypes)); },
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Low = Upgrades.NewTypes.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Mid = Upgrades.NewTypes.Declare("Test", "Mid", {"MInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id));
				Upgrades.NewTypes.Declare("Test", "Top", {"Base", "TInt"}, {FMemberSpec(Mid.Id), SpecS32}, EMemberPresence::AllowSparse);

				Chronicle(Upgrades.History, {"Test", "Top"}, 0, [](IOps& Ops)
				{
					FStructId Mid = Ops.NameStruct({"Test", "Mid"});
					Ops.Add({SuperStruct(Mid)}, {"Base"_Struct(Mid)}, &MoveStruct);
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 5);
				for (const FUpgradedInstance& Root : Batch.Roots)
				{
					CHECK(Root.Fixed);
					CHECK(!HasBuiltSuper(Root.Fixed));
					CHECK(FindSuper(Batch, Root) == nullptr);
				}

				CHECK(IsSourceStruct(GetLoose(Batch, Batch.Roots[0], "Base")));
				const FBuiltStruct* Base0 = GetBuiltStruct(Batch.Roots[0].Fixed, "Base");
				CHECK(GetBuiltS32(Base0, "MInt") == 2);
				CHECK(GetBuiltS32(GetBuiltSuper(Base0, {"Test", "Low"}), "LInt") == 1);

				CHECK(IsSourceStruct(GetLoose(Batch, Batch.Roots[1], "Base")));
				const FBuiltStruct* Base1 = GetBuiltStruct(Batch.Roots[1].Fixed, "Base");
				CHECK(ViewMembers(Base1).Num() == 1);
				CHECK(GetBuiltS32(GetBuiltSuper(Base1, {"Test", "Low"}), "LInt") == 4);

				CHECK(FindBuilt(Batch.Roots[2].Fixed, "Base") == nullptr);
				CHECK(GetBuiltS32(Batch.Roots[2].Fixed, "TInt") == 6);
			});

			// Test.Top starts to inherit the Test.Low that it had as a member
			RunUntyped([](FBatchWriter& Batch)
			{
				const FStructDeclaration& Low = Batch.OldTypes.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Top = Batch.OldTypes.Declare("Test", "Top", {"Base", "TInt"}, {FMemberSpec(Low.Id), SpecS32}, EMemberPresence::AllowSparse);

				FMemberBuilder Members;
				Members.Add(Low.MemberNames[0], 1);
				FMemberBuilder Outer;
				Outer.AddStruct(Top.MemberNames[0], Low.Id, Batch.Build(Members, Low));
				Outer.Add(Top.MemberNames[1], 2);
				Batch.Save(Top.Id, Batch.Build(Outer, Top));
			},
			[](FTestUpgrades Upgrades)
			{
				const FStructDeclaration& Low = Upgrades.NewTypes.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Top", {"TInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id));

				Chronicle(Upgrades.History, {"Test", "Top"}, 0, [](IOps& Ops)
				{
					FStructId Low = Ops.NameStruct({"Test", "Low"});
					Ops.Add({"Base"_Struct(Low)}, {SuperStruct(Low)}, &MoveStruct);
				});
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed);
				CHECK(IsSourceStruct(GetSuper(Batch, Batch.Roots[0])));
				CHECK(GetBuiltS32(GetBuiltSuper(Batch.Roots[0].Fixed, {"Test", "Low"}), "LInt") == 1);
				CHECK(GetBuiltS32(Batch.Roots[0].Fixed, "TInt") == 2);
			});
		}

		SECTION("Mismatches")
		{
			static const auto SaveTopOfLow = [](FBatchWriter& Batch)
			{
				const FStructDeclaration& Low = Batch.OldTypes.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Top = Batch.OldTypes.Declare("Test", "Top", {"TInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Low.Id));

				FMemberBuilder Members;
				Members.Add(Low.MemberNames[0], 1);
				Batch.BuildSuper(Members, Low);
				Members.Add(Top.MemberNames[0], 2);
				Batch.Save(Top.Id, Batch.Build(Members, Top));
			};

			// Without an upgrade the saved super isn't the super that Test.Top now inherits
			RunUntyped([](FBatchWriter& Batch) { SaveTopOfLow(Batch); },
			[](FTestUpgrades Upgrades)
			{
				Upgrades.NewTypes.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				const FStructDeclaration& Other = Upgrades.NewTypes.Declare("Test", "Other", {"OInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Top", {"TInt"}, {SpecS32}, EMemberPresence::AllowSparse, ToOptional(Other.Id));
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed == nullptr);
				CHECK(Batch.Roots[0].Mismatch == EMismatch::Inners);
				const FLooseMember& Super = GetSuper(Batch, Batch.Roots[0]);
				CHECK(GetMismatch(Super) == EMismatch::Type);
				CHECK(IsStructType(Super, {"Test", "Low"}));
				CHECK(GetS32(GetLoose(Batch, Batch.Roots[0], "TInt")) == 2);
			});

			// ...nor does Test.Top have a super when it no longer inherits anything
			RunUntyped([](FBatchWriter& Batch) { SaveTopOfLow(Batch); },
			[](FTestUpgrades Upgrades)
			{
				Upgrades.NewTypes.Declare("Test", "Low", {"LInt"}, {SpecS32}, EMemberPresence::AllowSparse);
				Upgrades.NewTypes.Declare("Test", "Top", {"TInt"}, {SpecS32}, EMemberPresence::AllowSparse);
			},
			[](FUpgradedBatch Batch)
			{
				REQUIRE(Batch.Roots.Num() == 1);
				CHECK(Batch.Roots[0].Fixed == nullptr);
				CHECK(GetMismatch(GetSuper(Batch, Batch.Roots[0])) == EMismatch::Surplus);
			});
		}
	}

	SECTION("Unknowns")
	{
	}
	
	SECTION("Extraction")
	{
		TScopedStructBinding<FOne, FDefaultRuntime> One;
		TScopedStructBinding<FTwo, FDefaultRuntime> Two;
		TScopedStructBinding<FTwoTwo, FDefaultRuntime> TwoTwo;
		TScopedStructBinding<FThree, FDefaultRuntime> Three;

		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		TScopedStructUpgradeBinding<FExtractB> Extract2(*History);
		Run(*History,
			[](FBatchSaver& Batch)
			{
				Batch.Save(FExtractA{.One = {2}, .Split = {3, 4}, .Nested = {{5,6}, {7,8}}, .AoS = {{10,11}, {12, 13}}, .Pieces = {20, 21, 22}});
				Batch.Save(FExtractA{.AoS = {{1}, {2}, {3}}});
				Batch.Save(FExtractA{});
			}, 
			[](FBatchLoader& Batch)
			{
				FExtractB B0 = Batch.Load<FExtractB>(0);
				FExtractB B1 = Batch.Load<FExtractB>(1);
				FExtractB B2 = Batch.Load<FExtractB>(2);
				CHECK(B0 == FExtractB{.One = {0}, .Ten = 20, .Split = {3,0}, .SplitB = 4,
					.NestedXBYA = {{0,6}, {7,0}}, .NestedXAYB = {5,8}, .AoS = {{0,11}, {0, 13}},
					.PiecesCD = {20, 21}, .PiecesE = 22});
				CHECK(B1 == FExtractB{.AoS = {{}, {}, {}}});
				CHECK(B2 == FExtractB{});
			});
	}

	SECTION("Items")
	{
		// The structs of a range are upgraded a step at a time like a single struct, also what remains of a decomposed range
		FHistoryPtr History = MakeHistory(GDeltaDeclarations, GIds);
		TScopedStructUpgradeBinding<FBits> Bits(*History);
		TScopedStructUpgradeBinding<FPair> Pair(*History);
		TScopedStructUpgradeBinding<FRows> Rows(*History);
		Run(*History,
			[](FBatchSaver& Batch)
			{
				Batch.Bind<FBools>();
				Batch.Bind<FPairOld>();
				Batch.Bind<FBagOld>();
				Batch.Save(FRowsOld{.Rows = {{true, false}, {false, true}, {true, true}}, .Grid = {{{true, false}}, {}, {{false, true}, {true, true}}},
									.Pairs = {{1, 10}, {2, 20}}, .Single = {0, 30}, .Firsts = {{0, 40}, {0, 50}}, .Bag = {{{0, 70}, {0, 90}}}, .Old = 5});
				Batch.Save(FRowsOld{.Rows = {{true, true}}});
			},
			[](FBatchLoader& Batch)
			{
				CHECK(Batch.Load<FRows>(0) == FRows{.Rows = {{8}, {4}, {12}}, .Grid = {{{8}}, {}, {{4}, {12}}}, .Pairs = {{20}, {40}}, .As = {1, 2}, .Singles = {{60}}, .First = {80}, .Bagged = {{140}, {180}}, .New = 5});
				CHECK(Batch.Load<FRows>(1) == FRows{.Rows = {{12}}});
			});
	}

	SECTION("Mismatches")
	{
		RunUntyped([](FBatchWriter& Batch)
		{
			const FStructDeclaration& InputDecl = Batch.OldTypes.Declare("Test", "Input", {"A","B","X"}, {SpecF64, SpecF32, SpecF32}, EMemberPresence::AllowSparse);
			const FStructDeclaration& MismatchDecl = Batch.OldTypes.Declare("Test", "Mismatch", 
				{"UnusedOld", "Unknown", "Mistyped", "Ok", "Inputs"}, 
				{SpecS32,	SpecS32,	SpecS32,	SpecS32, FMemberSpec(InputDecl.Id)}, EMemberPresence::AllowSparse);

			FMemberBuilder Members;
			Members.Add(MismatchDecl.MemberNames[1], 123);	// Unknown
			Members.Add(MismatchDecl.MemberNames[2], 456);	// Mistyped
			Members.Add(MismatchDecl.MemberNames[3], 789);	// Ok

			FMemberBuilder Inputs;
			Inputs.Add(GIds.IndexMemberLiteral("A"), 1.0);	// Wrong type
			Inputs.Add(GIds.IndexMemberLiteral("B"), 2.0f); // Ok
			Inputs.Add(GIds.IndexMemberLiteral("X"), 3.0f); // Surplus
															// C is missing			
			Members.AddStruct(MismatchDecl.MemberNames[4], InputDecl.Id, Batch.Build(Inputs, InputDecl));

			Batch.Save(MismatchDecl.Id, Batch.Build(Members, MismatchDecl));
		}, 
		[](FTestUpgrades Upgrades)
		{
			// First declare types
			const FStructDeclaration& InputDecl = Upgrades.NewTypes.Declare("Test", "Input", {"A","B","C"}, {SpecF32, SpecF32, SpecF32}, EMemberPresence::AllowSparse);
			const FStructDeclaration& MismatchDecl = Upgrades.NewTypes.Declare("Test", "Mismatch", 
				{"Duplicate", "Mistyped", "Ok",	"Inputs"}, 
				{SpecS32,		SpecS64, SpecS32, FMemberSpec(InputDecl.Id)}, EMemberPresence::AllowSparse);
		
			FChronicles MismatchChronicles(Upgrades.History, MismatchDecl.Id);
			IOps& MismatchOps = *MismatchChronicles.CreateVersion({"Test", "Mismatch"}, 0);

			// Add two ops which both reemit Ok but also emit one Duplicate
			MismatchOps.Add({"Ok"_S32}, {"Ok"_S32, "Duplicate"_S32}, [](FIns In, FOuts Out, FContext Ctx)
			{
				Out[0].S32() = In[0].S32();
				Out[1].S32() = 111;
			});

			MismatchOps.Add({"Ok"_S32}, {"Ok"_S32, "Duplicate"_S32}, [](FIns In, FOuts Out, FContext Ctx)
			{
				Out[0].S32() = In[0].S32();
				Out[1].S32() = 222;
			});
			
			FStructId InputId = MismatchOps.NameStruct({"Test", "Input"});
			FMemberList ABC = MismatchOps.ListMembers(InputId, "A"_F32, "B"_F32, "C"_F32);
			MismatchOps.Add({"Inputs"_Struct(ABC)}, {}, [](FIns In, FOuts Out, FContext)
				{
					CHECK(false); // Shouldn't execute op with mismatching inputs
				});

			MismatchChronicles.CommitVersion(&MismatchOps);

			// Test.Input chronicles are missing X -> C rename and A's F64 ->F32 conversion
			FChronicles InputChronicles(Upgrades.History, InputDecl.Id);
			IOps& InputOps = *InputChronicles.CreateVersion({"Test", "Input"}, 0);
			InputChronicles.CommitVersion(&InputOps);
		}, 
		[](FUpgradedBatch Batch)
		{
			CHECK(Batch.Roots.Num() == 1);
			CHECK(Batch.Roots[0].Fixed == nullptr);
			CHECK(Batch.Roots[0].Loose.Num() == 6);
		
			FDeclId MismatchId = Batch.Roots[0].Type;
			TConstArrayView<FLooseMember> Members = Batch.Roots[0].Loose;

			//TArray<FAnsiString> MemberNames;
			//for (FLooseMember Member : Members)
			//{
			//	MemberNames.Emplace(Batch.ResolveName(MismatchId, Member));
			//}

			// Matching members come first
			// Mismatching member order doesn't matter, this is a hacky test of a temporary / ad-hoc API
			CHECK(Batch.ResolveName(MismatchId, Members[0]) == "Ok");
			CHECK(Batch.ResolveName(MismatchId, Members[1]) == "Duplicate"); 
			CHECK(Batch.ResolveName(MismatchId, Members[2]) == "Unknown");
			CHECK(Batch.ResolveName(MismatchId, Members[3]) == "Mistyped");
			CHECK(Batch.ResolveName(MismatchId, Members[4]) == "Duplicate");
			CHECK(Batch.ResolveName(MismatchId, Members[5]) == "Inputs");

			// 222 is given first despite 111 being output first due to current greedy execution that might change
			CHECK(Members[0].GetValue().Meta.Mismatch == EMismatch::No);
			CHECK(Members[0].GetValue().Data.Arithmetic == 789);
			CHECK(Members[1].GetValue().Meta.Mismatch == EMismatch::Duplicate);
			CHECK(Members[1].GetValue().Data.Arithmetic == 222);				
			CHECK(Members[2].GetValue().Meta.Mismatch == EMismatch::Surplus);
			CHECK(Members[2].GetValue().Data.Arithmetic == 123);
			CHECK(Members[3].GetValue().Meta.Mismatch == EMismatch::Type);
			CHECK(Members[3].GetValue().Data.Arithmetic == 456);
			CHECK(Members[4].GetValue().Meta.Mismatch == EMismatch::Duplicate);
			CHECK(Members[4].GetValue().Data.Arithmetic == 111);
			CHECK(Members[5].GetValue().Meta.Mismatch == EMismatch::Remains);

			FLooseMember Inputs = Members[5];
			CHECK(Inputs.GetType().IsStruct());

			FDeclId InputId = Inputs.GetType().InnermostId.Get().AsStructDeclId();
			TConstArrayView64<FLooseMember> Inners(Inputs.GetValue().Data.Struct.Loose, Inputs.GetValue().Meta.Num);
			CHECK(Inners.Num() == 4);
			CHECK(Batch.ResolveName(InputId, Inners[0]) == "B");
			CHECK(Batch.ResolveName(InputId, Inners[1]) == "A");
			CHECK(Batch.ResolveName(InputId, Inners[2]) == "X");
			CHECK(Batch.ResolveName(InputId, Inners[3]) == "C");

			CHECK(Inners[0].GetValue().Meta.Mismatch == EMismatch::No);
			CHECK(Inners[1].GetValue().Meta.Mismatch == EMismatch::Type);
			CHECK(Inners[2].GetValue().Meta.Mismatch == EMismatch::Surplus);
			CHECK(Inners[3].GetValue().Meta.Mismatch == EMismatch::Missing);
		});

		// Test.Mixed has a member that is too old to upgrade, one that is newer than its declaration, one of a struct
		// that is neither declared nor has upgrades, and an op that only gets one of its two inputs
		RunUntyped([](FBatchWriter& Batch)
		{
			const FStructDeclaration& Aged = Batch.OldTypes.Declare("Test", "Aged", {"V"}, {SpecS32}, EMemberPresence::AllowSparse);
			const FStructDeclaration& Newer = Batch.OldTypes.Declare("Test", "Newer", {"V"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 3);
			const FStructDeclaration& Gone = Batch.OldTypes.Declare("Test", "Gone", {"V"}, {SpecS32}, EMemberPresence::AllowSparse);
			const FStructDeclaration& Mixed = Batch.OldTypes.Declare("Test", "Mixed", {"Aged", "Newer", "Gone", "P", "Q"},
				{FMemberSpec(Aged.Id), FMemberSpec(Newer.Id), FMemberSpec(Gone.Id), SpecS32, SpecS32}, EMemberPresence::AllowSparse);

			FMemberBuilder Members;
			FMemberBuilder Outer;
			Members.Add(Aged.MemberNames[0], 1);
			Outer.AddStruct(Mixed.MemberNames[0], Aged.Id, Batch.Build(Members, Aged));
			Members.Add(Newer.MemberNames[0], 2);
			Outer.AddStruct(Mixed.MemberNames[1], Newer.Id, Batch.Build(Members, Newer));
			Members.Add(Gone.MemberNames[0], 3);
			Outer.AddStruct(Mixed.MemberNames[2], Gone.Id, Batch.Build(Members, Gone));
			Outer.Add(Mixed.MemberNames[3], 4);
			Batch.Save(Mixed.Id, Batch.Build(Outer, Mixed));
		},
		[](FTestUpgrades Upgrades)
		{
			const FStructDeclaration& Aged = Upgrades.NewTypes.Declare("Test", "Aged", {"V"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 2);
			const FStructDeclaration& Newer = Upgrades.NewTypes.Declare("Test", "Newer", {"V"}, {SpecS32}, EMemberPresence::AllowSparse, NoId, 2);
			Upgrades.NewTypes.Declare("Test", "Mixed", {"Aged", "Newer", "R"}, {FMemberSpec(Aged.Id), FMemberSpec(Newer.Id), SpecS32}, EMemberPresence::AllowSparse);

			// The upgrades of the aged struct start at version 1
			Chronicle(Upgrades.History, {"Test", "Aged"}, 1, [](IOps& Ops) { Ops.Bump(2); });
			Chronicle(Upgrades.History, {"Test", "Mixed"}, 0, [](IOps& Ops)
			{
				Ops.Add({"P"_S32, "Q"_S32}, {"R"_S32}, [](FIns, FOuts, FContext) { CHECK(false); });
			});
		},
		[](FUpgradedBatch Batch)
		{
			REQUIRE(Batch.Roots.Num() == 1);
			CHECK(Batch.Roots[0].Fixed == nullptr);
			CHECK(Batch.Roots[0].Mismatch == EMismatch::Inners);
			CHECK(GetMismatch(GetLoose(Batch, Batch.Roots[0], "Aged")) == EMismatch::Outdated);
			CHECK(GetMismatch(GetLoose(Batch, Batch.Roots[0], "Newer")) == EMismatch::Future);
			CHECK(GetMismatch(GetLoose(Batch, Batch.Roots[0], "Gone")) == EMismatch::Unknown);
			CHECK(GetMismatch(GetLoose(Batch, Batch.Roots[0], "P")) == EMismatch::Stranded);
			CHECK(GetMismatch(GetLoose(Batch, Batch.Roots[0], "Q")) == EMismatch::Missing);
		});
	}

	SECTION("Defaults")
	{
	}
}

} // namespace Ness::Upgrade::Test
#endif // WITH_TESTS
