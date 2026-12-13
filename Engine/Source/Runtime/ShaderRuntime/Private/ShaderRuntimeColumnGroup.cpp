// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShaderRuntimeColumnGroup.h"
#include "ShaderRuntimeCommon.h"
#include "ShaderRuntimeStats.h"
#include "Misc/ScopeLock.h"

inline constexpr int32 GShaderColumnInlineCursors = 256;
inline constexpr int64 GShaderColumnEstimatedColumns = 160;

class FShaderColumnGroupReader
{
public:
	bool Open(TConstArrayView<uint8> Group, int32 ShaderIndex, FShaderColumnGroupState* SharedState, IShaderRuntimeMaterializer& Materializer);

	/** Positioned cursors of the requested shader */
	FShaderColumnCursors Cursors;

	/** State the open used, the shared one or the local one */
	FShaderColumnGroupState* State = nullptr;

private:
	bool Parse(TConstArrayView<uint8> Group);

	void Rewind(const uint8* Base);

	bool Index(const uint8* Base, IShaderRuntimeMaterializer& Materializer);

	bool Position(int32 ShaderIndex, const uint8* Base);

	bool Walk(int32 ShaderIndex, IShaderRuntimeMaterializer& Materializer);

	/** Directory used when no state is shared */
	FShaderColumnGroupState Local;

	/** Cursor storage */
	TArray<FShaderColumnCursor, TInlineAllocator<GShaderColumnInlineCursors>> Storage;
};

int32 FShaderColumnCursors::FindColumn(uint64 Key) const
{
	int32 Low = 0;
	int32 High = ColumnCount;
	while (Low < High)
	{
		const int32 Middle = (Low + High) / 2;
		if (Keys[Middle] < Key)
		{
			Low = Middle + 1;
		}
		else
		{
			High = Middle;
		}
	}

	return Low < ColumnCount && Keys[Low] == Key ? Low : INDEX_NONE;
}

FShaderColumnCursor* FShaderColumnCursors::Find(uint64 Key)
{
	const int32 Column = FindColumn(Key);
	return Column != INDEX_NONE ? &Columns[Column] : nullptr;
}

void FShaderColumnCursors::ResetDeltas()
{
	for (int32 i = 0; i < ColumnCount; i++)
	{
		Columns[i].Last = 0;
	}
}

FShaderColumnGroupState::FShaderColumnGroupState() = default;

FShaderColumnGroupState::~FShaderColumnGroupState() = default;

int64 FShaderColumnGroupState::GetBytes() const
{
	FScopeLock ScopeLock(&Lock);

	return FMath::Max(Bytes, ReservedBytes);
}

bool FShaderColumnGroupState::ClaimIndexing()
{
	FScopeLock ScopeLock(&Lock);
	const bool bClaimed = !bIndexed && !bIndexing;
	bIndexing |= bClaimed;

	return bClaimed;
}

void FShaderColumnGroupState::ReleaseIndexing(bool bIndexedNow)
{
	FScopeLock ScopeLock(&Lock);
	bIndexing = false;
	bIndexed = bIndexedNow;
}

bool FShaderColumnGroupState::IsIndexed() const
{
	FScopeLock ScopeLock(&Lock);

	return bIndexed;
}

void FShaderColumnGroupState::AddEntry(int32 Ordinal, const FShaderColumnCursors& Cursors, const uint8* Base)
{
	FScopeLock ScopeLock(&Lock);
	if (Entries[Ordinal])
	{
		return;
	}

	// The cursors stand at the start of this ordinal
	FShaderColumnCursorEntry* Entry = new FShaderColumnCursorEntry();
	Entry->Offsets.SetNumUninitialized(Cursors.ColumnCount);
	for (int32 i = 0; i < Cursors.ColumnCount; i++)
	{
		Entry->Offsets[i] = static_cast<uint32>(Cursors.Columns[i].Pos - (Base + Directory.Starts[i]));
	}

	Entries[Ordinal].Reset(Entry);
	Bytes += sizeof(FShaderColumnCursorEntry) + Cursors.ColumnCount * sizeof(uint32);
}

const FShaderColumnCursorEntry* FShaderColumnGroupState::FindEntry(int32 Ordinal) const
{
	FScopeLock ScopeLock(&Lock);

	return Entries[Ordinal].Get();
}

