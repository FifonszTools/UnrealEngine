// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Utf8String.h"
#include "Containers/BitArray.h"
#include "Misc/EnumClassFlags.h"
#include "Net/Core/NetBitArray.h"
#include "UObject/ObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VersePredictsFieldLayout.h"
#include "VersePredictsTypes.h"

class UWorld;

/** Why a client's circuit breaker tripped; picks what is reported to the server. Sent from client to server as a uint8. */
enum class EClientCircuitBreakerTripReason : uint8
{
	/** Client <predicts> calls timed out or ran out of frame time. */
	ExecutionFailures,
	/** The client lost part of the server's <predicts> data stream and stopped applying it. */
	DataStreamDesync,
	/** The server found the client's connection can't carry its <predicts> data streams. */
	ConnectionOverload,
	/** The definitions stream couldn't take a player's initial <predicts> sync: the state is too large for the stream, not the link too slow. */
	InitialSyncOverflow,
	/** The client's connection carries splitscreen players, who run without <predicts> (Verse.Predicts.EnableWithSplitScreen). Final until the connection closes. */
	SplitScreen,
};

/** A reason only the server trips on: the client never reports it. */
inline bool IsServerTripReason(EClientCircuitBreakerTripReason Reason)
{
	return Reason == EClientCircuitBreakerTripReason::ConnectionOverload || Reason == EClientCircuitBreakerTripReason::InitialSyncOverflow
		|| Reason == EClientCircuitBreakerTripReason::SplitScreen;
}

inline const TCHAR* LexToString(EClientCircuitBreakerTripReason Reason)
{
	switch (Reason)
	{
	case EClientCircuitBreakerTripReason::ExecutionFailures:
		return TEXT("ExecutionFailures");
	case EClientCircuitBreakerTripReason::DataStreamDesync:
		return TEXT("DataStreamDesync");
	case EClientCircuitBreakerTripReason::ConnectionOverload:
		return TEXT("ConnectionOverload");
	case EClientCircuitBreakerTripReason::InitialSyncOverflow:
		return TEXT("InitialSyncOverflow");
	case EClientCircuitBreakerTripReason::SplitScreen:
		return TEXT("SplitScreen");
	}
	return TEXT("Unknown");
}

namespace VersePredictsNet
{
	namespace Config
	{
		inline constexpr int32 ReplicationChunkSizeBytes = 16384;

		inline constexpr int32 PacketCompressionThresholdBytes = 128;

		inline constexpr int32 MaxClients = 128;
	}

	template <typename KeyType, typename ValueType>
	using TWeakObjMap = TMap<TWeakObjectPtr<KeyType>,
							 ValueType,
							 FDefaultSetAllocator,
							 TWeakObjectPtrMapKeyFuncs<TWeakObjectPtr<KeyType>, ValueType>>;

	template <typename KeyType>
	using TWeakObjSet = TSet<TWeakObjectPtr<KeyType>,
							 TWeakObjectPtrSetKeyFuncs<TWeakObjectPtr<KeyType>, /* allow duplicate keys = */ false>,
							 FDefaultSetAllocator>;

	struct FChunk
	{
		TArray<uint8> Data;
		int32 Pos{0};
	};

	struct FValueRef
	{
		FProperty* Prop{nullptr};
		void* Data{nullptr};
		bool IsValid() const { return Prop && Data; }
		friend bool operator==(const FValueRef&, const FValueRef&) = default;
	};
	inline uint32 GetTypeHash(const FValueRef& Value)
	{
		const auto& [A, B] = Value;
		return HashCombine(::GetTypeHash(A), ::GetTypeHash(B));
	}

	struct FChunkHeader
	{
		uint8 bIsLastChunk{false};
		int32 ChunkOffset{0};
		int16 ChunkSize{0};
	};

	enum class EDefinitionsPayloadKind : uint8
	{
		/** The OOB section (OOBBytes) then the main section follow, each in FChunk data form. */
		Definitions,
		/** Field-lane records too large for a field packet follow, as in a field packet section from its first record on. */
		Fields,
		/** Fields, LZ4-compressed: the uncompressed size, then one block. */
		CompressedFields,
		Count
	};

