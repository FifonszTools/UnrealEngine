// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/PackedDataTest.h"

#include "QueryEngine/PackedData.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"
#include "QueryEngine/QueryHash.h"
#include "QueryEngine/QueryRegistry.h"
#include "QueryEngine/QuerySession.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/UnrealMemory.h"
#include "Misc/CString.h"
#include "NessCtti.h"

#include <new>

// Types with padding between members and at the end, every kind of offset pointer, and a type that reaches and owns itself.

struct FPackTestLeaf
{
	uint8 Tag = 0;
	uint32 Value = 0;
	FOffsetString Name;
	uint16 Small = 0;

	bool operator==(const FPackTestLeaf& Other) const { return Tag == Other.Tag && Value == Other.Value && Name == Other.Name && Small == Other.Small; }
};
NESS_REFLECT_STRUCT(, FPackTestLeaf, void, Tag, Value, Name, Small);

struct FPackTestNode
{
	FOffsetString Name;
	bool bFlag = false;
	TOffsetArray<FPackTestLeaf> Leaves;
	TOffsetArray<FPackTestNode> Children;
	TOffsetRef<FPackTestLeaf> Favorite;
	TOffsetPtr<FPackTestNode> Next;
	TQueryHandle<FPackTestLeaf> Handle;
	uint16 Small = 0;

	bool operator==(const FPackTestNode& Other) const
	{
		const bool bSameFavorite = Favorite ? (Other.Favorite && *Favorite == *Other.Favorite) : !Other.Favorite;
		return Name == Other.Name && bFlag == Other.bFlag && Leaves == Other.Leaves && Children == Other.Children && bSameFavorite && Next == Other.Next && Handle == Other.Handle && Small == Other.Small;
	}
};
NESS_REFLECT_STRUCT(, FPackTestNode, void, Name, bFlag, Leaves, Children, Favorite, Next, Handle, Small);

struct FPackTestRoot
{
	static constexpr bool bUsesPackedSerializer = true;

	int64 Id = 0;
	FPackTestNode Tree;
	TOffsetArray<int32> Numbers;
	FPackTestLeaf Inline[2];
	TOffsetRef<FPackTestNode> FirstChild;
	TOffsetRef<uint32> LeafValue;
	TOffsetRef<FOffsetString> LeafName;
	TOffsetPtr<FPackTestLeaf> Shared;
	TOffsetArray<FOffsetString> Words;
	TOffsetArray<int32> None;
	uint8 Last = 0;

	bool operator==(const FPackTestRoot& Other) const
	{
		return Id == Other.Id && Tree == Other.Tree && Numbers == Other.Numbers && Inline[0] == Other.Inline[0] && Inline[1] == Other.Inline[1]
			&& *FirstChild == *Other.FirstChild && *LeafValue == *Other.LeafValue && *LeafName == *Other.LeafName && Shared == Other.Shared && Words == Other.Words && None == Other.None && Last == Other.Last;
	}
};
NESS_REFLECT_STRUCT(, FPackTestRoot, void, Id, Tree, Numbers, Inline, FirstChild, LeafValue, LeafName, Shared, Words, None, Last);

// The same but for the name of a member of the item both reach through a pointer and an array
struct FPackTestItem
{
	int32 Value = 0;
};
NESS_REFLECT_STRUCT(, FPackTestItem, void, Value);

struct FPackTestItemVariant
{
	int32 Count = 0;
};
NESS_REFLECT_STRUCT(, FPackTestItemVariant, void, Count);

struct FPackTestHolder
{
	TOffsetPtr<TOffsetArray<FPackTestItem>> Items;
};
NESS_REFLECT_STRUCT(, FPackTestHolder, void, Items);

struct FPackTestHolderVariant
{
	TOffsetPtr<TOffsetArray<FPackTestItemVariant>> Items;
};
NESS_REFLECT_STRUCT(, FPackTestHolderVariant, void, Items);

// The same members reflected in the same order, at other offsets. Ness sees no difference but the name.
struct FPackTestOrder
{
	int32 A = 0;
	int32 B = 0;
};
NESS_REFLECT_STRUCT(, FPackTestOrder, void, A, B);