int32 FShaderColumnGroup::GetShaderCount(TConstArrayView<uint8> Group)
{
	FShaderColumnCursor Cursor{ Group.GetData(), Group.GetData() + Group.Num() };

	const uint8* Magic;
	const uint8* Version;
	uint32 Count;
	if (!ShaderColumnReadBytes(Cursor, sizeof(GShaderColumnGroupMagic), Magic) || FMemory::Memcmp(Magic, &GShaderColumnGroupMagic, sizeof(GShaderColumnGroupMagic)) != 0 ||
		!ShaderColumnReadBytes(Cursor, sizeof(GShaderColumnGroupVersion), Version) || FMemory::Memcmp(Version, &GShaderColumnGroupVersion, sizeof(GShaderColumnGroupVersion)) != 0 ||
		!ShaderColumnReadVarUInt32(Cursor, Count))
	{
		return INDEX_NONE;
	}

	return static_cast<int32>(Count);
}

int64 FShaderColumnGroup::EstimateStateBytes(int32 ShaderCount)
{
	return ShaderCount * (sizeof(FShaderColumnCursorEntry) + GShaderColumnEstimatedColumns * sizeof(uint32));
}

bool FShaderColumnGroupReader::Parse(TConstArrayView<uint8> Group)
{
	FShaderColumnDirectory& Out = State->Directory;
	Out.ShaderCount = FShaderColumnGroup::GetShaderCount(Group);
	if (Out.ShaderCount < 0)
	{
		return false;
	}

	FShaderColumnCursor Header{ Group.GetData(), Group.GetData() + Group.Num() };
	Header.Pos += sizeof(GShaderColumnGroupMagic) + sizeof(GShaderColumnGroupVersion);

	uint32 Count;
	uint32 Columns;
	if (!ShaderColumnReadVarUInt32(Header, Count) || !ShaderColumnReadVarUInt32(Header, Columns) || Columns > static_cast<uint32>(Group.Num()))
	{
		return false;
	}

	const int32 ColumnCount = static_cast<int32>(Columns);
	Out.Keys.SetNumUninitialized(ColumnCount);
	Out.Starts.SetNumUninitialized(ColumnCount);
	Out.Lengths.SetNumUninitialized(ColumnCount);

	// Directory
	uint64 PreviousKey = 0;
	uint64 Total = 0;
	for (int32 i = 0; i < ColumnCount; i++)
	{
		uint64 KeyDelta;
		if (!ShaderColumnReadVarUInt(Header, KeyDelta) || !ShaderColumnReadVarUInt32(Header, Out.Lengths[i]))
		{
			return false;
		}

		Out.Keys[i] = PreviousKey + KeyDelta;
		PreviousKey = Out.Keys[i];
		Total += Out.Lengths[i];
	}

	if (Total > static_cast<uint64>(Header.End - Header.Pos))
	{
		return false;
	}

	// Column starts
	uint32 Start = static_cast<uint32>(Header.Pos - Group.GetData());
	for (int32 i = 0; i < ColumnCount; i++)
	{
		Out.Starts[i] = Start;
		Start += Out.Lengths[i];
	}

	State->Entries.SetNum(Out.ShaderCount);
	Out.bParsed = true;

	return true;
}

void FShaderColumnGroupReader::Rewind(const uint8* Base)
{
	const FShaderColumnDirectory& Directory = State->Directory;
	for (int32 i = 0; i < Cursors.ColumnCount; i++)
	{
		Cursors.Columns[i].Pos = Base + Directory.Starts[i];
		Cursors.Columns[i].End = Cursors.Columns[i].Pos + Directory.Lengths[i];
		Cursors.Columns[i].Last = 0;
	}
}

bool FShaderColumnGroupReader::Index(const uint8* Base, IShaderRuntimeMaterializer& Materializer)
{
	SCOPE_CYCLE_COUNTER(STAT_ShaderRuntime_ColumnIndex);
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderColumnIndexWalk);
	INC_DWORD_STAT(STAT_ShaderRuntime_IndexWalks);

	// Every ordinal's cursor positions, walking the shaders without building anything
	const int32 ShaderCount = State->Directory.ShaderCount;
	for (int32 Ordinal = 0; Ordinal < ShaderCount; Ordinal++)
	{
		State->AddEntry(Ordinal, Cursors, Base);
		if (Ordinal + 1 < ShaderCount && !Materializer.SkipColumnShader(Cursors, *State))
		{
			State->ReleaseIndexing(false);
			return false;
		}

		Cursors.ResetDeltas();
	}

	State->ReleaseIndexing(true);

	return true;
}