	/**
	 * How one field record relates to the others of its object. Each record of an object carries the next sequence number, so a client
	 * that sees a gap knows a record was lost and that the object's state is incomplete until a full record arrives.
	 */
	enum class EFieldRecordFlags : uint8
	{
		None = 0,
		/** The record carries every field of its object sent on the field stream. */
		Full = 1 << 0,
		/** One part of a record too large for one packet: the parts that follow carry the same sequence number, the last one without this flag. A value can span parts. */
		MorePartsFollow = 1 << 1,
		/**
		 * The record's own server frame and its part index follow the flags.
		 * Without it the record's server frame is 0.
		 */
		OwnServerFrame = 1 << 2,
		/**
		 * A lost record sent again under its own sequence number and serial, with only the fields no record sent after it carries.
		 * It is followed by the newest such record's sequence number, which the client must have before its state is whole again.
		 */
		Resend = 1 << 3,
		/** A part whose first entry continues the value the previous part's last entry split. */
		FirstValueContinued = 1 << 4,
		/** A part whose last entry carries only the start of its value: the next part's first entry continues it. */
		LastValueContinues = 1 << 5,
		/**
		 * A record whose values go reliably on the definitions stream, because one is above Verse.Predicts.FieldLane.MaxInlineValueBytes.
		 * Its field-stream copy carries no values and holds its place in the object's sequence; the client holds the object until both arrive.
		 */
		OnReliableStream = 1 << 6,
	};
	ENUM_CLASS_FLAGS(EFieldRecordFlags);

	/** Leads every payload on the predicts definitions data stream. */
	struct FDefinitionsPayloadHeader
	{
		/**
		 * 'V'. Iris hands a data stream the bytes of the stream registered at the same index on the other end, so if the server's and
		 * client's stream definitions ever differ, another stream's data arrives here; the client then closes the connection instead of
		 * reading it as <predicts> state.
		 */
		static constexpr uint8 ExpectedMagic = 0x56;

		uint8 Magic{ExpectedMagic};
		EDefinitionsPayloadKind Kind{EDefinitionsPayloadKind::Definitions};
		/** Set: for every player on the connection that has joined the shared state; NodeID is the lead's. Clear: for NodeID only. */
		uint8 bShared{0};
		/** On a payload for NodeID only: NodeID has everything the shared payloads build on and takes them from now on. */
		uint8 bJoinsShared{0};
		int32 NodeID{FVersePredictsNode::InvalidID};
		int32 OOBBytes{0};
		/** On a payload for NodeID only: the node's cut-off count when it was built, so one built before a re-arm isn't applied after it. */
		uint32 SyncEpoch{0};

		friend FArchive& operator<<(FArchive& Ar, FDefinitionsPayloadHeader& Header)
		{
			Ar << Header.Magic << Header.Kind << Header.bShared << Header.bJoinsShared << Header.NodeID << Header.OOBBytes << Header.SyncEpoch;
			if (Ar.IsLoading() && (Header.Magic != ExpectedMagic || Header.Kind >= EDefinitionsPayloadKind::Count || Header.OOBBytes < 0))
			{
				Ar.SetError();
			}
			return Ar;
		}
	};

	struct FClientErrorReport
	{
		Verse::ERuntimeDiagnostic Diagnostic{};
		FUtf8String Message;
		FUtf8String Callstack;
	};

#if WITH_ENGINE
	/** The server frame a payload built now carries: the world tick driver's simulation frame + 1, or 0 when nothing drives the world's frames. */
	uint64 GetServerFrameStamp(const UWorld* World);
#endif

	inline void EnsureNumBits(UE::Net::FNetBitArray& Bits, uint32 RequiredSlot)
	{
		if (RequiredSlot >= Bits.GetNumBits())
		{
			Bits.SetNumBits(RequiredSlot + 1);
		}
	}

	struct FNodeSet
	{
		bool Contains(FVersePredictsNode N) const { return Bits[IndexOf(N)]; }
		void Set(FVersePredictsNode N, bool V) { Bits[IndexOf(N)] = V; }
		void Add(FVersePredictsNode N) { Bits[IndexOf(N)] = true; }
		bool Remove(FVersePredictsNode N)
		{
		  bool bWasSet = Bits[IndexOf(N)];
		  Bits[IndexOf(N)] = false;
		  return bWasSet;
		}

		void Add(const FNodeSet& Other)
		{
			Bits.CombineWithBitwiseOR(Other.Bits, EBitwiseOperatorFlags::MinSize);
		}

		void Remove(const FNodeSet& Other)
		{
			Bits.CombineWithBinaryOp(Other.Bits, EBitwiseOperatorFlags::MinSize,
				[](uint32 A, uint32 B) { return A & ~B; });
		}

		void Intersect(const FNodeSet& Other)
		{
			Bits.CombineWithBitwiseAND(Other.Bits, EBitwiseOperatorFlags::MaxSize);
		}

		FNodeSet& SetAll(bool B)
		{
			Bits = BitArray{B, Config::MaxClients};
			return *this;
		}

		bool IsEmpty() const { return !Bits.Contains(true); }

		FVersePredictsNode First() const
		{
			int32 I = Bits.Find(true);
			return I != INDEX_NONE ? FVersePredictsNode{I} : FVersePredictsNode{};
		}