struct FPackTestOrderSwapped
{
	int32 B = 0;
	int32 A = 0;
};
NESS_REFLECT_STRUCT(, FPackTestOrderSwapped, void, A, B);

struct FPackTestOrderHolder
{
	TOffsetArray<FPackTestOrder> Items;
};
NESS_REFLECT_STRUCT(, FPackTestOrderHolder, void, Items);

struct FPackTestOrderSwappedHolder
{
	TOffsetArray<FPackTestOrderSwapped> Items;
};
NESS_REFLECT_STRUCT(, FPackTestOrderSwappedHolder, void, Items);

// An array with room for Num items, whose memory is filled with Dirt, so that the padding of its items is.
template <typename T>
static void ReserveDirty(TOffsetArray<T>& Array, int32 Num, uint8 Dirt)
{
	Array.Reserve(Num);
	FMemory::Memset(Array.GetData(), Dirt, static_cast<SIZE_T>(Num) * sizeof(T));
}

static FPackTestLeaf MakeTestLeaf(uint8 Tag, uint32 Value, FUtf8StringView Name)
{
	FPackTestLeaf Leaf;
	Leaf.Tag = Tag;
	Leaf.Value = Value;
	Leaf.Name = FOffsetString(Name);
	Leaf.Small = static_cast<uint16>(Value * 3);
	return Leaf;
}

// The same value whatever Dirt and Slack are
static void FillTestRoot(FPackTestRoot& Root, uint8 Dirt, int32 Slack)
{
	Root.Shared.Emplace(MakeTestLeaf(9, 900, UTF8TEXTVIEW("shared")));

	Root.Id = 0x0123456789abcdefll;
	Root.Last = 0x5a;
	Root.Inline[0] = MakeTestLeaf(1, 10, UTF8TEXTVIEW("inline zero"));
	Root.Inline[1] = MakeTestLeaf(2, 20, UTF8TEXTVIEW(""));

	ReserveDirty(Root.Numbers, 5 + Slack, Dirt);
	for (int32 Number = 0; Number < 5; ++Number)
	{
		Root.Numbers.Add(Number * Number);
	}

	ReserveDirty(Root.Words, 3 + Slack, Dirt);
	Root.Words.Emplace(UTF8TEXTVIEW("alpha"));
	Root.Words.Emplace(UTF8TEXTVIEW(""));
	Root.Words.Emplace(UTF8TEXTVIEW("a longer word than the others"));

	FPackTestNode& Tree = Root.Tree;
	Tree.Name = FOffsetString(UTF8TEXTVIEW("tree"));
	Tree.bFlag = true;
	Tree.Small = 77;
	Tree.Handle.Identity = FQueryHash::HashBuffer("handle", 6);

	ReserveDirty(Tree.Leaves, 3 + Slack, Dirt);
	Tree.Leaves.Add(MakeTestLeaf(3, 30, UTF8TEXTVIEW("leaf a")));
	Tree.Leaves.Add(MakeTestLeaf(4, 40, UTF8TEXTVIEW("leaf b")));
	Tree.Leaves.Add(MakeTestLeaf(5, 50, UTF8TEXTVIEW("leaf c")));

	ReserveDirty(Tree.Children, 2 + Slack, Dirt);
	for (int32 ChildIndex = 0; ChildIndex < 2; ++ChildIndex)
	{
		FPackTestNode& Child = Tree.Children[Tree.Children.Emplace()];
		Child.Name = FOffsetString(ChildIndex == 0 ? UTF8TEXTVIEW("child zero") : UTF8TEXTVIEW("child one"));
		Child.Small = static_cast<uint16>(100 + ChildIndex);
		ReserveDirty(Child.Leaves, 1 + Slack, Dirt);
		Child.Leaves.Add(MakeTestLeaf(static_cast<uint8>(6 + ChildIndex), 60, UTF8TEXTVIEW("grandchild leaf")));

		FPackTestNode& Grandchild = Child.Children[Child.Children.Emplace()];
		Grandchild.Name = FOffsetString(UTF8TEXTVIEW("grandchild"));
		Grandchild.bFlag = ChildIndex == 1;
	}

	// A value a node owns, of its own type
	FPackTestNode& Next = Tree.Next.Emplace();
	Next.Name = FOffsetString(UTF8TEXTVIEW("next"));
	Next.Small = 5;

	// To an item of an array, a value inside the root, and a value a pointer owns. One from inside an owned value.
	Tree.Favorite = &Tree.Leaves[1];
	Root.FirstChild = &Tree.Children[0];
	Tree.Children[0].Favorite = Root.Shared.Get();
	Tree.Children[1].Favorite = &Root.Inline[1];
	Next.Favorite = &Tree.Leaves[2];

	// To a member of an item of an array, and to one that has an array, in an array of an item of an array
	Root.LeafValue = &Tree.Leaves[2].Value;
	Root.LeafName = &Tree.Children[1].Leaves[0].Name;
}

