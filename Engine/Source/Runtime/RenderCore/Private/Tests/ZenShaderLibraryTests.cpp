// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/TaskGraphInterfaces.h"
#include "Async/Async.h"
#include "Async/Future.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "HAL/PlatformProcess.h"
#include "Hash/ShaderHash.h"
#include "IO/IoDispatcher.h"
#include "IO/IoDispatcherBackend.h"
#include "IO/IoHash.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegatesInternal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "Misc/Parse.h"
#include "Misc/ScopeLock.h"
#include "Misc/ScopedCVar.h"
#include "RenderUtils.h"
#include "RHI.h"
#include "Serialization/MemoryWriter.h"
#include "ShaderCodeArchive.h"
#include "ShaderLibrary/ShaderCodeArchiveInternal.h"
#include "ShaderLibrary/ZenShaderLibraryFormat.h"
#include "ShaderLibrary/ZenShaderCodeArchive.h"
#include "ShaderLibrary/ShaderLibraryInstance.h"
#include "Containers/StringConv.h"
#include <atomic>

namespace
{
	// Mounted only for unique fixture chunk IDs. Requests still use production dispatcher routing.
	class FZenFixtureBackend final : public IIoDispatcherBackend
	{
	public:
		void AddChunk(FIoChunkId Id, TArray<uint8> Bytes)
		{
			FScopeLock Scope(&Lock);
			Chunks.Add(Id, MoveTemp(Bytes));
		}
		void HoldChunk(FIoChunkId Id)
		{
			FScopeLock Scope(&Lock);
			Held.Add(Id);
		}
		void CompleteHeld(FIoChunkId Id)
		{
			bool bCompleted = false;
			{
				FScopeLock Scope(&Lock);
				Held.Remove(Id);
				for (FIoRequestImpl* Request = Pending.GetHead(); Request; )
				{
					FIoRequestImpl* Next = Request->NextRequest;
					if (Request->ChunkId == Id)
					{
						Pending.Remove(Request);
						if (const TArray<uint8>* Data = Chunks.Find(Id))
						{
							Request->SetResult(FIoBuffer(FIoBuffer::Clone, Data->GetData(), Data->Num()));
						}
						else
						{
							Request->SetFailed();
						}
						Completed.AddTail(Request);
						bCompleted = true;
					}
					Request = Next;
				}
			}
			if (bCompleted) { Context->WakeUpDispatcherThreadDelegate.Execute(); }
		}
		void RemoveChunk(FIoChunkId Id)
		{
			CompleteHeld(Id);
			FScopeLock Scope(&Lock);
			Chunks.Remove(Id);
			Reads.Remove(Id);
		}
		int32 GetReadCount(FIoChunkId Id) const
		{
			FScopeLock Scope(&Lock);
			const int32* Count = Reads.Find(Id);
			return Count ? *Count : 0;
		}
		bool IsMultithreaded() const { return Context->bIsMultiThreaded; }
		int32 GetPendingPriority(FIoChunkId Id) const
		{
			FScopeLock Scope(&Lock);
			for (const FIoRequestImpl* Request = Pending.GetHead(); Request; Request = Request->NextRequest)
			{
				if (Request->ChunkId == Id) { return Request->Priority; }
			}
			return MIN_int32;
		}
		virtual void Initialize(TSharedRef<const FIoDispatcherBackendContext> InContext) override
		{
			Context = InContext;
		}
		virtual void ResolveIoRequests(FIoRequestList Requests, FIoRequestList& OutUnresolved) override
		{
			bool bCompleted = false;
			while (FIoRequestImpl* Request = Requests.PopHead())
			{
				FScopeLock Scope(&Lock);
				const TArray<uint8>* Data = Chunks.Find(Request->ChunkId);
				if (!Data)
				{
					OutUnresolved.AddTail(Request);
					continue;
				}
				++Reads.FindOrAdd(Request->ChunkId);
				if (Held.Contains(Request->ChunkId))
				{
					Pending.AddTail(Request);
					continue;
				}
				const uint64 Offset = Request->Options.GetOffset();
				if (Offset > static_cast<uint64>(Data->Num()))
				{
					Request->SetFailed();
				}
				else
				{
					const uint64 Count = FMath::Min<uint64>(Request->Options.GetSize(), Data->Num() - Offset);
					Request->SetResult(FIoBuffer(FIoBuffer::Clone, Data->GetData() + Offset, Count));
				}
				Completed.AddTail(Request);
				bCompleted = true;
			}
			if (bCompleted)
			{
				Context->WakeUpDispatcherThreadDelegate.Execute();
			}
		}
		virtual FIoRequestImpl* GetCompletedIoRequests() override
		{
			FScopeLock Scope(&Lock);
			FIoRequestList Result = MoveTemp(Completed);
			Completed = FIoRequestList();
			return Result.GetHead();
		}
		virtual void CancelIoRequest(FIoRequestImpl* Request) override
		{
			bool bCompleted = false;
			{
				FScopeLock Scope(&Lock);
				if (Pending.Remove(Request))
				{
					Completed.AddTail(Request);
					bCompleted = true;
				}
			}
			if (bCompleted) { Context->WakeUpDispatcherThreadDelegate.Execute(); }
		}
		virtual void UpdatePriorityForIoRequest(FIoRequestImpl*) override {}
		virtual bool DoesChunkExist(const FIoChunkId& Id) const override
		{
			FScopeLock Scope(&Lock);
			return Chunks.Contains(Id);
		}
		virtual TIoStatusOr<uint64> GetSizeForChunk(const FIoChunkId& Id) const override
		{
			FScopeLock Scope(&Lock);
			if (const TArray<uint8>* Data = Chunks.Find(Id))
			{
				return static_cast<uint64>(Data->Num());
			}
			return FIoStatus(EIoErrorCode::NotFound);
		}
		virtual TIoStatusOr<FIoMappedRegion> OpenMapped(const FIoChunkId&, const FIoReadOptions&) override
		{
			return FIoStatus(EIoErrorCode::NotFound);
		}
		virtual const TCHAR* GetName() const override { return TEXT("ZenShaderLibraryFixture"); }

	private:
		mutable FCriticalSection Lock;
		TMap<FIoChunkId, TArray<uint8>> Chunks;
		TMap<FIoChunkId, int32> Reads;
		FIoRequestList Completed;
		FIoRequestList Pending;
		TSet<FIoChunkId> Held;
		TSharedPtr<const FIoDispatcherBackendContext> Context;
	};

	FZenFixtureBackend& GetFixtureBackend()
	{
		static TSharedRef<FZenFixtureBackend> Backend = MakeShared<FZenFixtureBackend>();
		static bool bMounted = false;
		if (!bMounted)
		{
			FIoDispatcher::Get().Mount(Backend, 10000);
			bMounted = true;
		}
		return *Backend;
	}
	struct FFixtureScope
	{
		explicit FFixtureScope(FZenFixtureBackend& InBackend) : Backend(InBackend) {}
		~FFixtureScope()
		{
			for (FIoChunkId Id : OwnedChunks)
			{
				Backend.RemoveChunk(Id);
			}
		}
		void AddChunk(FIoChunkId Id, TArray<uint8> Bytes)
		{
			Backend.AddChunk(Id, MoveTemp(Bytes));
			OwnedChunks.Add(Id);
		}
		FZenFixtureBackend& Backend;
		TArray<FIoChunkId> OwnedChunks;
	};
	// Fixture wire bytes are independent of the production decoder.
	struct FFixtureWriter
	{
		TArray<uint8> Bytes;
		void U8(uint8 Value) { Bytes.Add(Value); }
		void U32(uint32 Value) { for (uint32 Shift = 0; Shift < 32; Shift += 8) { U8(static_cast<uint8>(Value >> Shift)); } }
		void U64(uint64 Value) { for (uint32 Shift = 0; Shift < 64; Shift += 8) { U8(static_cast<uint8>(Value >> Shift)); } }
		void Identity(const FString& Value)
		{
			FTCHARToUTF8 Utf8(*Value);
			U32(Utf8.Length());
			Bytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		}
		void Descriptor(uint64 ShaderHash, const FIoHash& RawHash, uint32 Size, EShaderFrequency Frequency = SF_Vertex)
		{
			U64(ShaderHash);
			Bytes.Append(RawHash.GetBytes(), 20);
			U32(Size);
			U32(Size);
			U8(Frequency);
			U8(static_cast<uint8>(GetSupportedShaderPipelineUsageFlags(Frequency)));
		}
	};

	TArray<uint8> MakeResourceBody()
	{
		TArray<uint8> Data;
		Data.AddZeroed(12); // Exact FShaderCodeResource header-byte count for this build.
		const int32 Size = 4;
		FMemory::Memcpy(Data.GetData(), &Size, sizeof(Size));
		FMemory::Memcpy(Data.GetData() + 4, &Size, sizeof(Size));
		Data[8] = SF_Vertex;
		Data[9] = static_cast<uint8>(EShaderPipelineUsageFlags::SupportsNullPixelShader);
		Data.Add(0x31);
		Data.Add(0x42);
		Data.Add(0x53);
		Data.Add(0x64);
		return Data;
	}