		template <typename F>
		void ForEach(F&& Func) const
		{
			for (TConstSetBitIterator<Alloc> It(Bits); It; ++It)
			{
				Func(FVersePredictsNode{static_cast<int32>(It.GetIndex())});
			}
		}

	private:
		static constexpr int32 NumWords = Config::MaxClients / 32;
		using Alloc = TFixedAllocator<NumWords>;
		using BitArray = TBitArray<Alloc>;
		BitArray Bits{false, Config::MaxClients};

		static int32 IndexOf(FVersePredictsNode N)
		{
			check(N.IsValid() && N.Value < Config::MaxClients);
			return N.Value;
		}
	};

	template <typename ValueType>
	class TCellTable
	{
		static constexpr int32 NumKinds = FVersePredictsID::NumKinds;

		struct FKindData
		{
			TArray<ValueType> Values;
			TArray<uint64> Generations;
			UE::Net::FNetBitArray LiveBits;

			void EnsureSlot(uint32 Slot)
			{
				uint32 Required = Slot + 1;
				if (Required > LiveBits.GetNumBits())
				{
					Values.SetNum(static_cast<int32>(Required));
					Generations.SetNum(static_cast<int32>(Required));
					LiveBits.SetNumBits(Required);
				}
			}

			uint32 AllocateSlot()
			{
				// Skip slot 0 — reserved as invalid
				uint32 FreeIdx = LiveBits.FindFirstZero(1);
				if (FreeIdx == UE::Net::FNetBitArrayBase::InvalidIndex)
				{
					FreeIdx = FMath::Max(LiveBits.GetNumBits(), 1u);
					EnsureSlot(FreeIdx);
				}
				checkf(uint64{FreeIdx} <= FVersePredictsID::SeqMask,
					TEXT("Predicts slot %u exceeds %llu-bit Seq field"), FreeIdx, FVersePredictsID::SeqBits);
				LiveBits.SetBit(FreeIdx);

				++Generations[FreeIdx];
				return FreeIdx;
			}

			void ReleaseSlot(uint32 Slot)
			{
				check(Slot > 0 && Slot < LiveBits.GetNumBits() && LiveBits.GetBit(Slot));
				LiveBits.ClearBit(Slot);

				Values[Slot] = ValueType{};
			}

			// Returns LiveBits.GetNumBits() (end sentinel) if no live slot >= StartSlot.
			uint32 FindNextLive(uint32 StartSlot) const
			{
				uint32 Start = FMath::Max(StartSlot, 1u);
				uint32 NumBits = LiveBits.GetNumBits();
				if (Start >= NumBits)
				{
					return NumBits;
				}
				uint32 Found = LiveBits.FindFirstOne(Start);
				return (Found != UE::Net::FNetBitArrayBase::InvalidIndex) ? Found : NumBits;
			}
		};

		FKindData PerKind[NumKinds];

		static int32 KindIndex(EPredictsKind Kind)
		{
			PREDICTS_DIE_UNLESS(static_cast<uint8>(Kind) < static_cast<uint8>(NumKinds),
				"Invalid predicts cell kind %u", static_cast<uint32>(Kind));
			return static_cast<int32>(Kind);
		}

		FKindData& DataForKind(EPredictsKind Kind)
		{
			return PerKind[KindIndex(Kind)];
		}

		const FKindData& DataForKind(EPredictsKind Kind) const
		{
			return PerKind[KindIndex(Kind)];
		}

		bool IsLiveAndValid(EPredictsKind Kind, uint32 Slot, uint64 Gen) const
		{
			const FKindData& Data = DataForKind(Kind);
			return Slot > 0
				&& Slot < Data.LiveBits.GetNumBits()
				&& Data.LiveBits.GetBit(Slot)
				&& Data.Generations[Slot] == Gen;
		}

	public:
		uint32 NumBitsOfKind(EPredictsKind Kind) const
		{
			return DataForKind(Kind).LiveBits.GetNumBits();
		}

		FVersePredictsID AllocateID(EPredictsKind Kind)
		{
			FKindData& Data = DataForKind(Kind);
			uint32 Slot = Data.AllocateSlot();
			uint64 Gen = Data.Generations[Slot];
			FVersePredictsID Result{Kind, Slot, Gen};
			check(Result.IsValid());
			return Result;
		}

		template <typename RefType>
		ValueType& Add(FVersePredictsID ID, RefType&& Value)
		{
			EPredictsKind Kind = ID.Kind();
			uint32 Slot = ID.Seq();
			FKindData& Data = DataForKind(Kind);
			// A slot that is live under another generation still holds that generation's cell, with whatever the cell owns.
			checkf(Slot >= Data.LiveBits.GetNumBits() || !Data.LiveBits.GetBit(Slot) || Data.Generations[Slot] == ID.Gen(),
				TEXT("Predicts cell of kind %d added over the live cell in slot %u"), static_cast<int32>(Kind), Slot);
			Data.EnsureSlot(Slot);
			Data.LiveBits.SetBit(Slot);
			Data.Generations[Slot] = ID.Gen();
			Data.Values[Slot] = ::Forward<RefType>(Value);
			return Data.Values[Slot];
		}