// A root on memory filled with Dirt
struct FDirtyTestRoot
{
	FDirtyTestRoot(uint8 Dirt, int32 Slack)
	{
		FMemory::Memset(RootMemory, Dirt, sizeof(RootMemory));
		Root = new (RootMemory) FPackTestRoot();
		FillTestRoot(*Root, Dirt, Slack);
	}

	~FDirtyTestRoot()
	{
		Root->~FPackTestRoot();
	}

	alignas(FPackTestRoot) uint8 RootMemory[sizeof(FPackTestRoot)];
	FPackTestRoot* Root = nullptr;
};

static bool IsInside(const void* Address, const TArray64<uint8>& Bytes)
{
	return Address >= Bytes.GetData() && Address < Bytes.GetData() + Bytes.Num();
}

// A key with padding after Kind and after Index
struct FPackTestKey
{
	uint8 Kind = 0;
	uint64 Id = 0;
	int32 Index = 0;
	FOffsetString Name;
};
NESS_REFLECT_STRUCT(, FPackTestKey, void, Kind, Id, Index, Name);

// The hash of a key built in memory that holds Dirt
static FQueryHash HashDirtyTestKey(uint8 Dirt, int32 Index)
{
	alignas(FPackTestKey) uint8 Memory[sizeof(FPackTestKey)];
	FMemory::Memset(Memory, Dirt, sizeof(Memory));
	FPackTestKey* Key = new (Memory) FPackTestKey;
	Key->Kind = 3;
	Key->Id = 7;
	Key->Index = Index;
	Key->Name = FOffsetString("name");

	FHandleKeyHasher Hasher;
	Hasher.Add(*Key);
	Key->~FPackTestKey();
	return Hasher.Finalize();
}