	TArray<uint8> MakeRuntimeHeader(const FString& LibraryName, const FString& Format,
		const FIoHash& RawHash, bool bTwoMaps = true, EShaderFrequency Frequency = SF_Vertex,
		const FIoHash& SecondRawHash = FIoHash::Zero)
	{
		FFixtureWriter Writer;
		Writer.U32(UE::ShaderLibrary::Zen::RuntimeHeaderTag);
		Writer.Identity(LibraryName);
		Writer.Identity(Format);
		Writer.U32(12);
		Writer.U32(bTwoMaps ? 2 : 1);
		Writer.U64(11); Writer.U32(0); Writer.U32(2);
		if (bTwoMaps) { Writer.U64(22); Writer.U32(2); Writer.U32(1); }
		Writer.U32(2);
		Writer.Descriptor(3, RawHash, 4, Frequency);
		Writer.Descriptor(7, SecondRawHash.IsZero() ? RawHash : SecondRawHash, 4, Frequency);
		Writer.U32(bTwoMaps ? 3 : 2);
		Writer.U32(1); Writer.U32(0); // Semantic slot order differs from sorted shader table.
		if (bTwoMaps) { Writer.U32(0); }
		return MoveTemp(Writer.Bytes);
	}

	bool WaitForReadCount(const FZenFixtureBackend& Backend, FIoChunkId Id, int32 Count, double TimeoutSeconds)
	{
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		while (Backend.GetReadCount(Id) < Count)
		{
			if (FPlatformTime::Seconds() >= Deadline) { return false; }
			FPlatformProcess::Sleep(0.001f);
		}
		return true;
	}
	bool WaitForEvents(const FGraphEventArray& Events, double TimeoutSeconds)
	{
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		for (;;)
		{
			bool bDone = true;
			for (const FGraphEventRef& Event : Events)
			{
				bDone &= Event->IsComplete();
			}
			if (bDone) { return true; }
			if (FPlatformTime::Seconds() >= Deadline) { return false; }
			FPlatformProcess::Sleep(0.001f);
		}
	}
}