		FVersePredictsID IDAt(EPredictsKind Kind, uint32 Slot) const
		{
			const FKindData& Data = DataForKind(Kind);
			check(Slot < static_cast<uint32>(Data.Generations.Num()));
			return FVersePredictsID{Kind, Slot, Data.Generations[Slot]};
		}

		ValueType* Find(FVersePredictsID ID)
		{
			if (!IsLiveAndValid(ID.Kind(), ID.Seq(), ID.Gen()))
			{
				return nullptr;
			}
			return &DataForKind(ID.Kind()).Values[ID.Seq()];
		}

		bool Contains(FVersePredictsID ID)
		{
			return IsLiveAndValid(ID.Kind(), ID.Seq(), ID.Gen());
		}

		ValueType& FindChecked(FVersePredictsID ID)
		{
			ValueType* Result = Find(ID);
			PREDICTS_DIE_UNLESS(Result, "Missing predicts cell 0x%llx", ID.Value);
			return *Result;
		}

		void Remove(FVersePredictsID ID)
		{
			if (IsLiveAndValid(ID.Kind(), ID.Seq(), ID.Gen()))
			{
				DataForKind(ID.Kind()).ReleaseSlot(ID.Seq());
			}
		}

		struct FKindEntry
		{
			FVersePredictsID Key;
			ValueType& Value;
		};

		struct FKindView
		{
			FKindData& Data;
			EPredictsKind Kind;

			struct FViewIterator
			{
				FKindData* Data;
				EPredictsKind Kind;
				uint32 Index;

				FViewIterator(FKindData& InData, EPredictsKind InKind, uint32 Start)
					: Data{&InData}, Kind{InKind}, Index{Start}
				{
				}

				bool operator!=(const FViewIterator& Other) const
				{
					return Index != Other.Index;
				}

				FViewIterator& operator++()
				{
					Index = Data->FindNextLive(Index + 1);
					return *this;
				}

				FKindEntry operator*() const
				{
					FVersePredictsID CellID{Kind, Index, Data->Generations[Index]};
					return FKindEntry{CellID, Data->Values[Index]};
				}
			};

			FViewIterator begin()
			{
				return FViewIterator{Data, Kind, Data.FindNextLive(1)};
			}

			FViewIterator end()
			{
				return FViewIterator{Data, Kind, Data.LiveBits.GetNumBits()};
			}
		};

		FKindView OfKind(EPredictsKind Kind)
		{
			return FKindView{DataForKind(Kind), Kind};
		}

	};

	inline FAnsiString& StringCellValue(TCellTable<FPredictsCell>& Cells, FVersePredictsID StringID)
	{
		PREDICTS_DIE_UNLESS(StringID.Kind() == EPredictsKind::String,
			"Expected predicts string cell, got kind %u", static_cast<uint32>(StringID.Kind()));
		FPredictsCell* StringCell = Cells.Find(StringID);
		PREDICTS_DIE_UNLESS(StringCell && StringCell->String,
			"Missing predicts string cell 0x%llx", StringID.Value);
		return *StringCell->String;
	}

	struct FDirtyCells
	{
		static constexpr int32 NumKinds = FVersePredictsID::NumKinds;

		UE::Net::FNetBitArray DirtyBits[Config::MaxClients][NumKinds];
		TMap<FVersePredictsID, TMap<FAnsiString, FNodeSet>> DirtyFields;

		void MarkDirty(FVersePredictsID CellID, FVersePredictsNode Node)
		{
			uint32 Slot = CellID.Seq();
			UE::Net::FNetBitArray& Bits = DirtyBits[Node.Value][int32(CellID.Kind())];
			EnsureNumBits(Bits, Slot);
			Bits.SetBit(Slot);
		}

		void MarkFieldDirty(FVersePredictsID CellID, const FAnsiString& FieldName, FVersePredictsNode Node)
		{
			check(!FieldName.IsEmpty());
			MarkDirty(CellID, Node);
			DirtyFields.FindOrAdd(CellID).FindOrAdd(FieldName).Add(Node);
		}