bool RunPackedDataTest(TArray<FString>& OutLines)
{
	bool bPassed = true;
	const auto Check = [&OutLines, &bPassed](bool bCondition, const TCHAR* What)
	{
		if (!bCondition)
		{
			OutLines.Add(FString::Printf(TEXT("FAILED: %s"), What));
			bPassed = false;
		}
	};

	const FDirtyTestRoot First(0xcd, 0);
	const FDirtyTestRoot Second(0x37, 7);
	Check(*First.Root == *Second.Root, TEXT("the two values built are equal"));

	const TArray64<uint8> Packed = PackData(*First.Root);
	const TArray64<uint8> PackedSecond = PackData(*Second.Root);
	Check(Packed == PackedSecond, TEXT("equal values built on different memory pack to equal bytes"));

	const FPackTestRoot* View = ViewPackedData<FPackTestRoot>(MakeMemoryView(Packed));
	Check(*View == *First.Root, TEXT("the packed value equals the value packed"));
	Check(View->Tree.Leaves.IsPacked() && View->FirstChild.IsPacked() && View->Words[2].Text.IsPacked(), TEXT("the pointers of the packed value are packed"));
	Check(IsInside(View->Tree.Children[1].Children[0].Name.Text.GetData(), Packed), TEXT("a nested array is inside the packed bytes"));
	Check(View->None.Num() == 0 && View->None.GetData() == nullptr, TEXT("an array with no items packs as null"));

	Check(View->Tree.Favorite.Get() == &View->Tree.Leaves[1], TEXT("a pointer to an array item points at the packed item"));
	Check(View->FirstChild.Get() == &View->Tree.Children[0], TEXT("a pointer to a struct array item points at the packed item"));
	Check(View->Tree.Children[1].Favorite.Get() == &View->Inline[1], TEXT("a pointer into the root points into the packed root"));
	Check(View->Shared.Get() == View->Tree.Children[0].Favorite.Get() && IsInside(View->Shared.Get(), Packed), TEXT("a pointer to a value another pointer owns points at the packed value"));
	Check(View->Tree.Next.IsPacked() && IsInside(View->Tree.Next.Get(), Packed) && View->Tree.Next->Name.ToView() == UTF8TEXTVIEW("next"), TEXT("a value a pointer owns is packed"));
	Check(View->Tree.Next->Favorite.Get() == &View->Tree.Leaves[2], TEXT("a pointer in an owned value points at the packed item"));
	Check(View->LeafValue.Get() == &View->Tree.Leaves[2].Value && *View->LeafValue == 50, TEXT("a pointer to a member of an array item points at the member of the packed item"));
	Check(View->LeafName.Get() == &View->Tree.Children[1].Leaves[0].Name && View->LeafName->ToView() == UTF8TEXTVIEW("grandchild leaf"), TEXT("a pointer to a string member of a nested array item points at the packed member"));

	// Somewhere else, and the first bytes gone
	{
		TArray64<uint8> Moved;
		Moved.AddUninitialized(64);
		Moved.Append(Packed);
		TArray64<uint8> Elsewhere = Packed;
		const FPackTestRoot* MovedView = ViewPackedData<FPackTestRoot>(MakeMemoryView(Elsewhere));
		Check(MovedView != View && *MovedView == *First.Root, TEXT("packed bytes read the same at another address"));
		Check(IsInside(MovedView->Tree.Favorite.Get(), Elsewhere), TEXT("pointers of moved bytes point into the moved bytes"));

		const TArray64<uint8> PackedAgain = PackData(*MovedView);
		Check(PackedAgain == Packed, TEXT("packing a packed value gives the same bytes"));
	}

	// A copy out of the packed bytes is an ordinary value
	{
		FPackTestNode Copy = View->Tree;
		Check(!Copy.Leaves.IsPacked() && !IsInside(Copy.Leaves.GetData(), Packed), TEXT("a copy of a packed array has its own items"));
		Check(!Copy.Next.IsPacked() && !IsInside(Copy.Next.Get(), Packed), TEXT("a copy of a packed owning pointer has its own value"));
		Check(Copy == View->Tree, TEXT("a copy of a packed value equals it"));
		Copy.Leaves.Add(MakeTestLeaf(8, 80, UTF8TEXTVIEW("added")));
		Check(Copy.Leaves.Num() == 4 && !(Copy == View->Tree), TEXT("a copy of a packed value can change"));
	}

	// A change of the value changes the bytes
	{
		FDirtyTestRoot Changed(0xcd, 0);
		Changed.Root->Tree.Children[1].Leaves[0].Value += 1;
		Check(PackData(*Changed.Root) != Packed, TEXT("a different value packs to different bytes"));
	}

	// The schema reaches through the offset types: the root differs from the variant only in a leaf that both reach
	// through an array of nodes.
	const FQueryHash SchemaHash = TDataItemType<FPackTestRoot>.GetSchemaHash();
	Check(!SchemaHash.IsZero() && SchemaHash == HashPackedSchema<FPackTestRoot>(), TEXT("the schema hash is stable"));
	Check(SchemaHash != HashNessSchema<FPackTestRoot>(), TEXT("the schema hash of a packed type says that it is packed"));
	Check(HashNessSchema<FPackTestRoot>() != HashNessSchema<FPackTestNode>(), TEXT("different types have different schema hashes"));
	Check(HashNessSchema<FPackTestHolder>() != HashNessSchema<FPackTestHolderVariant>(), TEXT("the schema hash covers what an offset array reaches"));

	// With the Ness part the same, the layout alone makes the difference
	Check(HashPackedSchemaUntyped(SchemaHash, GetPackedType<FPackTestOrder>()) != HashPackedSchemaUntyped(SchemaHash, GetPackedType<FPackTestOrderSwapped>()),
		TEXT("the schema hash covers the order of the members in the struct"));
	Check(HashPackedSchemaUntyped(SchemaHash, GetPackedType<FPackTestOrderHolder>()) != HashPackedSchemaUntyped(SchemaHash, GetPackedType<FPackTestOrderSwappedHolder>()),
		TEXT("the schema hash covers the layout of what an offset array reaches"));
	Check(HashPackedSchemaUntyped(SchemaHash, GetPackedType<FPackTestOrder>()) == HashPackedSchemaUntyped(SchemaHash, GetPackedType<FPackTestOrder>()),
		TEXT("the layout part of the schema hash is stable"));

	// The array as TArray
	{
		TOffsetArray<int32> Numbers;
		Numbers = {5, 3, 9};
		Check(Numbers.Add(1) == 3 && Numbers.Num() == 4 && Numbers.Last() == 1, TEXT("Add gives the index of the item"));
		Numbers.InsertDefaulted(1);
		Numbers.RemoveAt(0);
		Check(Numbers == TOffsetArray<int32>(TArray<int32>({0, 3, 9, 1})), TEXT("InsertDefaulted and RemoveAt move the items after them"));
		Numbers.Append(TArray<int32>({4, 4, 2}));
		Check(Numbers.RemoveAll([](int32 Number) { return Number == 4 || Number == 0; }) == 3, TEXT("RemoveAll gives the number removed"));
		Numbers.Sort([](int32 A, int32 B) { return A < B; });
		Check(Numbers == TOffsetArray<int32>(TArray<int32>({1, 2, 3, 9})) && Numbers.Contains(3) && !Numbers.Contains(4), TEXT("Sort and Contains"));
		Check(Numbers.AddUnique(2) == 1 && Numbers.AddUnique(8) == 4, TEXT("AddUnique gives the index of the item"));
		Numbers.SetNum(6);
		Check(Numbers.Num() == 6 && Numbers[5] == 0 && Numbers.AddDefaulted_GetRef() == 0, TEXT("SetNum and AddDefaulted make default items"));
		Numbers.Empty();
		Check(Numbers.ToArray().IsEmpty() && TConstArrayView<int32>(Numbers).IsEmpty(), TEXT("an empty array is an empty TArray and view"));

		// Assigned more than once, as a result is in a loop
		TOffsetArray<FOffsetString> Words;
		for (int32 Round = 0; Round < 3; ++Round)
		{
			Words = View->Words;
		}
		Check(!Words.IsPacked() && Words == View->Words && Words.Num() == First.Root->Words.Num(), TEXT("an array assigned from a packed one has its own items"));
		Words = TArray<uLang::CUTF8String>({uLang::CUTF8String("b"), uLang::CUTF8String("a")});
		Words.Sort([](const FOffsetString& A, const FOffsetString& B) { return A < B; });
		Check(Words.Num() == 2 && Words[0] == "a" && Words[1] == uLang::CUTF8String("b"), TEXT("an array of strings is made from a TArray of uLang strings"));
	}

	// The string as uLang::CUTF8String
	{
		const FOffsetString Text("abcde");
		Check(Text.ByteLen() == 5 && Text.IsFilled() && FCStringAnsi::Strcmp(Text.AsCString(), "abcde") == 0 && Text.ToView() == UTF8TEXTVIEW("abcde"), TEXT("a string reads as a C string and has no terminator in its length"));
		const uLang::CUTF8String Copy = Text;
		Check(Copy == "abcde" && Text == Copy && Text.ToStringView() == Copy.ToStringView(), TEXT("a string equals the uLang string made from it"));
		Check(FOffsetString("a") < FOffsetString("b") && !(FOffsetString("b") < uLang::CUTF8String("a")), TEXT("strings are ordered as uLang strings are"));
		Check(FOffsetString().IsEmpty() && FOffsetString("").IsEmpty() && FOffsetString() == "" && FCStringAnsi::Strlen(FOffsetString().AsCString()) == 0, TEXT("an empty string has no memory and reads as an empty C string"));

		const TArray64<uint8> PackedText = PackDataUntyped(&Text, GetPackedType<FOffsetString>());
		const FOffsetString* TextView = ViewPackedData<FOffsetString>(MakeMemoryView(PackedText));
		Check(TextView->Text.IsPacked() && *TextView == "abcde" && FCStringAnsi::Strcmp(TextView->AsCString(), "abcde") == 0, TEXT("a packed string reads as a C string where it is"));
	}

	// The key of a handle
	{
		Check(HashDirtyTestKey(0xaa, 1) == HashDirtyTestKey(0x55, 1), TEXT("the padding of a key struct is not part of the key"));
		Check(HashDirtyTestKey(0xaa, 1) != HashDirtyTestKey(0xaa, 2), TEXT("a member of a key struct is part of the key"));

		FHandleKeyHasher Joined;
		Joined.Add("ab");
		Joined.Add("c");
		FHandleKeyHasher Split;
		Split.Add("a");
		Split.Add("bc");
		Check(Joined.Finalize() != Split.Finalize(), TEXT("two strings of a key are not their text joined"));
	}

	OutLines.Add(FString::Printf(TEXT("FPackTestRoot: %d bytes, %d pointers, packed to %lld bytes, schema %s"),
		static_cast<int32>(sizeof(FPackTestRoot)), static_cast<int32>(TPackedPointers<FPackTestRoot>.size()), Packed.Num(), *LexToString(SchemaHash)));
	OutLines.Add(bPassed ? TEXT("Packed data test passed.") : TEXT("Packed data test FAILED."));
	return bPassed;
}