static bool TestZenRuntimeLibrary(FAutomationTestBase& Test)
{
	if (!FIoDispatcher::IsInitialized())
	{
		Test.AddError(TEXT("FIoDispatcher must be initialized for the production factory test"));
		return false;
	}

	const EShaderPlatform Platform = GMaxRHIShaderPlatform;
	const FString Format = FDataDrivenShaderPlatformInfo::GetShaderFormat(Platform).ToString()
		+ TEXT("-") + FDataDrivenShaderPlatformInfo::GetName(Platform).ToString();
	const FName FormatName(*Format);
	const FString Name = TEXT("ZenRuntimeFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId HeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(Name, FormatName);
	const TArray<uint8> Body = MakeResourceBody();
	const FIoHash RawHash = FIoHash::HashBuffer(Body.GetData(), Body.Num());
	const FIoChunkId ResourceId = UE::ShaderLibrary::Zen::GetRawResourceChunkId(ShaderCodeArchive::GetShaderCodeArchiveChunkId(Name, FormatName), RawHash);
	FZenFixtureBackend& Backend = GetFixtureBackend();
	FFixtureScope Fixture(Backend);
	Fixture.AddChunk(HeaderId, MakeRuntimeHeader(Name, Format, RawHash));
	Fixture.AddChunk(ResourceId, Body);

	TRefCountPtr<FRHIShaderLibrary> Library = CreateDirectZenShaderCodeArchive(Platform, Name, FIoDispatcher::Get());
	Test.TestTrue(TEXT("ZLH5 factory opens runtime membership with pipeline usage"), Library != nullptr);
	if (!Library) { return false; }
	Test.TestEqual(TEXT("Opening reads one header"), Backend.GetReadCount(HeaderId), 1);
	Test.TestEqual(TEXT("Opening reads no resource body"), Backend.GetReadCount(ResourceId), 0);
	Test.TestEqual(TEXT("Two maps resident"), Library->GetNumShaderMaps(), 2);
	Test.TestEqual(TEXT("Two logical shaders resident"), Library->GetNumShaders(), 2);

	FShaderHash MapHash22; MapHash22.Hash = 22;
	FShaderHash ShaderHash7; ShaderHash7.Hash = 7;
	Test.TestEqual(TEXT("Direct map lookup"), Library->FindShaderMapIndex(MapHash22), 1);
	Test.TestEqual(TEXT("Direct shader lookup"), Library->FindShaderIndex(ShaderHash7), 1);
	Test.TestEqual(TEXT("Semantic slot zero is the second sorted shader"), Library->GetShaderIndex(0, 0), 1);
	Test.TestEqual(TEXT("Semantic slot one is the first sorted shader"), Library->GetShaderIndex(0, 1), 0);
	Test.TestEqual(TEXT("Two maps reuse the same selected logical slot"), Library->GetShaderIndex(1, 0), 0);
	Test.TestEqual(TEXT("Two logical shaders share one exact RawHash resource"),
		Library->GetGroupIndexForShader(0), Library->GetGroupIndexForShader(1));
	Test.TestTrue(TEXT("Semantic slot reports its logical shader hash"), Library->GetShaderHash(0, 0) == ShaderHash7);
	Test.TestEqual(TEXT("Selected full shader size is resident"), Library->GetShaderSizeBytes(1), uint32(4));

	int32 Enumerated = 0;
	Library->ResolveShaderMap(0, [&Enumerated, ResourceId](const FIoChunkId& Id)
	{
		check(Id == ResourceId);
		++Enumerated;
	});
	Test.TestEqual(TEXT("Synchronous chunk enumeration covers semantic slots"), Enumerated, 2);
	Test.TestEqual(TEXT("Membership-only lookup does not fetch bodies"), Backend.GetReadCount(ResourceId), 0);
	Test.TestTrue(TEXT("Selected map chunks are resolved without a body read"), Library->IsShaderMapResolved(0));
	Test.TestTrue(TEXT("Quiet candidate probe resolves the selected map"), Library->IsShaderMapResolved(0, false));
	Test.TestEqual(TEXT("Availability probes do not fetch resource bodies"), Backend.GetReadCount(ResourceId), 0);
	const int32 ResourceIndex = Library->GetGroupIndexForShader(0);
	Library->AddRefPreloadedShaderGroup(ResourceIndex);
	Test.TestEqual(TEXT("Retention-only resource reference does not fetch code"), Backend.GetReadCount(ResourceId), 0);
	Library->ReleasePreloadedShaderGroup(ResourceIndex);

	FGraphEventArray PreloadEvents;
	const bool bPreloaded = Library->PreloadShaderMap(0, PreloadEvents);
	Test.TestTrue(TEXT("Whole-map preload acquires claims"), bPreloaded);
	if (bPreloaded)
	{
		Test.TestTrue(TEXT("Preload completion is bounded"), WaitForEvents(PreloadEvents, 5.0));
		Test.TestEqual(TEXT("Two logical slots share one dispatcher read"), Backend.GetReadCount(ResourceId), 1);
		Library->ReleasePreloadedShader(1);
		Library->ReleasePreloadedShader(0);
	}
	Library->OnCloseShaderCode();
	Library->Teardown();

	// A missing optional resource may become available without reopening the library.
	const FString RetryName = TEXT("ZenRuntimeRetryFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId RetryHeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(RetryName, FormatName);
	const FIoChunkId RetryResourceId = UE::ShaderLibrary::Zen::GetRawResourceChunkId(ShaderCodeArchive::GetShaderCodeArchiveChunkId(RetryName, FormatName), RawHash);
	Fixture.AddChunk(RetryHeaderId, MakeRuntimeHeader(RetryName, Format, RawHash, false));
	TRefCountPtr<FRHIShaderLibrary> RetryLibrary = CreateDirectZenShaderCodeArchive(Platform, RetryName, FIoDispatcher::Get());
	Test.TestTrue(TEXT("Missing-resource library still opens its resident membership"), RetryLibrary != nullptr);
	if (RetryLibrary)
	{
		Test.TestFalse(TEXT("Quiet candidate probe rejects a missing resource"), RetryLibrary->IsShaderMapResolved(0, false));
		Test.TestEqual(TEXT("Missing-resource candidate probe does not issue a read"), Backend.GetReadCount(RetryResourceId), 0);
		FGraphEventArray MissingEvents;
		const bool bMissingIssued = RetryLibrary->PreloadShader(0, MissingEvents);
		Test.TestTrue(TEXT("Missing resource issues an optional read"), bMissingIssued);
		if (bMissingIssued)
		{
			Test.TestTrue(TEXT("Missing resource completes within bound"), WaitForEvents(MissingEvents, 5.0));
			Fixture.AddChunk(RetryResourceId, Body);
			FGraphEventArray RetryEvents;
			const bool bRetryIssued = RetryLibrary->PreloadShader(0, RetryEvents);
			Test.TestTrue(TEXT("Available resource can be retried on the same library"), bRetryIssued);
			if (bRetryIssued)
			{
				Test.TestTrue(TEXT("Available retry completes within bound"), WaitForEvents(RetryEvents, 5.0));
				Test.TestEqual(TEXT("Retry reaches newly available resource"), Backend.GetReadCount(RetryResourceId), 1);
				RetryLibrary->ReleasePreloadedShader(0);
			}
			RetryLibrary->ReleasePreloadedShader(0);
		}
		RetryLibrary->OnCloseShaderCode();
		RetryLibrary->Teardown();
	}

	// A pending optional create returns promptly; closing one generation cannot poison a remount.
	const FString RemountName = TEXT("ZenRuntimeRemountFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId RemountHeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(RemountName, FormatName);
	const FIoChunkId RemountResourceId = UE::ShaderLibrary::Zen::GetRawResourceChunkId(ShaderCodeArchive::GetShaderCodeArchiveChunkId(RemountName, FormatName), RawHash);
	Fixture.AddChunk(RemountHeaderId, MakeRuntimeHeader(RemountName, Format, RawHash, false));
	Fixture.AddChunk(RemountResourceId, Body);
	Backend.HoldChunk(RemountResourceId);
	TRefCountPtr<FRHIShaderLibrary> OldLibrary = CreateDirectZenShaderCodeArchive(Platform, RemountName, FIoDispatcher::Get());
	Test.TestTrue(TEXT("Old remount generation opens"), OldLibrary != nullptr);
	if (OldLibrary)
	{
		FGraphEventArray OldEvents;
		FGraphEventArray OverlapEvents;
		bool bOverlapPreloaded = false;
		const bool bOldPreloaded = OldLibrary->PreloadShader(0, OldEvents);
		Test.TestTrue(TEXT("Old remount generation starts a held read"), bOldPreloaded);
		if (bOldPreloaded)
		{
			Test.TestTrue(TEXT("Held resource request is observable within bound"), WaitForReadCount(Backend, RemountResourceId, 1, 5.0));
			bOverlapPreloaded = OldLibrary->PreloadShader(1, OverlapEvents);
			Test.TestTrue(TEXT("Second logical shader joins the held resource read"), bOverlapPreloaded);
			Test.TestEqual(TEXT("Overlapping preloads issue only one resource read"), Backend.GetReadCount(RemountResourceId), 1);
			Test.TestEqual(TEXT("Joined preload observes the pending completion"), OverlapEvents.Num(), 1);
			const double OptionalStart = FPlatformTime::Seconds();
			Test.TestTrue(TEXT("Pending optional create returns null"), OldLibrary->CreateShader(0, false) == nullptr);
			Test.TestTrue(TEXT("Pending optional create does not wait for held I/O"), FPlatformTime::Seconds() - OptionalStart < 1.0);
			const double PriorityDeadline = FPlatformTime::Seconds() + 5.0;
			while (Backend.GetPendingPriority(RemountResourceId) != IoDispatcherPriority_Max && FPlatformTime::Seconds() < PriorityDeadline)
			{
				FPlatformProcess::Sleep(0.001f);
			}
			Test.TestEqual(TEXT("Pending optional create raises the held read to maximum priority"),
				Backend.GetPendingPriority(RemountResourceId), IoDispatcherPriority_Max);
		}
		OldLibrary->OnCloseShaderCode();
		TRefCountPtr<FRHIShaderLibrary> NewLibrary = CreateDirectZenShaderCodeArchive(Platform, RemountName, FIoDispatcher::Get());
		Test.TestTrue(TEXT("Replacement opens the same name and header before old I/O retires"), NewLibrary != nullptr);
		if (NewLibrary)
		{
			Test.TestEqual(TEXT("Replacement reads its own header"), Backend.GetReadCount(RemountHeaderId), 2);
			Test.TestEqual(TEXT("Replacement has independent resident membership"), NewLibrary->GetNumShaders(), 2);
			const int32 NewGroup = NewLibrary->GetGroupIndexForShader(0);
			NewLibrary->AddRefPreloadedShaderGroup(NewGroup);
			NewLibrary->AddRefPreloadedShaderGroup(NewGroup);
			NewLibrary->ReleasePreloadedShaderGroup(NewGroup);
			NewLibrary->ReleasePreloadedShaderGroup(NewGroup);
			Backend.CompleteHeld(RemountResourceId);
			if (bOldPreloaded)
			{
				Test.TestTrue(TEXT("Old read completes after replacement opens"), WaitForEvents(OldEvents, 5.0));
				OldLibrary->ReleasePreloadedShader(0);
			}
			if (bOverlapPreloaded)
			{
				Test.TestTrue(TEXT("Joined preload completion is bounded"), WaitForEvents(OverlapEvents, 5.0));
				OldLibrary->ReleasePreloadedShader(1);
			}
			FGraphEventArray NewEvents;
			const bool bNewPreloaded = NewLibrary->PreloadShader(0, NewEvents);
			Test.TestTrue(TEXT("Replacement can issue its own resource read"), bNewPreloaded);
			if (bNewPreloaded)
			{
				Test.TestTrue(TEXT("Replacement read completes within bound"), WaitForEvents(NewEvents, 5.0));
				Test.TestEqual(TEXT("Old and new generations each read their own resource"), Backend.GetReadCount(RemountResourceId), 2);
				NewLibrary->ReleasePreloadedShader(0);
			}
			NewLibrary->OnCloseShaderCode();
			NewLibrary->Teardown();
		}
		else
		{
			Backend.CompleteHeld(RemountResourceId);
			if (bOldPreloaded)
			{
				WaitForEvents(OldEvents, 5.0);
				OldLibrary->ReleasePreloadedShader(0);
			}
			if (bOverlapPreloaded)
			{
				WaitForEvents(OverlapEvents, 5.0);
				OldLibrary->ReleasePreloadedShader(1);
			}
		}
		OldLibrary->Teardown();
	}
	else
	{
		Backend.CompleteHeld(RemountResourceId);
	}

	// Distinct resources in one map retain independent completion despite sharing a batch.
	const FString BatchName = TEXT("ZenRuntimeBatchFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId BatchHeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(BatchName, FormatName);
	TArray<uint8> SecondBody = Body;
	SecondBody.Last() ^= 1;
	const FIoHash SecondHash = FIoHash::HashBuffer(SecondBody.GetData(), SecondBody.Num());
	const FIoChunkId HeldId = UE::ShaderLibrary::Zen::GetRawResourceChunkId(BatchHeaderId, RawHash);
	const FIoChunkId ReadyId = UE::ShaderLibrary::Zen::GetRawResourceChunkId(BatchHeaderId, SecondHash);
	Fixture.AddChunk(BatchHeaderId, MakeRuntimeHeader(BatchName, Format, RawHash, false, SF_Vertex, SecondHash));
	Fixture.AddChunk(HeldId, Body);
	Fixture.AddChunk(ReadyId, MoveTemp(SecondBody));
	Backend.HoldChunk(HeldId);
	TRefCountPtr<FRHIShaderLibrary> BatchLibrary = CreateDirectZenShaderCodeArchive(Platform, BatchName, FIoDispatcher::Get());
	Test.TestTrue(TEXT("Multi-resource map opens"), BatchLibrary != nullptr);
	if (BatchLibrary)
	{
		FGraphEventArray Events;
		const bool bBatchPreloaded = BatchLibrary->PreloadShaderMap(0, Events);
		Test.TestTrue(TEXT("Multi-resource map queues successfully"), bBatchPreloaded);
		Test.TestTrue(TEXT("First resource was issued"), WaitForReadCount(Backend, ReadyId, 1, 5.0));
		Test.TestTrue(TEXT("Held resource was issued"), WaitForReadCount(Backend, HeldId, 1, 5.0));
		if (Test.TestEqual(TEXT("Each resource exposes its completion"), Events.Num(), 2))
		{
			FGraphEventArray ReadyEvents;
			ReadyEvents.Add(Events[0]);
			Test.TestTrue(TEXT("Ready resource completes without waiting for the map's held resource"), WaitForEvents(ReadyEvents, 5.0));
			Test.TestFalse(TEXT("Held resource remains pending"), Events[1]->IsComplete());
		}
		Backend.CompleteHeld(HeldId);
		Test.TestTrue(TEXT("All map resources complete"), WaitForEvents(Events, 5.0));
		if (bBatchPreloaded)
		{
			BatchLibrary->ReleasePreloadedShader(0);
			BatchLibrary->ReleasePreloadedShader(1);
		}
		BatchLibrary->OnCloseShaderCode();
		BatchLibrary->Teardown();
	}

	// Independently scheduled preload calls must share an outstanding resource read.
	const FString ConcurrentName = TEXT("ZenRuntimeConcurrentFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId ConcurrentHeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(ConcurrentName, FormatName);
	const FIoChunkId ConcurrentResourceId = UE::ShaderLibrary::Zen::GetRawResourceChunkId(ShaderCodeArchive::GetShaderCodeArchiveChunkId(ConcurrentName, FormatName), RawHash);
	Fixture.AddChunk(ConcurrentHeaderId, MakeRuntimeHeader(ConcurrentName, Format, RawHash, false));
	Fixture.AddChunk(ConcurrentResourceId, Body);
	Backend.HoldChunk(ConcurrentResourceId);
	TRefCountPtr<FRHIShaderLibrary> ConcurrentLibrary = CreateDirectZenShaderCodeArchive(Platform, ConcurrentName, FIoDispatcher::Get());
	Test.TestTrue(TEXT("Concurrent fixture opens"), ConcurrentLibrary != nullptr);
	if (ConcurrentLibrary)
	{
		struct FStartGate
		{
			std::atomic<int32> Ready{0};
			std::atomic<int32> Prepared{0};
			FEvent* Start = FPlatformProcess::GetSynchEventFromPool(true);
			~FStartGate() { FPlatformProcess::ReturnSynchEventToPool(Start); }
		};
		TSharedRef<FStartGate, ESPMode::ThreadSafe> Gate = MakeShared<FStartGate, ESPMode::ThreadSafe>();
		auto WaitForCount = [](const std::atomic<int32>& Counter, int32 Count)
		{
			const double Deadline = FPlatformTime::Seconds() + 5.0;
			while (Counter.load(std::memory_order_acquire) < Count)
			{
				if (FPlatformTime::Seconds() >= Deadline) { return false; }
				FPlatformProcess::Sleep(0.001f);
			}
			return true;
		};
		auto PreloadOnThread = [Gate, ConcurrentLibrary]()
		{
			Gate->Ready.fetch_add(1, std::memory_order_release);
			if (!Gate->Start->Wait(5000)) { return false; }
			FGraphEventArray Events;
			const bool bAcquired = ConcurrentLibrary->PreloadShaderMap(0, Events);
			Gate->Prepared.fetch_add(1, std::memory_order_release);
			const bool bCompleted = bAcquired && WaitForEvents(Events, 5.0);
			if (bAcquired)
			{
				ConcurrentLibrary->ReleasePreloadedShader(1);
				ConcurrentLibrary->ReleasePreloadedShader(0);
			}
			return bCompleted;
		};
		TFuture<bool> First = Async(EAsyncExecution::Thread, PreloadOnThread);
		TFuture<bool> Second = Async(EAsyncExecution::Thread, PreloadOnThread);
		Test.TestTrue(TEXT("Both independent preload tasks reach the start gate"), WaitForCount(Gate->Ready, 2));
		Gate->Start->Trigger();
		Test.TestTrue(TEXT("Both preload tasks prepare before I/O completes"), WaitForCount(Gate->Prepared, 2));
		Test.TestTrue(TEXT("Concurrent resource request starts within bound"), WaitForReadCount(Backend, ConcurrentResourceId, 1, 5.0));
		Test.TestFalse(TEXT("First preload remains pending on held resource"), First.IsReady());
		Test.TestFalse(TEXT("Second preload remains pending on held resource"), Second.IsReady());
		Backend.CompleteHeld(ConcurrentResourceId);
		const bool bFirstDone = First.WaitFor(FTimespan::FromSeconds(5));
		const bool bSecondDone = Second.WaitFor(FTimespan::FromSeconds(5));
		Test.TestTrue(TEXT("First concurrent preload completes within bound"), bFirstDone);
		Test.TestTrue(TEXT("Second concurrent preload completes within bound"), bSecondDone);
		if (bFirstDone && bSecondDone)
		{
			Test.TestTrue(TEXT("First concurrent map claims complete"), First.Get());
			Test.TestTrue(TEXT("Second concurrent map claims complete"), Second.Get());
			Test.TestEqual(TEXT("Simultaneous map preloads share one underlying read"), Backend.GetReadCount(ConcurrentResourceId), 1);
			ConcurrentLibrary->OnCloseShaderCode();
			ConcurrentLibrary->Teardown();
		}
	}
	else
	{
		Backend.CompleteHeld(ConcurrentResourceId);
	}

	// The selected header remains valid while a short body is rejected at first use.
	const FString BadName = TEXT("ZenRuntimeBadFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId BadHeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(BadName, FormatName);
	const FIoChunkId BadResourceId = UE::ShaderLibrary::Zen::GetRawResourceChunkId(ShaderCodeArchive::GetShaderCodeArchiveChunkId(BadName, FormatName), RawHash);
	TArray<uint8> ShortBody = Body;
	ShortBody.Pop();
	Fixture.AddChunk(BadHeaderId, MakeRuntimeHeader(BadName, Format, RawHash, false));
	Fixture.AddChunk(BadResourceId, MoveTemp(ShortBody));
	TRefCountPtr<FRHIShaderLibrary> BadLibrary = CreateDirectZenShaderCodeArchive(Platform, BadName, FIoDispatcher::Get());
	Test.TestTrue(TEXT("Short body not fetched during membership opening"), BadLibrary != nullptr);
	if (BadLibrary)
	{
		FGraphEventArray BadEvents;
		const bool bBadPreloaded = BadLibrary->PreloadShader(0, BadEvents);
		Test.TestTrue(TEXT("Short resource preload can be issued"), bBadPreloaded);
		if (bBadPreloaded)
		{
			Test.TestTrue(TEXT("Short resource request completes within bound"), WaitForEvents(BadEvents, 5.0));
			Test.TestTrue(TEXT("Optional creation rejects short original resource"), BadLibrary->CreateShader(0, false) == nullptr);
			BadLibrary->ReleasePreloadedShader(0);
		}
		BadLibrary->OnCloseShaderCode();
		BadLibrary->Teardown();
	}

	const FString PackageName = TEXT("ZenRuntimePackageFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId PackageHeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(PackageName, FormatName);
	const FIoChunkId PackageResourceId = UE::ShaderLibrary::Zen::GetRawResourceChunkId(ShaderCodeArchive::GetShaderCodeArchiveChunkId(PackageName, FormatName), RawHash);
	Fixture.AddChunk(PackageHeaderId, MakeRuntimeHeader(PackageName, Format, RawHash));
	Fixture.AddChunk(PackageResourceId, Body);
	Backend.HoldChunk(PackageResourceId);
	TRefCountPtr<FRHIShaderLibrary> PackageLibrary = CreateDirectZenShaderCodeArchive(Platform, PackageName, FIoDispatcher::Get());
	Test.TestTrue(TEXT("Package fixture opens from production dispatcher"), PackageLibrary != nullptr);
	if (PackageLibrary)
	{
		FIoBatch PackageBatch = FIoDispatcher::Get().NewBatch();
		FIoRequest PackageRequest;
		FGraphEventRef PackageCompletion;
		int32 CallbackCalls = 0;
		auto BorrowedCallback = [&PackageBatch, &PackageRequest, &PackageCompletion, &CallbackCalls, PackageResourceId](
			const FIoChunkId& Id, FGraphEventRef Completion) -> FCoreDelegates::FShaderReadRequestResult
		{
			check(Id == PackageResourceId);
			++CallbackCalls;
			PackageCompletion = Completion;
			PackageRequest = PackageBatch.Read(Id, FIoReadOptions(), IoDispatcherPriority_Low);
#if USE_MMAPPED_SHADERARCHIVE
			return FCoreDelegates::FShaderReadRequestResult(
				PackageRequest,
				FIoStatus(EIoErrorCode::NotFound));
#else
			return PackageRequest;
#endif
		};
		const bool bPackagePreloaded = PackageLibrary->PreloadShaderMap(0, BorrowedCallback);
		Test.TestTrue(TEXT("Package preload accepts the borrowed callback"), bPackagePreloaded);
		Test.TestEqual(TEXT("Shared package resource invokes callback synchronously once"), CallbackCalls, 1);
		Test.TestEqual(TEXT("Borrowed batch has not issued before callback returns"), Backend.GetReadCount(PackageResourceId), 0);
		if (bPackagePreloaded && PackageCompletion.IsValid())
		{
			PackageBatch.IssueAndDispatchSubsequents(PackageCompletion);
			Test.TestTrue(TEXT("Package request reaches the backend"), WaitForReadCount(Backend, PackageResourceId, 1, 5.0));
			Test.TestEqual(TEXT("Package starts at its requested priority"), PackageRequest.GetPriority(), IoDispatcherPriority_Low);
			PackageLibrary->RaiseShaderMapPreloadPriority(1, IoDispatcherPriority_Medium);
			Test.TestEqual(TEXT("Another map raises the shared request"), PackageRequest.GetPriority(), IoDispatcherPriority_Medium);
			TFuture<void> HighRaise = Async(EAsyncExecution::Thread, [PackageLibrary]()
			{
				PackageLibrary->RaiseShaderMapPreloadPriority(0, IoDispatcherPriority_High);
			});
			TFuture<void> LowRaise = Async(EAsyncExecution::Thread, [PackageLibrary]()
			{
				PackageLibrary->RaiseShaderMapPreloadPriority(1, IoDispatcherPriority_Low);
			});
			HighRaise.Wait();
			LowRaise.Wait();
			Test.TestEqual(TEXT("Concurrent raises never lower the shared request"), PackageRequest.GetPriority(), IoDispatcherPriority_High);
			Backend.CompleteHeld(PackageResourceId);
			FGraphEventArray PackageEvents;
			PackageEvents.Add(PackageCompletion);
			Test.TestTrue(TEXT("Package resource completion is bounded"), WaitForEvents(PackageEvents, 5.0));
			Test.TestEqual(TEXT("Package body read uses the borrowed batch"), Backend.GetReadCount(PackageResourceId), 1);
			PackageLibrary->RaiseShaderMapPreloadPriority(0, IoDispatcherPriority_Max);
			Test.TestEqual(TEXT("Completed requests are left alone"), PackageRequest.GetPriority(), IoDispatcherPriority_High);
		}
		else
		{
			Test.AddError(TEXT("Package preload did not synchronously attach its borrowed batch request"));
		}
		if (bPackagePreloaded)
		{
			PackageLibrary->ReleasePreloadedShader(1);
			PackageLibrary->ReleasePreloadedShader(0);
		}
		PackageLibrary->OnCloseShaderCode();
		PackageLibrary->Teardown();
	}
	// A failed borrowed batch read completes and releases its claims; a later batch can retry.
	const FString FailedName = TEXT("ZenRuntimeFailedCallback-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId FailedHeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(FailedName, FormatName);
	const FIoChunkId FailedResourceId = UE::ShaderLibrary::Zen::GetRawResourceChunkId(ShaderCodeArchive::GetShaderCodeArchiveChunkId(FailedName, FormatName), RawHash);
	Fixture.AddChunk(FailedHeaderId, MakeRuntimeHeader(FailedName, Format, RawHash, false));
	TRefCountPtr<FRHIShaderLibrary> FailedLibrary = CreateDirectZenShaderCodeArchive(Platform, FailedName, FIoDispatcher::Get());
	Test.TestTrue(TEXT("Failed-batch fixture opens"), FailedLibrary != nullptr);
	if (FailedLibrary)
	{
		FIoBatch FailedBatch = FIoDispatcher::Get().NewBatch();
		FIoBatch* CurrentBatch = &FailedBatch;
		FIoRequest CurrentRequest;
		FGraphEventRef Completion;
		int32 CallbackCalls = 0;
		auto AttachBorrowedRead = [&CurrentBatch, &CurrentRequest, &Completion, &CallbackCalls, FailedResourceId](
			const FIoChunkId& Id, FGraphEventRef InCompletion) -> FCoreDelegates::FShaderReadRequestResult
		{
			check(Id == FailedResourceId);
			++CallbackCalls;
			Completion = InCompletion;
			CurrentRequest = CurrentBatch->Read(Id, FIoReadOptions(), IoDispatcherPriority_Medium);
#if USE_MMAPPED_SHADERARCHIVE
			return FCoreDelegates::FShaderReadRequestResult(CurrentRequest, FIoStatus(EIoErrorCode::NotFound));
#else
			return CurrentRequest;
#endif
		};
		const bool bFailedPreloaded = FailedLibrary->PreloadShaderMap(0, AttachBorrowedRead);
		Test.TestTrue(TEXT("Missing borrowed resource acquires map claims"), bFailedPreloaded);
		Test.TestEqual(TEXT("Shared missing resource attaches only one callback"), CallbackCalls, 1);
		if (bFailedPreloaded && Completion.IsValid())
		{
			FailedBatch.IssueAndDispatchSubsequents(Completion);
			FGraphEventArray Events;
			Events.Add(Completion);
			Test.TestTrue(TEXT("Failed borrowed batch completes within bound"), WaitForEvents(Events, 5.0));
			Test.TestFalse(TEXT("Borrowed missing-resource request reports failure"), CurrentRequest.Status().IsOk());
			Test.TestEqual(TEXT("Absent resource was not served by fixture"), Backend.GetReadCount(FailedResourceId), 0);
		}
		else
		{
			Test.AddError(TEXT("Missing-resource callback did not attach a borrowed batch request"));
		}
		if (bFailedPreloaded)
		{
			Fixture.AddChunk(FailedResourceId, Body);
			FIoBatch RetryBatch = FIoDispatcher::Get().NewBatch();
			CurrentBatch = &RetryBatch;
			CurrentRequest = FIoRequest();
			Completion.SafeRelease();
			CallbackCalls = 0;
			const bool bRetryPreloaded = FailedLibrary->PreloadShaderMap(0, AttachBorrowedRead);
			Test.TestTrue(TEXT("Failed borrowed read can retry on the same library"), bRetryPreloaded);
			Test.TestEqual(TEXT("Shared retry attaches only one callback"), CallbackCalls, 1);
			if (bRetryPreloaded && Completion.IsValid())
			{
				RetryBatch.IssueAndDispatchSubsequents(Completion);
				FGraphEventArray Events;
				Events.Add(Completion);
				Test.TestTrue(TEXT("Retried borrowed batch completes within bound"), WaitForEvents(Events, 5.0));
				Test.TestTrue(TEXT("Retried borrowed request succeeds"), CurrentRequest.Status().IsOk());
				Test.TestEqual(TEXT("Retried borrowed batch reads once"), Backend.GetReadCount(FailedResourceId), 1);
			}
			else
			{
				Test.AddError(TEXT("Retry callback did not attach a borrowed batch request"));
			}
			if (bRetryPreloaded)
			{
				FailedLibrary->ReleasePreloadedShader(1);
				FailedLibrary->ReleasePreloadedShader(0);
			}
			FailedLibrary->ReleasePreloadedShader(1);
			FailedLibrary->ReleasePreloadedShader(0);
		}
		FailedLibrary->OnCloseShaderCode();
		FailedLibrary->Teardown();
	}
	const FString CallerName = TEXT("ZenRuntimeFallbackCaller-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString FallbackName = ShaderCodeArchive::GetFallbackLibraryName(CallerName);
	TArray<uint8> FallbackBytes = MakeRuntimeHeader(FallbackName, Format, RawHash);
	TRefCountPtr<FRHIShaderLibrary> FallbackLibrary = CreateZenShaderCodeArchiveFromHeader(
		Platform, CallerName, FallbackName, FIoDispatcher::Get(), MakeMemoryView(FallbackBytes));
	Test.TestTrue(TEXT("Fallback-address header accepts its stored identity"), FallbackLibrary != nullptr);
	if (FallbackLibrary)
	{
		Test.TestEqual(TEXT("Fallback retains caller-visible library name"), FallbackLibrary->GetName(), CallerName);
		const FIoChunkId FallbackResourceId = UE::ShaderLibrary::Zen::GetRawResourceChunkId(ShaderCodeArchive::GetShaderCodeArchiveChunkId(FallbackName, FormatName), RawHash);
		int32 FallbackResolved = 0;
		FallbackLibrary->ResolveShaderMap(0, [&FallbackResolved, FallbackResourceId](const FIoChunkId& Id)
		{
			check(Id == FallbackResourceId);
			++FallbackResolved;
		});
		Test.TestEqual(TEXT("Fallback resources address the stored twin identity"), FallbackResolved, 2);
		FallbackLibrary->OnCloseShaderCode();
		FallbackLibrary->Teardown();
	}
	const FString EmptyName = TEXT("ZenRuntimeEmptyFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId EmptyHeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(EmptyName, FormatName);
	FFixtureWriter EmptyHeader;
	EmptyHeader.U32(UE::ShaderLibrary::Zen::RuntimeHeaderTag);
	EmptyHeader.Identity(EmptyName);
	EmptyHeader.Identity(Format);
	EmptyHeader.U32(12);
	EmptyHeader.U32(0); // maps
	EmptyHeader.U32(0); // selected shaders
	EmptyHeader.U32(0); // membership indices
	Fixture.AddChunk(EmptyHeaderId, MoveTemp(EmptyHeader.Bytes));
	TRefCountPtr<FRHIShaderLibrary> EmptyLibrary = CreateDirectZenShaderCodeArchive(Platform, EmptyName, FIoDispatcher::Get());
	Test.TestTrue(TEXT("Conversion-only empty runtime header is valid"), EmptyLibrary != nullptr);
	if (EmptyLibrary)
	{
		Test.TestEqual(TEXT("Empty header has zero maps"), EmptyLibrary->GetNumShaderMaps(), 0);
		Test.TestEqual(TEXT("Empty header has zero selected shaders"), EmptyLibrary->GetNumShaders(), 0);
		EmptyLibrary->OnCloseShaderCode();
		EmptyLibrary->Teardown();
	}
	const FString MalformedName = TEXT("ZenRuntimeMalformedFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId MalformedHeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(MalformedName, FormatName);
	TArray<uint8> Malformed = MakeRuntimeHeader(MalformedName, Format, RawHash);
	Malformed.Pop(); // Truncated membership index.
	Fixture.AddChunk(MalformedHeaderId, MoveTemp(Malformed));
	Test.TestTrue(TEXT("Truncated ZLH5 header is rejected"), CreateDirectZenShaderCodeArchive(Platform, MalformedName, FIoDispatcher::Get()) == nullptr);
	Test.TestEqual(TEXT("Malformed header is read only once"), Backend.GetReadCount(MalformedHeaderId), 1);

	// A ready non-ZLH5 header is handed to the existing packed decoder from the same one-read path.
	const FString PackedName = TEXT("ZenRuntimePackedFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId PackedHeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(PackedName, FormatName);
	FIoStoreShaderCodeArchiveHeader PackedHeader;
	TArray<uint8> PackedBytes;
	{
		FMemoryWriter Writer(PackedBytes);
		FIoStoreShaderCodeArchive::SaveIoStoreShaderCodeArchive(PackedHeader, Writer);
	}
	Fixture.AddChunk(PackedHeaderId, MoveTemp(PackedBytes));
	TRefCountPtr<FRHIShaderLibrary> PackedLibrary = CreateDirectZenShaderCodeArchive(Platform, PackedName, FIoDispatcher::Get());
	Test.TestTrue(TEXT("Ready packed header still opens through existing decoder"), PackedLibrary != nullptr);
	if (PackedLibrary)
	{
		Test.TestEqual(TEXT("Empty packed library has no maps"), PackedLibrary->GetNumShaderMaps(), 0);
		Test.TestEqual(TEXT("Empty packed library has no shaders"), PackedLibrary->GetNumShaders(), 0);
		Test.TestEqual(TEXT("Packed path uses one ready-header read"), Backend.GetReadCount(PackedHeaderId), 1);
		PackedLibrary->OnCloseShaderCode();
		PackedLibrary->Teardown();
	}

	const FString UnknownName = TEXT("ZenRuntimeUnknownFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId UnknownHeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(UnknownName, FormatName);
	TArray<uint8> UnknownTag;
	UnknownTag.AddZeroed(4);
	Fixture.AddChunk(UnknownHeaderId, MoveTemp(UnknownTag));
	Test.TestTrue(TEXT("Unknown tag is rejected by packed decoder"), CreateDirectZenShaderCodeArchive(Platform, UnknownName, FIoDispatcher::Get()) == nullptr);
	Test.TestEqual(TEXT("Unknown tag is dispatched from one read"), Backend.GetReadCount(UnknownHeaderId), 1);

	{
		// A library published as package libraries: its chunk lists them and they open as one library.
		const FString BaseName = TEXT("ZenIndexFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString NameA = BaseName / TEXT("PluginA");
		const FString NameB = BaseName / TEXT("PluginB");
		TArray<uint8> OtherBody = MakeResourceBody();
		OtherBody.Last() = 0x65;
		const FIoHash OtherRawHash = FIoHash::HashBuffer(OtherBody.GetData(), OtherBody.Num());
		const FIoChunkId IndexId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(BaseName, FormatName);
		const FIoChunkId HeaderIdA = ShaderCodeArchive::GetShaderCodeArchiveChunkId(NameA, FormatName);
		const FIoChunkId HeaderIdB = ShaderCodeArchive::GetShaderCodeArchiveChunkId(NameB, FormatName);
		FFixtureWriter Index;
		Index.U32(UE::ShaderLibrary::Zen::LibraryIndexTag);
		Index.U32(3);
		Index.Identity(NameA);
		Index.Identity(NameB);
		Index.Identity(BaseName / TEXT("NotPublished"));
		Fixture.AddChunk(IndexId, MoveTemp(Index.Bytes));
		// A has shader maps 11 and 22 with one stored form; B has shader map 11 and another stored form of shader 7.
		Fixture.AddChunk(HeaderIdA, MakeRuntimeHeader(NameA, Format, RawHash));
		Fixture.AddChunk(HeaderIdB, MakeRuntimeHeader(NameB, Format, RawHash, false, SF_Vertex, OtherRawHash));
		TRefCountPtr<FRHIShaderLibrary> Merged = CreateDirectZenShaderCodeArchive(Platform, BaseName, FIoDispatcher::Get());
		Test.TestTrue(TEXT("An index chunk opens its package libraries as one library"), Merged != nullptr);
		if (Merged)
		{
			Test.TestEqual(TEXT("The first listed header is read once"), Backend.GetReadCount(HeaderIdA), 1);
			Test.TestEqual(TEXT("The second listed header is read once"), Backend.GetReadCount(HeaderIdB), 1);
			Test.TestEqual(TEXT("Shader maps of both libraries, the shared one once"), Merged->GetNumShaderMaps(), 2);
			Test.TestEqual(TEXT("Shaders of both libraries, once each"), Merged->GetNumShaders(), 2);
			Test.TestEqual(TEXT("A shader map of one library is found"), Merged->FindShaderMapIndex(MapHash22), 1);
			Test.TestEqual(TEXT("Slot order survives the merge"), Merged->GetShaderIndex(0, 0), 1);
			// Of two stored forms the smaller raw hash is read, through the library whose header selects it.
			const bool bOtherSmaller = OtherRawHash < RawHash;
			const FIoChunkId Expected = UE::ShaderLibrary::Zen::GetRawResourceChunkId(bOtherSmaller ? HeaderIdB : HeaderIdA, bOtherSmaller ? OtherRawHash : RawHash);
			TArray<FIoChunkId> Resolved;
			Merged->ResolveShaderMap(0, [&Resolved](const FIoChunkId& ChunkId) { Resolved.Add(ChunkId); });
			Test.TestTrue(TEXT("The smaller stored form is addressed through its library"), Resolved.Contains(Expected));
			Merged->OnCloseShaderCode();
			Merged->Teardown();
		}
		// Libraries whose shaders and shader maps interleave: the merged library has them by hash, and each slot its shader.
		{
			using FMapSpec = TPair<uint64, TArray<uint64>>;
			auto MakeHeader = [&](const FString& Name, TConstArrayView<FMapSpec> MapSpecs)
			{
				TArray<uint64> ShaderHashes;
				for (const FMapSpec& Map : MapSpecs)
				{
					for (uint64 ShaderHash : Map.Value) { ShaderHashes.AddUnique(ShaderHash); }
				}
				ShaderHashes.Sort();
				FFixtureWriter Writer;
				Writer.U32(UE::ShaderLibrary::Zen::RuntimeHeaderTag);
				Writer.Identity(Name);
				Writer.Identity(Format);
				Writer.U32(12);
				Writer.U32(MapSpecs.Num());
				uint32 First = 0;
				for (const FMapSpec& Map : MapSpecs)
				{
					Writer.U64(Map.Key);
					Writer.U32(First);
					Writer.U32(Map.Value.Num());
					First += Map.Value.Num();
				}
				Writer.U32(ShaderHashes.Num());
				for (uint64 ShaderHash : ShaderHashes) { Writer.Descriptor(ShaderHash, RawHash, 4); }
				Writer.U32(First);
				for (const FMapSpec& Map : MapSpecs)
				{
					for (uint64 ShaderHash : Map.Value) { Writer.U32(ShaderHashes.IndexOfByKey(ShaderHash)); }
				}
				return MoveTemp(Writer.Bytes);
			};
			auto AddIndexed = [&](const FString& Base, TConstArrayView<TArray<FMapSpec>> Libraries)
			{
				FFixtureWriter IndexWriter;
				IndexWriter.U32(UE::ShaderLibrary::Zen::LibraryIndexTag);
				IndexWriter.U32(Libraries.Num());
				for (int32 LibraryIndex = 0; LibraryIndex < Libraries.Num(); ++LibraryIndex)
				{
					const FString Name = Base / FString::Printf(TEXT("Library%d"), LibraryIndex);
					IndexWriter.Identity(Name);
					Fixture.AddChunk(ShaderCodeArchive::GetShaderCodeArchiveChunkId(Name, FormatName), MakeHeader(Name, Libraries[LibraryIndex]));
				}
				Fixture.AddChunk(ShaderCodeArchive::GetShaderCodeArchiveChunkId(Base, FormatName), MoveTemp(IndexWriter.Bytes));
			};
			// The first library's shaders sort after and between those of the second, which has a shader map of its own.
			const TArray<FMapSpec> First = { FMapSpec(100, { 60, 50 }) };
			const TArray<FMapSpec> Second = { FMapSpec(100, { 60, 50 }), FMapSpec(200, { 55, 10 }) };
			const FString InterleavedBase = TEXT("ZenIndexInterleaved-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
			AddIndexed(InterleavedBase, { First, Second });
			TRefCountPtr<FRHIShaderLibrary> Interleaved = CreateDirectZenShaderCodeArchive(Platform, InterleavedBase, FIoDispatcher::Get());
			if (Test.TestTrue(TEXT("Libraries with interleaved shaders open as one library"), Interleaved != nullptr))
			{
				Test.TestEqual(TEXT("Interleaved shader maps, the shared one once"), Interleaved->GetNumShaderMaps(), 2);
				Test.TestEqual(TEXT("Interleaved shaders, once each"), Interleaved->GetNumShaders(), 4);
				// Shaders by hash: 10, 50, 55, 60.
				FShaderHash SharedMapHash;
				SharedMapHash.Hash = 100;
				FShaderHash OwnMapHash;
				OwnMapHash.Hash = 200;
				const int32 SharedMap = Interleaved->FindShaderMapIndex(SharedMapHash);
				const int32 OwnMap = Interleaved->FindShaderMapIndex(OwnMapHash);
				Test.TestTrue(TEXT("Shader maps are in hash order"), SharedMap == 0 && OwnMap == 1);
				Test.TestTrue(TEXT("The slots of the shared shader map keep their shaders"),
					Interleaved->GetShaderIndex(SharedMap, 0) == 3 && Interleaved->GetShaderIndex(SharedMap, 1) == 1);
				Test.TestTrue(TEXT("The slots of the second library's own shader map keep their shaders"),
					Interleaved->GetShaderIndex(OwnMap, 0) == 2 && Interleaved->GetShaderIndex(OwnMap, 1) == 0);
				Interleaved->OnCloseShaderCode();
				Interleaved->Teardown();
			}
			// The same number of shaders in a shader map, but another shader in a slot.
			const TArray<FMapSpec> OtherSlot = { FMapSpec(100, { 61, 50 }) };
			const FString OtherSlotBase = TEXT("ZenIndexOtherSlot-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
			AddIndexed(OtherSlotBase, { First, OtherSlot });
			Test.TestTrue(TEXT("Libraries that give a slot of one shader map different shaders do not open"),
				CreateDirectZenShaderCodeArchive(Platform, OtherSlotBase, FIoDispatcher::Get()) == nullptr);
		}
		// An index without names, or cut short, does not open.
		for (int32 Case = 0; Case < 2; ++Case)
		{
			const FString BrokenName = TEXT("ZenIndexBroken-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
			FFixtureWriter Broken;
			Broken.U32(UE::ShaderLibrary::Zen::LibraryIndexTag);
			Broken.U32(Case);
			if (Case == 1)
			{
				Broken.U32(100); // A name longer than the chunk.
			}
			Fixture.AddChunk(ShaderCodeArchive::GetShaderCodeArchiveChunkId(BrokenName, FormatName), MoveTemp(Broken.Bytes));
			Test.TestTrue(TEXT("A malformed index does not open"), CreateDirectZenShaderCodeArchive(Platform, BrokenName, FIoDispatcher::Get()) == nullptr);
		}
		// Two libraries that give one shader map different shaders do not open.
		const FString BadBase = TEXT("ZenIndexConflict-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		FFixtureWriter BadIndex;
		BadIndex.U32(UE::ShaderLibrary::Zen::LibraryIndexTag);
		BadIndex.U32(2);
		BadIndex.Identity(BadBase / TEXT("A"));
		BadIndex.Identity(BadBase / TEXT("B"));
		Fixture.AddChunk(ShaderCodeArchive::GetShaderCodeArchiveChunkId(BadBase, FormatName), MoveTemp(BadIndex.Bytes));
		Fixture.AddChunk(ShaderCodeArchive::GetShaderCodeArchiveChunkId(BadBase / TEXT("A"), FormatName), MakeRuntimeHeader(BadBase / TEXT("A"), Format, RawHash));
		FFixtureWriter Conflicting;
		Conflicting.U32(UE::ShaderLibrary::Zen::RuntimeHeaderTag);
		Conflicting.Identity(BadBase / TEXT("B"));
		Conflicting.Identity(Format);
		Conflicting.U32(12);
		Conflicting.U32(1);
		Conflicting.U64(11); Conflicting.U32(0); Conflicting.U32(1);
		Conflicting.U32(1);
		Conflicting.Descriptor(3, RawHash, 4, SF_Vertex);
		Conflicting.U32(1);
		Conflicting.U32(0);
		Fixture.AddChunk(ShaderCodeArchive::GetShaderCodeArchiveChunkId(BadBase / TEXT("B"), FormatName), MoveTemp(Conflicting.Bytes));
		Test.TestTrue(TEXT("Libraries that disagree on a shader map do not open"),
			CreateDirectZenShaderCodeArchive(Platform, BadBase, FIoDispatcher::Get()) == nullptr);
	}
	return true;
}

#if RHI_RAYTRACING
static bool TestZenSkippedPreload(FAutomationTestBase& Test)
{
	if (!Test.TestTrue(TEXT("Dispatcher is initialized"), FIoDispatcher::IsInitialized()) ||
		!Test.TestFalse(TEXT("This test requires ray tracing disabled at startup"), IsRayTracingAllowed()))
	{
		return false;
	}
	const EShaderPlatform Platform = GMaxRHIShaderPlatform;
	const FString Format = FDataDrivenShaderPlatformInfo::GetShaderFormat(Platform).ToString()
		+ TEXT("-") + FDataDrivenShaderPlatformInfo::GetName(Platform).ToString();
	const FName FormatName(*Format);
	const FString Name = TEXT("ZenRuntimeSkippedPreload-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	TArray<uint8> Body = MakeResourceBody();
	Body[8] = SF_RayGen;
	const FIoHash RawHash = FIoHash::HashBuffer(Body.GetData(), Body.Num());
	const FIoChunkId HeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(Name, FormatName);
	const FIoChunkId ResourceId = UE::ShaderLibrary::Zen::GetRawResourceChunkId(ShaderCodeArchive::GetShaderCodeArchiveChunkId(Name, FormatName), RawHash);
	FZenFixtureBackend& Backend = GetFixtureBackend();
	FFixtureScope Fixture(Backend);
	Fixture.AddChunk(HeaderId, MakeRuntimeHeader(Name, Format, RawHash, false, SF_RayGen));
	Fixture.AddChunk(ResourceId, MoveTemp(Body));
	TRefCountPtr<FRHIShaderLibrary> Library = CreateDirectZenShaderCodeArchive(Platform, Name, FIoDispatcher::Get());
	if (!Test.TestTrue(TEXT("Ray-tracing fixture opens"), Library != nullptr)) { return false; }
	Backend.HoldChunk(ResourceId);
	FScopedCVar<int32> CreateOnLoad(TEXT("r.CreateShadersOnLoad"), 1, TEXT("ZenSkippedPreloadIssue"));
	FGraphEventArray IssuedEvents;
	const bool bIssued = Library->PreloadShader(0, IssuedEvents);
	Test.TestTrue(TEXT("First claim issues its read"), bIssued);
	if (bIssued)
	{
		Test.TestTrue(TEXT("Read reaches held backend"), WaitForReadCount(Backend, ResourceId, 1, 5.0));
		Test.TestFalse(TEXT("First read remains pending"), WaitForEvents(IssuedEvents, 0.001));
		bool bSkippedMap;
		{
			FScopedCVar<int32> SkipOnLoad(TEXT("r.CreateShadersOnLoad"), 0, TEXT("ZenSkippedPreloadSkip"));
			FGraphEventArray SkippedEvents;
			bSkippedMap = Library->PreloadShaderMap(0, SkippedEvents);
			Test.TestTrue(TEXT("Skipped map claims coexist with issued resource"), bSkippedMap);
			Test.TestEqual(TEXT("Skipped claims do not issue another read"), Backend.GetReadCount(ResourceId), 1);
		}
		FGraphEventArray JoinedEvents;
		const bool bJoined = Library->PreloadShader(0, JoinedEvents);
		Test.TestTrue(TEXT("Issued resource remains preloadable after skipped claims"), bJoined);
		Backend.CompleteHeld(ResourceId);
		Test.TestTrue(TEXT("Original read completes"), WaitForEvents(IssuedEvents, 5.0));
		if (bJoined)
		{
			Test.TestTrue(TEXT("Joined read completes"), WaitForEvents(JoinedEvents, 5.0));
			Library->ReleasePreloadedShader(0);
		}
		if (bSkippedMap)
		{
			Library->ReleasePreloadedShader(1);
			Library->ReleasePreloadedShader(0);
		}
		Library->ReleasePreloadedShader(0);
		FGraphEventArray FreshEvents;
		const bool bFresh = Library->PreloadShader(0, FreshEvents);
		Test.TestTrue(TEXT("Resource can preload after all references drain"), bFresh);
		if (bFresh)
		{
			Test.TestTrue(TEXT("Fresh read completes"), WaitForEvents(FreshEvents, 5.0));
			Test.TestEqual(TEXT("Balanced claims allow a fresh read generation"), Backend.GetReadCount(ResourceId), 2);
			Library->ReleasePreloadedShader(0);
		}
	}
	Backend.CompleteHeld(ResourceId);
	Library->OnCloseShaderCode();
	Library->Teardown();
	return true;
}
#endif


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZenShaderLibraryRuntimeTest,
	"System.RenderCore.Shaders.ZenRuntimeLibrary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext
		| EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)
bool FZenShaderLibraryRuntimeTest::RunTest(const FString& Parameters)
{
	if (FIoDispatcher::IsInitialized() && !GetFixtureBackend().IsMultithreaded())
	{
		AddInfo(TEXT("Skipping held-read runtime fixtures: the I/O dispatcher is single-threaded."));
		return true;
	}
	bool bOk = true;
	PushContext(TEXT("ZenRuntimeLibrary"));
	bOk &= TestZenRuntimeLibrary(*this);
	PopContext();
#if RHI_RAYTRACING
	if (!IsRayTracingAllowed())
	{
		PushContext(TEXT("ZenSkippedPreload"));
		bOk &= TestZenSkippedPreload(*this);
		PopContext();
	}
	else
	{
		AddInfo(TEXT("Skipping ray-tracing-disabled preload fixture: ray tracing is enabled."));
	}
#endif
	return bOk;
}

// Explicitly run in an isolated process with -ZenRuntimeIsolatedPinProviderTest
// and -dpcvars=iostore.EnableChunkPinProvider=1.
// Registration replaces the process provider; there is no previous-provider restore API.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZenShaderLibraryPinProviderTest,
	"System.RenderCore.Shaders.ZenRuntimePinProvider",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext
		| EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)
bool FZenShaderLibraryPinProviderTest::RunTest(const FString& Parameters)
{
	if (!FParse::Param(FCommandLine::Get(), TEXT("ZenRuntimeIsolatedPinProviderTest")))
	{
		AddInfo(TEXT("Skipping isolated pin-provider fixture: -ZenRuntimeIsolatedPinProviderTest was not selected."));
		return true;
	}
	if (!FIoDispatcher::IsInitialized()
		|| !FCoreInternalDelegates::AreIoChunkPinsEnabled())
	{
		AddError(TEXT("Run in an initialized isolated process with -ZenRuntimeIsolatedPinProviderTest and iostore.EnableChunkPinProvider=1 at startup"));
		return false;
	}
	if (!GetFixtureBackend().IsMultithreaded())
	{
		AddInfo(TEXT("Skipping held-read pin-provider fixture: the I/O dispatcher is single-threaded."));
		return true;
	}
	const EShaderPlatform Platform = GMaxRHIShaderPlatform;
	const FString Format = FDataDrivenShaderPlatformInfo::GetShaderFormat(Platform).ToString()
		+ TEXT("-") + FDataDrivenShaderPlatformInfo::GetName(Platform).ToString();
	const FName FormatName(*Format);
	const FString Name = TEXT("ZenRuntimePinFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId HeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(Name, FormatName);
	const TArray<uint8> Body = MakeResourceBody();
	const FIoHash RawHash = FIoHash::HashBuffer(Body.GetData(), Body.Num());
	const FIoChunkId ResourceId = UE::ShaderLibrary::Zen::GetRawResourceChunkId(ShaderCodeArchive::GetShaderCodeArchiveChunkId(Name, FormatName), RawHash);
	FZenFixtureBackend& Backend = GetFixtureBackend();
	FFixtureScope Fixture(Backend);
	Fixture.AddChunk(HeaderId, MakeRuntimeHeader(Name, Format, RawHash, false));
	Fixture.AddChunk(ResourceId, Body);
	Backend.HoldChunk(ResourceId);
	struct FPinState
	{
		std::atomic<int32> Attempts{0};
		std::atomic<int32> Acquired{0};
		std::atomic<int32> Released{0};
		std::atomic<bool> bAllow{false};
		std::atomic<bool> bUnexpectedId{false};
	};
	TSharedRef<FPinState> State = MakeShared<FPinState>();
	FCoreInternalDelegates::RegisterIoChunkPinProvider(
		[State, ResourceId](TConstArrayView<FIoChunkId> Ids, FIoChunkPinsHandle& OutPins)
		{
			if (Ids.Num() != 1 || Ids[0] != ResourceId)
			{
				State->bUnexpectedId.store(true);
				return true; // Do not deny unrelated process reads.
			}
			++State->Attempts;
			if (!State->bAllow.load()) { return false; }
			++State->Acquired;
			OutPins = MakeShareable(new uint8, [State](uint8* Token) { delete Token; ++State->Released; });
			return true;
		});
	TRefCountPtr<FRHIShaderLibrary> Library = CreateDirectZenShaderCodeArchive(Platform, Name, FIoDispatcher::Get());
	TestTrue(TEXT("Pinned fixture opens"), Library != nullptr);
	if (Library)
	{
		FGraphEventArray RefusedEvents;
		TestFalse(TEXT("Provider refusal rolls back preload"), Library->PreloadShader(0, RefusedEvents));
		TestEqual(TEXT("Refusal issues no body read"), Backend.GetReadCount(ResourceId), 0);
		TestEqual(TEXT("Provider saw one refused attempt"), State->Attempts.load(), 1);
		State->bAllow.store(true);
		FGraphEventArray Events;
		const bool bPreloaded = Library->PreloadShader(0, Events);
		TestTrue(TEXT("Provider-backed retry acquires claim"), bPreloaded);
		if (bPreloaded)
		{
			TestTrue(TEXT("Held read reaches fixture"), WaitForReadCount(Backend, ResourceId, 1, 5.0));
			TestEqual(TEXT("Provider retried after refusal"), State->Attempts.load(), 2);
			TestEqual(TEXT("Only retry acquired a pin"), State->Acquired.load(), 1);
			Library->OnCloseShaderCode();
			TestEqual(TEXT("Close retains pin during held read"), State->Released.load(), 0);
			Backend.CompleteHeld(ResourceId);
			TestTrue(TEXT("Held read completes"), WaitForEvents(Events, 5.0));
			Library->ReleasePreloadedShader(0);
			TestEqual(TEXT("Final claim releases pin"), State->Released.load(), 1);
		}
		else
		{
			Backend.CompleteHeld(ResourceId);
			Library->OnCloseShaderCode();
		}
		Library->Teardown();
	}
	else { Backend.CompleteHeld(ResourceId); }
	// A refused retry must not discard the failed read still owned by an earlier preload.
	Backend.RemoveChunk(ResourceId);
	State->bAllow.store(true);
	TRefCountPtr<FRHIShaderLibrary> RetryLibrary = CreateDirectZenShaderCodeArchive(Platform, Name, FIoDispatcher::Get());
	TestTrue(TEXT("Retry pin fixture opens"), RetryLibrary != nullptr);
	if (RetryLibrary)
	{
		FGraphEventArray FailedEvents;
		const bool bIssued = RetryLibrary->PreloadShader(0, FailedEvents);
		TestTrue(TEXT("Missing resource acquires initial pin"), bIssued);
		if (bIssued)
		{
			TestTrue(TEXT("Missing resource completes"), WaitForEvents(FailedEvents, 5.0));
			const int32 ReleasedBeforeRetry = State->Released.load();
			State->bAllow.store(false);
			FGraphEventArray RetryEvents;
			TestFalse(TEXT("Retry pin acquisition is refused"), RetryLibrary->PreloadShader(0, RetryEvents));
			TestEqual(TEXT("Refused retry retains previous pin"), State->Released.load(), ReleasedBeforeRetry);
			RetryLibrary->ReleasePreloadedShader(0);
			TestEqual(TEXT("Previous claim releases its pin"), State->Released.load(), ReleasedBeforeRetry + 1);
		}
		RetryLibrary->OnCloseShaderCode();
		RetryLibrary->Teardown();
	}
	FCoreInternalDelegates::UnregisterIoChunkPinProvider();
	TestFalse(TEXT("Provider sees only fixture resource"), State->bUnexpectedId.load());
	return true;
}

namespace
{
	class FCapturedZenExternalReadArchive final : public FArchive
	{
	public:
		virtual void Serialize(void*, int64) override {}
		virtual bool AttachExternalReadDependency(FExternalReadCallback& ReadCallback) override
		{
			Callback = MoveTemp(ReadCallback);
			return true;
		}
		FExternalReadCallback Callback;
	};
}

// Explicitly run in a cooked selected-direct-Zen game; editor mode cannot take this path.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZenShaderLibraryExternalReadLifetimeTest,
	"System.RenderCore.Shaders.ZenRuntimeExternalReadLifetime",
	EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)
bool FZenShaderLibraryExternalReadLifetimeTest::RunTest(const FString& Parameters)
{
	if (!IsSelectedDirectZenShaderLibraryInput())
	{
		AddInfo(TEXT("Skipping external-read lifetime fixture: no direct-Zen cooked input is selected."));
		return true;
	}
	if (!FIoDispatcher::IsInitialized() || !IsInGameThread())
	{
		AddError(TEXT("Run on the game thread in a cooked selected-direct-Zen game"));
		return false;
	}
	if (!GetFixtureBackend().IsMultithreaded())
	{
		AddInfo(TEXT("Skipping held-read lifetime fixture: the I/O dispatcher is single-threaded."));
		return true;
	}
	const EShaderPlatform Platform = GMaxRHIShaderPlatform;
	const FString Format = FDataDrivenShaderPlatformInfo::GetShaderFormat(Platform).ToString()
		+ TEXT("-") + FDataDrivenShaderPlatformInfo::GetName(Platform).ToString();
	const FName FormatName(*Format);
	const FString Name = TEXT("ZenRuntimeLifetimeFixture-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FIoChunkId HeaderId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(Name, FormatName);
	const TArray<uint8> Body = MakeResourceBody();
	const FIoHash RawHash = FIoHash::HashBuffer(Body.GetData(), Body.Num());
	const FIoChunkId ResourceId = UE::ShaderLibrary::Zen::GetRawResourceChunkId(ShaderCodeArchive::GetShaderCodeArchiveChunkId(Name, FormatName), RawHash);
	FZenFixtureBackend& Backend = GetFixtureBackend();
	FFixtureScope Fixture(Backend);
	Fixture.AddChunk(HeaderId, MakeRuntimeHeader(Name, Format, RawHash, false));
	Fixture.AddChunk(ResourceId, Body);
	Backend.HoldChunk(ResourceId);
	TUniquePtr<FShaderLibraryInstance> Instance(FShaderLibraryInstance::Create(Platform, FString(), Name, INDEX_NONE));
	TestTrue(TEXT("Selected direct-Zen instance opens fixture"), Instance.IsValid());
	if (!Instance) { Backend.CompleteHeld(ResourceId); return false; }
	FCapturedZenExternalReadArchive Archive;
	const bool bPreloaded = Instance->PreloadShader(0, &Archive);
	TestTrue(TEXT("Package-style preload acquires fixture resource"), bPreloaded);
	if (bPreloaded)
	{
		TestTrue(TEXT("External-read callback attached"), static_cast<bool>(Archive.Callback));
		TestTrue(TEXT("Held read reaches fixture"), WaitForReadCount(Backend, ResourceId, 1, 5.0));
		if (Archive.Callback)
		{
			TestFalse(TEXT("Callback reports pending read"), Archive.Callback(-1.0));
		}
		Instance->Library->OnCloseShaderCode();
		Instance->ReleasePreloadedShader(0);
		const bool bCanTeardown = Instance->CanTeardown();
		TestTrue(TEXT("Released preload permits teardown with callback retained"), bCanTeardown);
		if (!bCanTeardown)
		{
			// Keep failure cleanup safe if the callback unexpectedly retains the instance.
			Archive.Callback = FExternalReadCallback();
		}
		Instance.Reset();
		Backend.CompleteHeld(ResourceId);
		if (Archive.Callback)
		{
			const double Deadline = FPlatformTime::Seconds() + 5.0;
			bool bComplete = Archive.Callback(-1.0);
			while (!bComplete && FPlatformTime::Seconds() < Deadline)
			{
				FPlatformProcess::Sleep(0.001f);
				bComplete = Archive.Callback(-1.0);
			}
			TestTrue(TEXT("External read completes after instance destruction"), bComplete);
			Archive.Callback = FExternalReadCallback();
		}
	}
	else { Backend.CompleteHeld(ResourceId); Instance->Library->OnCloseShaderCode(); }
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
#include "Algo/BinarySearch.h"
#include "Algo/Reverse.h"
#include "Math/RandomStream.h"