		void ClearNodes(const FNodeSet& Nodes)
		{
			Nodes.ForEach([&](FVersePredictsNode Node)
			{
				for (int32 KindIdx = 0; KindIdx < NumKinds; ++KindIdx)
				{
					DirtyBits[Node.Value][KindIdx].ClearAllBits();
				}
			});

			for (auto FieldIt = DirtyFields.CreateIterator(); FieldIt; ++FieldIt)
			{
				auto& [CellID, Vars] = *FieldIt;
				for (auto VarIt = Vars.CreateIterator(); VarIt; ++VarIt)
				{
					auto& [VarName, FieldNodes] = *VarIt;
					FieldNodes.Remove(Nodes);
					if (FieldNodes.IsEmpty())
					{
						VarIt.RemoveCurrent();
					}
				}
				if (Vars.IsEmpty())
				{
					FieldIt.RemoveCurrent();
				}
			}
		}

		/**
		 * Forgets FieldName of CellID for every node.
		 * A node's cell bit goes with its last field,
		 * since the pass sends a dirty object with the fields marked for that node.
		 */
		void ClearFieldDirty(FVersePredictsID CellID, const FAnsiString& FieldName)
		{
			TMap<FAnsiString, FNodeSet>* Fields = DirtyFields.Find(CellID);
			FNodeSet Uncovered;
			if (Fields == nullptr || !Fields->RemoveAndCopyValue(FieldName, Uncovered))
			{
				return;
			}
			for (const auto& [OtherField, Nodes] : *Fields)
			{
				Uncovered.Remove(Nodes);
			}
			if (Fields->IsEmpty())
			{
				DirtyFields.Remove(CellID);
			}
			Uncovered.ForEach([this, CellID](FVersePredictsNode Node)
			{
				UE::Net::FNetBitArray& Bits = DirtyBits[Node.Value][int32(CellID.Kind())];
				if (CellID.Seq() < Bits.GetNumBits())
				{
					Bits.ClearBit(CellID.Seq());
				}
			});
		}

		/** Whether Follower is dirty exactly where Leader is. */
		bool IsSameAsNode(FVersePredictsNode Leader, FVersePredictsNode Follower) const
		{
			auto Covers = [](const UE::Net::FNetBitArray& Bits, const UE::Net::FNetBitArray& Other)
			{
				bool bCovers = true;
				Bits.ForAllSetBits([&Other, &bCovers](uint32 Bit)
				{
					bCovers &= Bit < Other.GetNumBits() && Other.GetBit(Bit);
				});
				return bCovers;
			};
			for (int32 KindIdx = 0; KindIdx < NumKinds; ++KindIdx)
			{
				const UE::Net::FNetBitArray& LeaderBits = DirtyBits[Leader.Value][KindIdx];
				const UE::Net::FNetBitArray& FollowerBits = DirtyBits[Follower.Value][KindIdx];
				if (!Covers(LeaderBits, FollowerBits) || !Covers(FollowerBits, LeaderBits))
				{
					return false;
				}
			}
			for (const TPair<FVersePredictsID, TMap<FAnsiString, FNodeSet>>& Field : DirtyFields)
			{
				for (const TPair<FAnsiString, FNodeSet>& Var : Field.Value)
				{
					if (Var.Value.Contains(Leader) != Var.Value.Contains(Follower))
					{
						return false;
					}
				}
			}
			return true;
		}

		/** Leaves Follower dirty exactly where Leader is. */
		void CopyNode(FVersePredictsNode Leader, FVersePredictsNode Follower)
		{
			for (int32 KindIdx = 0; KindIdx < NumKinds; ++KindIdx)
			{
				DirtyBits[Follower.Value][KindIdx] = DirtyBits[Leader.Value][KindIdx];
			}
			for (auto FieldIt = DirtyFields.CreateIterator(); FieldIt; ++FieldIt)
			{
				for (auto VarIt = FieldIt->Value.CreateIterator(); VarIt; ++VarIt)
				{
					VarIt->Value.Set(Follower, VarIt->Value.Contains(Leader));
					if (VarIt->Value.IsEmpty())
					{
						VarIt.RemoveCurrent();
					}
				}
				if (FieldIt->Value.IsEmpty())
				{
					FieldIt.RemoveCurrent();
				}
			}
		}

		void ClearForAllClients(FVersePredictsID CellID)
		{
			uint32 Slot = CellID.Seq();
			int32 KindIdx = int32(CellID.Kind());
			for (int32 NodeIdx = 0; NodeIdx < Config::MaxClients; ++NodeIdx)
			{
				UE::Net::FNetBitArray& Bits = DirtyBits[NodeIdx][KindIdx];
				if (Slot < Bits.GetNumBits())
				{
					Bits.ClearBit(Slot);
				}
			}
			DirtyFields.Remove(CellID);
		}

		void Empty()
		{
			for (int32 NodeIdx = 0; NodeIdx < Config::MaxClients; ++NodeIdx)
			{
				for (int32 KindIdx = 0; KindIdx < NumKinds; ++KindIdx)
				{
					DirtyBits[NodeIdx][KindIdx] = UE::Net::FNetBitArray();
				}
			}
			DirtyFields.Empty();
		}