// Packed metadata
struct FPackTestNote
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Text;
	int32 Count = 0;
};
NESS_REFLECT_STRUCT(, FPackTestNote, void, Text, Count);

// Saved with Ness, from a packed value read in a query
struct FPackTestSummary
{
	int64 Id = 0;
	int32 NumLeaves = 0;
	int32 SharedValue = 0;
	bool bReadPacked = false;
};
NESS_REFLECT_STRUCT(, FPackTestSummary, void, Id, NumLeaves, SharedValue, bReadPacked);

// What the root owns is gone when the query returns
static void PackTestRootQuery(IQueryContext& Context, TOutputHandle<FPackTestRoot> OutHandle, uint32 Slack)
{
	const FDirtyTestRoot Built(0xa5, static_cast<int32>(Slack));

	FPackTestNote Note;
	Note.Text = FOffsetString(UTF8TEXTVIEW("a note"));
	Note.Count = Built.Root->Tree.Leaves.Num();
	OutHandle.FinalizeWithMetadata(*Built.Root, Note);
}

static void PackTestSummaryQuery(IQueryContext& Context, TOutputHandle<FPackTestSummary> OutHandle, uint32 Slack)
{
	const FPackTestRoot& Root = *Context.Execute(PackTestRootQuery, Slack).Get();

	FPackTestSummary Summary;
	Summary.Id = Root.Id;
	Summary.NumLeaves = Root.Tree.Leaves.Num();
	Summary.SharedValue = static_cast<int32>(Root.Shared->Value);
	Summary.bReadPacked = Root.Tree.Leaves.IsPacked() && Root.Shared.IsPacked();
	OutHandle.Finalize(Summary);
}