bool FShaderColumnGroupReader::Position(int32 ShaderIndex, const uint8* Base)
{
	const FShaderColumnCursorEntry* Entry = State->FindEntry(ShaderIndex);
	if (!Entry)
	{
		return false;
	}

	const FShaderColumnDirectory& Directory = State->Directory;
	for (int32 i = 0; i < Cursors.ColumnCount; i++)
	{
		Cursors.Columns[i].Pos = Base + Directory.Starts[i] + Entry->Offsets[i];
	}

	INC_DWORD_STAT(STAT_ShaderRuntime_IndexHits);

	return true;
}

bool FShaderColumnGroupReader::Walk(int32 ShaderIndex, IShaderRuntimeMaterializer& Materializer)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(ShaderColumnStatelessWalk);
	INC_DWORD_STAT(STAT_ShaderRuntime_StatelessWalks);

	// Every shader ahead of the requested one, without building anything
	for (int32 Skipped = 0; Skipped < ShaderIndex; Skipped++)
	{
		if (!Materializer.SkipColumnShader(Cursors, *State))
		{
			return false;
		}

		Cursors.ResetDeltas();
	}

	return true;
}

bool FShaderColumnGroupReader::Open(TConstArrayView<uint8> Group, int32 ShaderIndex, FShaderColumnGroupState* SharedState, IShaderRuntimeMaterializer& Materializer)
{
	SCOPE_CYCLE_COUNTER(STAT_ShaderRuntime_ColumnOpen);
	State = SharedState ? SharedState : &Local;

	// The directory is parsed once per group when a state is shared
	{
		FScopeLock ScopeLock(&State->Lock);
		if (!State->Directory.bParsed && !Parse(Group))
		{
			return false;
		}
	}

	const FShaderColumnDirectory& Directory = State->Directory;
	if (ShaderIndex < 0 || ShaderIndex >= Directory.ShaderCount)
	{
		return false;
	}

	Cursors.ColumnCount = Directory.Keys.Num();
	Cursors.Keys = Directory.Keys.GetData();
	Storage.SetNumUninitialized(Cursors.ColumnCount);
	Cursors.Columns = Storage.GetData();

	const uint8* Base = Group.GetData();
	Rewind(Base);

	// A stateless open only walks; a shared state is indexed by its first open and positions every open after that
	if (!SharedState)
	{
		return Walk(ShaderIndex, Materializer);
	}

	if (State->ClaimIndexing())
	{
		if (!Index(Base, Materializer))
		{
			return false;
		}

		Rewind(Base);
	}

	// An open arriving during another open's walk positions on its own instead of waiting
	if (State->IsIndexed())
	{
		return Position(ShaderIndex, Base);
	}

	return Walk(ShaderIndex, Materializer);
}

bool FShaderColumnGroup::Index(TConstArrayView<uint8> Group, FShaderColumnGroupState& State, IShaderRuntimeMaterializer& Materializer)
{
	FShaderColumnGroupReader Reader;

	return Reader.Open(Group, 0, &State, Materializer);
}

bool FShaderColumnGroup::Materialize(TConstArrayView<uint8> Group, int32 ShaderIndex, FShaderColumnGroupState* State, IShaderRuntimeMaterializer& Materializer, FShaderRuntimeCanonicalTable* Table, const FShaderRuntimeMaterializationInfo& Info, TArray<uint8>& Out)
{
	INC_DWORD_STAT(STAT_ShaderRuntime_ColumnShaders);
	FShaderColumnGroupReader Reader;
	if (!Reader.Open(Group, ShaderIndex, State, Materializer))
	{
		UE_LOGF(LogShaderRuntime, Error, "Failed to materialize, malformed column group");
		return false;
	}

	return Materializer.BuildColumnShader(Reader.Cursors, *Reader.State, Table, Info, Out);
}