		bool IsEmpty() const
		{
			if (!DirtyFields.IsEmpty())
			{
				return false;
			}
			for (int32 NodeIdx = 0; NodeIdx < Config::MaxClients; ++NodeIdx)
			{
				for (int32 KindIdx = 0; KindIdx < NumKinds; ++KindIdx)
				{
					if (DirtyBits[NodeIdx][KindIdx].IsAnyBitSet())
					{
						return false;
					}
				}
			}
			return true;
		}
	};

	/**
	 * Client: what the server's OOB notices say about each Object cell, by slot. A cell the client has heard nothing about is relevant.
	 * A slot remembers the newest generation named for it. The server reuses a slot only after tearing its cell down, which it
	 * announces as dead, so an older generation of a remembered slot reads as irrelevant.
	 */
	class FClientObjectRelevancy
	{
	public:
		bool IsRelevant(FVersePredictsID ObjectCellID) const
		{
			const int32 Slot = static_cast<int32>(ObjectCellID.Seq());
			if (ObjectCellID.Kind() != EPredictsKind::Object || !Notices.IsValidIndex(Slot))
			{
				return true;
			}

			const uint64 Notice = Notices[Slot];
			const uint64 NoticeGeneration = Notice >> 1;
			if (ObjectCellID.Gen() != NoticeGeneration)
			{
				return ObjectCellID.Gen() > NoticeGeneration;
			}
			return (Notice & IrrelevantBit) == 0;
		}

		void Set(FVersePredictsID ObjectCellID, bool bRelevant)
		{
			if (ObjectCellID.Kind() != EPredictsKind::Object)
			{
				return;
			}

			const int32 Slot = static_cast<int32>(ObjectCellID.Seq());
			if (!Notices.IsValidIndex(Slot))
			{
				Notices.SetNumZeroed(Slot + 1);
			}

			if (ObjectCellID.Gen() >= (Notices[Slot] >> 1))
			{
				Notices[Slot] = (ObjectCellID.Gen() << 1) | (bRelevant ? 0 : IrrelevantBit);
			}
		}

		/** Forgets what was heard about the cell, once its tombstone has removed it. */
		void Forget(FVersePredictsID ObjectCellID)
		{
			const int32 Slot = static_cast<int32>(ObjectCellID.Seq());
			if (ObjectCellID.Kind() == EPredictsKind::Object && Notices.IsValidIndex(Slot) && (Notices[Slot] >> 1) == ObjectCellID.Gen())
			{
				Notices[Slot] = 0;
			}
		}

	private:
		static constexpr uint64 IrrelevantBit = 1;

		/** Per slot: the generation heard of, shifted up by one, with IrrelevantBit below it; 0 while nothing was heard. */
		TArray<uint64> Notices;
	};

	/** What a pending header needs when its payload commits. */
	enum class EPendingHeader : uint8
	{
		/** The object is relevant and the client can't provide it yet. */
		Missing,
		/** The server has said the object is irrelevant or dead for this client: the header commits without an object. */
		Irrelevant,
		/** The cell keeps its live binding. */
		Kept,
		/** The pending header holds the object that commit binds. */
		Found,
		/** Predicts creates the object at commit, from a class that is loaded. */
		Shell,
	};

	/** An ObjectHeader cell of the payload being loaded. */
	struct FPendingHeader
	{
		FVersePredictsID HeaderCellID;
		/** Owns its ManagedID until commit moves it into the cell table. */
		FPredictsCell::FObjectHeader Header;
		/** Held strongly while Need is Found; null otherwise. */
		TObjectPtr<UObject> Object;
		/** What the last resolution of the header found. */
		EPendingHeader Need{EPendingHeader::Missing};
		/** Pass counter in which Need was last computed; 0 means unresolved. */
		uint32 ResolvedPass{0};
	};

	/** A main payload's pending state, which commit makes live. Fields, functions and thunks exist only during commit. */
	struct FPendingClientUpdate
	{
		TArray<FVersePredictsID> DeadCells;
		/** Each string is owned here until commit moves it into the cell table. */
		TMap<FVersePredictsID, FAnsiString*> Strings;
		TMap<FVersePredictsID, FPredictsCell::FClass> Classes;
		TMap<FVersePredictsID, FReceivedFieldLayout> FieldLayouts;
		/** In payload order. */
		TArray<FPendingHeader> Headers;
		/** The index in Headers of each resolved header whose Need is Missing, once. */
		TArray<int32> MissingHeaders;
		/** Incremented on each retry pass so ResolveAllPendingHeaders skips headers already resolved in this pass. */
		uint32 ResolvePass{0};