// A packed struct as an argument
static void PackTestArgumentQuery(IQueryContext& Context, TOutputHandle<FPackTestNote> OutHandle, FPackTestNote Note)
{
	Note.Count += 1;
	OutHandle.Finalize(Note);
}

// A packed struct with pointers to what it owns as an argument, read where it is
static void PackTestRootArgumentQuery(IQueryContext& Context, TOutputHandle<FPackTestSummary> OutHandle, const FPackTestRoot& Root)
{
	FPackTestSummary Summary;
	Summary.Id = Root.Id;
	Summary.NumLeaves = Root.Tree.Leaves.Num();
	Summary.SharedValue = static_cast<int32>(Root.Tree.Children[0].Favorite->Value);
	Summary.bReadPacked = Root.Tree.Leaves.IsPacked() && Root.Tree.Children[0].Favorite.Get() == Root.Shared.Get();
	OutHandle.Finalize(Summary);
}

static void RegisterPackTestQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&PackTestRootArgumentQuery, "PackTestRootArgumentQuery")
		.AddVersion(1);

	Session.RegisterQuery(&PackTestArgumentQuery, "PackTestArgumentQuery")
		.AddVersion(1);

	Session.RegisterQuery(&PackTestRootQuery, "PackTestRootQuery")
		.AddVersion(1);

	Session.RegisterQuery(&PackTestSummaryQuery, "PackTestSummaryQuery")
		.AddVersion(1);
}
static const FQueryRegistrar GPackTestQueriesRegistrar(&RegisterPackTestQueries);

bool RunPackedDataQueryTest(IQuerySession& Session, TArray<FString>& OutLines)
{
	bool bPassed = true;
	const auto Check = [&OutLines, &bPassed](bool bCondition, const TCHAR* What)
	{
		if (!bCondition)
		{
			OutLines.Add(FString::Printf(TEXT("FAILED: %s"), What));
			bPassed = false;
		}
	};

	const FDirtyTestRoot Expected(0xcd, 0);
	const TArray64<uint8> ExpectedPacked = PackData(*Expected.Root);
	const FQueryHash ExpectedHash = FQueryHash::HashBuffer(ExpectedPacked.GetData(), static_cast<uint64>(ExpectedPacked.Num()));

	const FPackTestRoot* FirstRead = nullptr;
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		// The second pass reads what the first left: live objects are destroyed, and nothing runs again
		Session.BeginSession({});
		const uint64 NumRunBefore = Session.GetQueryCounters().NumRun;

		const TQueryHandle<FPackTestSummary> SummaryHandle = Session.RequestQuery(&PackTestSummaryQuery, 3u);
		Session.Execute(SummaryHandle);
		const FPackTestSummary* Summary = SummaryHandle.Get();
		Check(Summary != nullptr && Summary->Id == Expected.Root->Id && Summary->NumLeaves == 3 && Summary->SharedValue == 900, TEXT("a query reads a packed value another query made"));
		Check(Summary != nullptr && Summary->bReadPacked, TEXT("the value a query reads is the packed one"));

		const TQueryHandle<FPackTestRoot> RootHandle = Session.RequestQuery(&PackTestRootQuery, 3u);
		Session.Execute(RootHandle);
		const FPackTestRoot* Root = RootHandle.Get();
		Check(Root != nullptr && *Root == *Expected.Root, TEXT("a packed value read from the session equals the value finalized"));
		Check(Root != nullptr && Root->Tree.Leaves.IsPacked() && Root->Shared.IsPacked(), TEXT("a packed value read from the session is packed"));
		Check(RootHandle.GetContentHash() == ExpectedHash, TEXT("the content hash of a packed value is the hash of its packed bytes"));

		const FPackTestNote* Note = RootHandle.GetMetadataHandle<FPackTestNote>().Get();
		Check(Note != nullptr && Note->Count == 3 && Note->Text.ToView() == UTF8TEXTVIEW("a note") && Note->Text.Text.IsPacked(), TEXT("packed metadata reads back"));

		FPackTestNote Argument;
		Argument.Text = FOffsetString(UTF8TEXTVIEW("an argument"));
		Argument.Count = 41;
		const TQueryHandle<FPackTestNote> ArgumentHandle = Session.RequestQuery(&PackTestArgumentQuery, Argument);
		Session.Execute(ArgumentHandle);
		const FPackTestNote* Echo = ArgumentHandle.Get();
		Check(Echo != nullptr && Echo->Count == 42 && Echo->Text.ToView() == UTF8TEXTVIEW("an argument") && Echo->Text.Text.IsPacked(), TEXT("a packed struct passes as a query argument"));

		const TQueryHandle<FPackTestSummary> RootArgumentHandle = Session.RequestQuery(&PackTestRootArgumentQuery, *Expected.Root);
		Session.Execute(RootArgumentHandle);
		const FPackTestSummary* RootArgument = RootArgumentHandle.Get();
		Check(RootArgument != nullptr && RootArgument->Id == Expected.Root->Id && RootArgument->NumLeaves == 3 && RootArgument->SharedValue == 900, TEXT("a packed struct with pointers passes as a query argument"));
		Check(RootArgument != nullptr && RootArgument->bReadPacked, TEXT("a packed argument is read in place"));

		const uint64 NumRun = Session.GetQueryCounters().NumRun - NumRunBefore;
		if (Pass == 0)
		{
			FirstRead = Root;
			Check(NumRun == 4, TEXT("the four queries ran"));
		}
		else
		{
			Check(Root == FirstRead, TEXT("a packed value stays where it is across sessions"));
			Check(NumRun == 0, TEXT("no query ran again"));
		}
	}

	OutLines.Add(bPassed ? TEXT("Packed data query test passed.") : TEXT("Packed data query test FAILED."));
	return bPassed;
}