		TMap<FVersePredictsID, TMap<FAnsiString, FValueRef>> Fields;
		TArray<TPair<FVersePredictsID, FPredictsCell::FFunc>> FuncCells;
		TArray<TFunction<void()>> PostReplicationThunks;
	};

	struct FNetRelevancyState
	{
		UE::Net::FNetBitArray ObjectRelevancy[Config::MaxClients];
		UE::Net::FNetBitArray InitializedRelevancy[Config::MaxClients];
		TSet<FVersePredictsID> ChangesByClient[Config::MaxClients];
		// Referenced UObject -> referencing UObject -> the referencing UObject's fields that hold the reference.
		// Keyed by UObject because the object cell ID of either one changes when its Iris handle does.
		TWeakObjMap<UObject, TWeakObjMap<UObject, TSet<FAnsiString>>> Dependents;

		void AddChangeForClients(FVersePredictsID CellID, const FNodeSet& Clients)
		{
			Clients.ForEach([&](FVersePredictsNode ClientNode)
			{
				ChangesByClient[ClientNode.Value].Add(CellID);
			});
		}

		void ResetChanges()
		{
			for (int32 ClientIdx = 0; ClientIdx < Config::MaxClients; ++ClientIdx)
			{
				ChangesByClient[ClientIdx].Reset();
			}
		}

		bool IsInitialized(int32 ClientIndex, uint32 Slot) const
		{
			return Slot < InitializedRelevancy[ClientIndex].GetNumBits()
				&& InitializedRelevancy[ClientIndex].GetBit(Slot);
		}

		bool IsRelevant(int32 ClientIndex, uint32 Slot) const
		{
			return Slot < ObjectRelevancy[ClientIndex].GetNumBits()
				&& ObjectRelevancy[ClientIndex].GetBit(Slot);
		}

		void SetRelevant(int32 ClientIndex, uint32 Slot, bool bRelevant)
		{
			EnsureNumBits(ObjectRelevancy[ClientIndex], Slot);
			ObjectRelevancy[ClientIndex].SetBitValue(Slot, bRelevant);
		}

		void MarkInitialized(int32 ClientIndex, uint32 Slot)
		{
			EnsureNumBits(InitializedRelevancy[ClientIndex], Slot);
			InitializedRelevancy[ClientIndex].SetBit(Slot);
		}

		void MarkInitializedForClients(uint32 Slot, const FNodeSet& Clients)
		{
			Clients.ForEach([&](FVersePredictsNode ClientNode)
			{
				MarkInitialized(ClientNode.Value, Slot);
			});
		}

		void SetRelevantForClients(uint32 Slot, const FNodeSet& Clients)
		{
			Clients.ForEach([&](FVersePredictsNode ClientNode)
			{
				SetRelevant(ClientNode.Value, Slot, true);
			});
		}

		void ClearSlot(FVersePredictsID ObjectCellID)
		{
			const uint32 Slot = ObjectCellID.Seq();
			for (int32 ClientIdx = 0; ClientIdx < Config::MaxClients; ++ClientIdx)
			{
				if (Slot < InitializedRelevancy[ClientIdx].GetNumBits())
				{
					InitializedRelevancy[ClientIdx].ClearBit(Slot);
				}
				if (Slot < ObjectRelevancy[ClientIdx].GetNumBits())
				{
					ObjectRelevancy[ClientIdx].ClearBit(Slot);
				}
				ChangesByClient[ClientIdx].Remove(ObjectCellID);
			}
		}

		void ClearClient(FVersePredictsNode ClientNode)
		{
			ObjectRelevancy[ClientNode.Value].ClearAllBits();
			InitializedRelevancy[ClientNode.Value].ClearAllBits();
			ChangesByClient[ClientNode.Value].Empty();
		}

		bool HasSamePendingChanges(FVersePredictsNode Leader, FVersePredictsNode Follower) const
		{
			const TSet<FVersePredictsID>& LeaderChanges = ChangesByClient[Leader.Value];
			const TSet<FVersePredictsID>& FollowerChanges = ChangesByClient[Follower.Value];
			if (LeaderChanges.Num() != FollowerChanges.Num())
			{
				return false;
			}
			for (FVersePredictsID CellID : LeaderChanges)
			{
				if (!FollowerChanges.Contains(CellID))
				{
					return false;
				}
			}
			return true;
		}

		/** Leaves Follower with exactly the relevancy changes Leader still has to send. */
		void CopyPendingChanges(FVersePredictsNode Leader, FVersePredictsNode Follower)
		{
			ChangesByClient[Follower.Value] = ChangesByClient[Leader.Value];
		}

		FNodeSet GetRelevantClients(uint32 Slot, const FNodeSet& Candidates) const
		{
			FNodeSet Result;
			Candidates.ForEach([&](FVersePredictsNode ClientNode)
			{
				if (IsRelevant(ClientNode.Value, Slot))
				{
					Result.Add(ClientNode);
				}
			});
			return Result;
		}

		void RemoveDependentsOfCollectedObjects()
		{
			using FReferencers = TWeakObjMap<UObject, TSet<FAnsiString>>;
			using FReferenced = TWeakObjMap<UObject, FReferencers>;

			for (FReferenced::TIterator ReferencedIt{Dependents.CreateIterator()}; ReferencedIt; ++ReferencedIt)
			{
				if (!ReferencedIt.Key().IsValid())
				{
					ReferencedIt.RemoveCurrent();
					continue;
				}

				for (FReferencers::TIterator ReferencerIt{ReferencedIt.Value().CreateIterator()}; ReferencerIt; ++ReferencerIt)
				{
					if (!ReferencerIt.Key().IsValid())
					{
						ReferencerIt.RemoveCurrent();
					}
				}
				if (ReferencedIt.Value().IsEmpty())
				{
					ReferencedIt.RemoveCurrent();
				}
			}
		}
	};

	struct FReplicationContext
	{
		// core
		FArchive* Ar = {};
		FNodeSet Clients;
		FVersePredictsNode CallerNode;
		FVersePredictsNode ClientNode;

		/** Server: the cell kinds PredictsSerializeTopLevelSave writes, one bit per EPredictsKind; kinds left out keep their dirty bits. */
		uint8 KindMask = 0xFF;

		/**
		 * Server: the Object slots whose cell a stream client's definitions payload carries although KindMask leaves Object cells to the
		 * field stream: objects sent with their header, so the client gets an object's state together with the object.
		 */
		const UE::Net::FNetBitArray* ServerObjectsWithHeader = nullptr;

		// shared data
		FDirtyCells* DirtyCells = {};
		TCellTable<FPredictsCell>* Cells = {};

		// shared callbacks
		TFunction<void(FVersePredictsID, const FAnsiString&, FValueRef&)> GetObjectField;
		TFunction<FProperty*(UClass*, const FAnsiString&)> GetFieldProperty;
		TFunction<UObject*(FVersePredictsID)> FindObjectWithID;

		// server-only data
		TSet<FVersePredictsID>* DeadCells = {};
		FNetRelevancyState* NetRelevancyState = {};
		const UE::Net::FNetBitArray* Sendable[Config::MaxClients][FVersePredictsID::NumKinds] = {};

		// server-only callbacks
		TFunction<FVersePredictsID(UObject*)> ServerFindObjectID;
#if WITH_VERSE_VM
		TFunction<FVersePredictsID(Verse::VObject*)> ServerFindVObjectStubID;
#endif
		TFunction<FPredictsCell::FObjectHeader&(FVersePredictsID, UObject*)> ServerGetObjectNetID;

		// server-only scratch
		TSet<UObject*> ServerCurrentFieldDependencies;
		bool bServerSerializedAnything = {};

		// client-only data
		/** The payload being loaded; owned by the client's state. */
		FPendingClientUpdate* ClientPendingUpdate = {};
		/** The live layouts used to read state after the payload's definitions commit. */
		const TMap<FVersePredictsID, FReceivedFieldLayout>* ClientReceivedFieldLayouts = nullptr;
		FClientObjectRelevancy* ClientObjectRelevancy = {};

		// client-only scratch
		/** Set by a field load that read a reference to an object the client doesn't know yet; the value then holds null for that reference. */
		bool bClientUnresolvedRef = {};
		/** Set by a field load that read a reference to an object irrelevant to this client; the value then holds null for that reference until the object is relevant again. */
		bool bClientIrrelevantRef = {};

		// client-only callbacks
		TFunction<UClass*(const FString&)> ClientTryLoadClass;
		TFunction<void()> ClientReleaseClassPins;
		/** Creates and binds the client's stand-in for a server VObject. */
		TFunction<UObject*(FVersePredictsID)> ClientNewVObjectStub;
		/** Resolves the pending header at an index of ClientPendingUpdate->Headers as it is read. One that is not ready stays pending and blocks the commit. */
		TFunction<void(int32)> ClientResolvePendingHeader;
		/** Resolves again the pending headers whose objects were missing, without changing live bindings. */
		TFunction<void()> ClientRetryPendingHeaders;
		/** Commit only when every header is ready; otherwise leave live state unchanged. */
		TFunction<bool()> ClientCommitDefinitions;
		/** Installs one of the payload's function cells. */
		TFunction<void(FVersePredictsID, const FPredictsCell::FFunc&)> ClientAddFuncCell;
		TFunction<void(const TArray<TPair<FVersePredictsID, FPredictsCell::FFunc>>&)> ClientOnFuncCellsApplied;
	};
}
