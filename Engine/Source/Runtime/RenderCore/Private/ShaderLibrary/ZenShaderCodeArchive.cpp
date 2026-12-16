// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ZenShaderCodeArchive.h"

#include "Async/TaskGraphInterfaces.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformProperties.h"
#include "CoreGlobals.h"
#include "IO/IoDispatcher.h"
#include "Misc/CoreDelegatesInternal.h"
#include "Misc/ScopeLock.h"
#include "Misc/Optional.h"
#include "HAL/IConsoleManager.h"
#include "RenderUtils.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/IoStoreTrace.h"
#include "RHI.h"
#include "ShaderCodeArchive.h"
#include "ShaderCodeLibrary.h"
#include "ShaderCore.h"
#include "ShaderLibrary/ShaderCodeLibraryUtilities.h"
#include "ShaderLibrary/ZenShaderLibraryFormat.h"
#include "Stats/Stats.h"
#include "Containers/StringConv.h"
#include "Containers/HashTable.h"

extern int32 GetShaderCodeArchivePriority();

namespace
{
	using namespace UE::ShaderLibrary::Zen;

	class FWireReader
	{
	public:
		explicit FWireReader(FMemoryView InBytes) : Cursor(static_cast<const uint8*>(InBytes.GetData())), Remaining(InBytes.GetSize()) {}
		bool ReadU8(uint8& Out)
		{
			if (Remaining < 1) { return false; }
			Out = *Cursor++;
			--Remaining;
			return true;
		}
		bool ReadU32(uint32& Out)
		{
			if (Remaining < 4) { return false; }
			Out = 0;
			for (uint32 Shift = 0; Shift < 32; Shift += 8) { Out |= static_cast<uint32>(*Cursor++) << Shift; }
			Remaining -= 4;
			return true;
		}
		bool ReadU64(uint64& Out)
		{
			if (Remaining < 8) { return false; }
			Out = 0;
			for (uint32 Shift = 0; Shift < 64; Shift += 8) { Out |= static_cast<uint64>(*Cursor++) << Shift; }
			Remaining -= 8;
			return true;
		}
		bool ReadBytes(void* Out, uint64 Count)
		{
			if (Count > Remaining) { return false; }
			FMemory::Memcpy(Out, Cursor, Count);
			Cursor += Count;
			Remaining -= Count;
			return true;
		}
		bool ReadIdentity(FString& Out)
		{
			uint32 Count = 0;
			if (!ReadU32(Count) || Count > Remaining || Count > MAX_int32) { return false; }
			FUTF8ToTCHAR Utf16(reinterpret_cast<const ANSICHAR*>(Cursor), static_cast<int32>(Count));
			Out = FString::ConstructFromPtrSize(Utf16.Get(), Utf16.Length());
			Cursor += Count;
			Remaining -= Count;
			return true;
		}
		bool ReadDescriptor(FShaderLibraryResourceDescriptor& Out)
		{
			uint64 Hash = 0;
			uint8 RawHash[20];
			if (!ReadU64(Hash) || !ReadBytes(RawHash, sizeof(RawHash))
				|| !ReadU32(Out.UncompressedSize) || !ReadU32(Out.CompressedSize) || !ReadU8(Out.Frequency)) { return false; }
			Out.ShaderHash.Hash = Hash;
			Out.RawHash = FIoHash::FromView(MakeMemoryView(RawHash));
			return true;
		}
		bool ReadMapRow(FMapRow& Out)
		{
			uint64 Hash = 0;
			if (!ReadU64(Hash) || !ReadU32(Out.FirstMembershipIndex) || !ReadU32(Out.ShaderCount)) { return false; }
			Out.ResourceHash.Hash = Hash;
			return true;
		}
		uint64 GetRemaining() const { return Remaining; }
	private:
		const uint8* Cursor;
		uint64 Remaining;
	};


	// Matches the FShaderCodeResource header in front of a stored resource, including its
	// initialized padding. It is only read here; the published payload is never rewritten.
	// PipelineUsage is not the shader's usage: a cook stores resources without it
	// and the usage comes from the runtime header.
	struct FStoredResourceHeader
	{
		int32 UncompressedSize;
		int32 ShaderCodeSize;
		EShaderFrequency Frequency;
		EShaderPipelineUsageFlags PipelineUsage;
		uint16 Pad1;
	};
	static_assert(sizeof(FStoredResourceHeader) == 12);

	struct FResourceBody
	{
		FIoRequest Request;
#if USE_MMAPPED_SHADERARCHIVE
		TIoStatusOr<FIoMappedRegion> MappedRegionStatus;
#endif
		uint32 StatBytes = 0;
		~FResourceBody()
		{
			Request.Cancel();
#if USE_MMAPPED_SHADERARCHIVE
			if (MappedRegionStatus.IsOk())
			{
				FIoMappedRegion Region = MappedRegionStatus.ConsumeValueOrDie();
				delete Region.MappedFileRegion;
				delete Region.MappedFileHandle;
			}
#endif
			if (StatBytes)
			{
				DEC_DWORD_STAT_BY(STAT_Shaders_ShaderPreloadMemory, StatBytes);
			}
		}
	};

	struct FResourceRead
	{
		TSharedPtr<FResourceBody> Body = MakeShared<FResourceBody>();
		FGraphEventRef Completion;
		FIoChunkPinsHandle Pins;
		bool bIssued = false;
		FResourceRead() { INC_DWORD_STAT_BY(STAT_Shaders_ShaderPreloadMemory, sizeof(FResourceRead)); }
		~FResourceRead() { DEC_DWORD_STAT_BY(STAT_Shaders_ShaderPreloadMemory, sizeof(FResourceRead)); }
	};
	struct FResourceRecord
	{
		FIoHash RawHash;
		FIoChunkId ChunkId;
		uint32 StoredSize = 0;
		int32 References = 0;
		bool bNeverToBePreloaded = false;
		TSharedPtr<FResourceRead> Read;
	};

	class FZenShaderCodeArchive final : public FRHIShaderLibrary
	{
	public:
		FZenShaderCodeArchive(EShaderPlatform InPlatform, const FString& InLibraryName, FIoDispatcher& InDispatcher)
			: FRHIShaderLibrary(InPlatform, InLibraryName), Dispatcher(InDispatcher) {}
		virtual ~FZenShaderCodeArchive() override
		{
			if (bStatsCounted)
			{
				DEC_DWORD_STAT_BY(STAT_Shaders_ShaderResourceMemory, GetSizeBytes());
			}
			Teardown();
		}

		/** One header, checked: its shader maps in hash order, its shaders in hash order and the shaders of each map. */
		struct FHeader
		{
			FIoChunkId LibraryChunkId;
			TArray<FMapRow> Maps;
			TArray<FShaderLibraryResourceDescriptor> Shaders;
			TArray<EShaderPipelineUsageFlags> PipelineUsages;
			TArray<uint32> Membership;
		};

		bool ReadHeader(FMemoryView HeaderBytes, const FString& AddressLibraryName, FName FormatName, FHeader& Out)
		{
			FWireReader Reader(HeaderBytes);
			uint32 Tag = 0;
			FString StoredLibrary;
			FString StoredFormat;
			uint32 MapCount = 0;
			uint32 ShaderCount = 0;
			uint32 IndexCount = 0;
			uint32 StoredResourceHeaderBytes = 0;
			if (!Reader.ReadU32(Tag) || Tag != RuntimeHeaderTag
				|| !Reader.ReadIdentity(StoredLibrary) || !Reader.ReadIdentity(StoredFormat)
				|| !Reader.ReadU32(StoredResourceHeaderBytes) || !Reader.ReadU32(MapCount)
				|| StoredResourceHeaderBytes != sizeof(FStoredResourceHeader)
				|| MapCount > MAX_int32 || MapCount > Reader.GetRemaining() / MapRowWireSize)
			{
				return false;
			}

			if (!StoredLibrary.Equals(AddressLibraryName, ESearchCase::IgnoreCase)
				|| !StoredFormat.Equals(FormatName.ToString(), ESearchCase::IgnoreCase))
			{
				return false;
			}
			Out.LibraryChunkId = ShaderCodeArchive::GetShaderCodeArchiveChunkId(StoredLibrary, FormatName);

			Out.Maps.SetNum(MapCount);
			for (uint32 Index = 0; Index < MapCount; ++Index)
			{
				if (!Reader.ReadMapRow(Out.Maps[Index])
					|| Out.Maps[Index].ShaderCount == 0
					|| (Index && Out.Maps[Index - 1].ResourceHash.Hash >= Out.Maps[Index].ResourceHash.Hash))
				{
					return false;
				}
			}

			if (!Reader.ReadU32(ShaderCount)
				|| ShaderCount > MAX_int32 || ShaderCount > Reader.GetRemaining() / ShaderDescriptorWireSize)
			{
				return false;
			}
			Out.Shaders.SetNum(ShaderCount);
			Out.PipelineUsages.SetNum(ShaderCount);
			for (uint32 Index = 0; Index < ShaderCount; ++Index)
			{
				FShaderLibraryResourceDescriptor& Shader = Out.Shaders[Index];
				uint8 PipelineUsage = 0;
				if (!Reader.ReadDescriptor(Shader)
					|| !Reader.ReadU8(PipelineUsage)
					|| (PipelineUsage & ~static_cast<uint8>(EShaderPipelineUsageFlags::All)) != 0
					|| (Index && Out.Shaders[Index - 1].ShaderHash.Hash >= Shader.ShaderHash.Hash)
					|| Shader.RawHash.IsZero() || Shader.CompressedSize == 0 || Shader.UncompressedSize == 0
					|| Shader.Frequency >= SF_NumFrequencies
					|| Shader.CompressedSize > MAX_int32 || Shader.UncompressedSize > MAX_int32)
				{
					return false;
				}
				Out.PipelineUsages[Index] = static_cast<EShaderPipelineUsageFlags>(PipelineUsage);
			}

			if (!Reader.ReadU32(IndexCount)
				|| IndexCount > MAX_int32 || IndexCount > Reader.GetRemaining() / sizeof(uint32)
				|| (MapCount == 0 && (ShaderCount != 0 || IndexCount != 0)))
			{
				return false;
			}
			Out.Membership.SetNum(IndexCount);
			for (uint32 Index = 0; Index < IndexCount; ++Index)
			{
				if (!Reader.ReadU32(Out.Membership[Index]) || Out.Membership[Index] >= ShaderCount)
				{
					return false;
				}
			}
			uint32 Next = 0;
			for (const FMapRow& Map : Out.Maps)
			{
				if (Map.FirstMembershipIndex != Next || Map.ShaderCount > IndexCount - Next)
				{
					return false;
				}
				Next += Map.ShaderCount;
			}
			return Next == IndexCount && Reader.GetRemaining() == 0;
		}

		/**
		 * Several headers become one library: a shader map is the same in every header that has it, a shader takes
		 * the stored form with the smallest raw hash from a header that selects it, and its pipeline usage is the
		 * union over the headers. A header is not needed after it was added.
		 */
		class FHeaderMerge
		{
		public:
			bool Add(const FHeader& Header)
			{
				// The shaders of this header as indices into Shaders.
				TArray<uint32> HeaderToMerged;
				HeaderToMerged.Reserve(Header.Shaders.Num());
				for (int32 Index = 0; Index < Header.Shaders.Num(); ++Index)
				{
					const FShaderLibraryResourceDescriptor& Descriptor = Header.Shaders[Index];
					int32 Known = ShaderByHash.FindRef(Descriptor.ShaderHash, INDEX_NONE);
					if (Known == INDEX_NONE)
					{
						Known = Shaders.AddDefaulted();
						ShaderByHash.Add(Descriptor.ShaderHash, Known);
						Shaders[Known].Descriptor = Descriptor;
						Shaders[Known].LibraryChunkId = Header.LibraryChunkId;
					}
					FShader& Shader = Shaders[Known];
					if (Descriptor.RawHash < Shader.Descriptor.RawHash)
					{
						Shader.Descriptor = Descriptor;
						Shader.LibraryChunkId = Header.LibraryChunkId;
					}
					else if (Descriptor.RawHash == Shader.Descriptor.RawHash && (Descriptor.CompressedSize != Shader.Descriptor.CompressedSize
						|| Descriptor.UncompressedSize != Shader.Descriptor.UncompressedSize || Descriptor.Frequency != Shader.Descriptor.Frequency))
					{
						return false;
					}
					Shader.PipelineUsage |= Header.PipelineUsages[Index];
					HeaderToMerged.Add(Known);
				}
				for (const FMapRow& Row : Header.Maps)
				{
					if (const int32* Known = MapByHash.Find(Row.ResourceHash))
					{
						const FMapRow& Other = Maps[*Known];
						bool bSame = Other.ShaderCount == Row.ShaderCount;
						for (uint32 Slot = 0; bSame && Slot < Row.ShaderCount; ++Slot)
						{
							bSame = Membership[Other.FirstMembershipIndex + Slot] == HeaderToMerged[Header.Membership[Row.FirstMembershipIndex + Slot]];
						}
						if (!bSame)
						{
							return false;
						}
						continue;
					}
					FMapRow& Merged = Maps[MapByHash.Add(Row.ResourceHash, Maps.AddDefaulted())];
					Merged.ResourceHash = Row.ResourceHash;
					Merged.FirstMembershipIndex = Membership.Num();
					Merged.ShaderCount = Row.ShaderCount;
					for (uint32 Slot = 0; Slot < Row.ShaderCount; ++Slot)
					{
						Membership.Add(HeaderToMerged[Header.Membership[Row.FirstMembershipIndex + Slot]]);
					}
				}
				return true;
			}

			/** The merged library with its shader maps and shaders sorted by hash, as ReadHeader requires of a header. No Add after it. */
			void Finish(FHeader& Out, TArray<FIoChunkId>& OutShaderLibraryChunkIds)
			{
				TArray<int32> Order;
				Order.Reserve(Shaders.Num());
				for (int32 Index = 0; Index < Shaders.Num(); ++Index)
				{
					Order.Add(Index);
				}
				Order.Sort([this](int32 A, int32 B) { return Shaders[A].Descriptor.ShaderHash < Shaders[B].Descriptor.ShaderHash; });
				TArray<uint32> MergedToSorted;
				MergedToSorted.SetNumUninitialized(Shaders.Num());
				Out.Shaders.Reserve(Shaders.Num());
				Out.PipelineUsages.Reserve(Shaders.Num());
				OutShaderLibraryChunkIds.Reserve(Shaders.Num());
				for (int32 Sorted = 0; Sorted < Order.Num(); ++Sorted)
				{
					const FShader& Shader = Shaders[Order[Sorted]];
					MergedToSorted[Order[Sorted]] = Sorted;
					Out.Shaders.Add(Shader.Descriptor);
					Out.PipelineUsages.Add(Shader.PipelineUsage);
					OutShaderLibraryChunkIds.Add(Shader.LibraryChunkId);
				}
				Maps.Sort([](const FMapRow& A, const FMapRow& B) { return A.ResourceHash < B.ResourceHash; });
				Out.Maps.Reserve(Maps.Num());
				Out.Membership.Reserve(Membership.Num());
				for (const FMapRow& Map : Maps)
				{
					FMapRow& Row = Out.Maps.AddDefaulted_GetRef();
					Row.ResourceHash = Map.ResourceHash;
					Row.FirstMembershipIndex = Out.Membership.Num();
					Row.ShaderCount = Map.ShaderCount;
					for (uint32 Slot = 0; Slot < Map.ShaderCount; ++Slot)
					{
						Out.Membership.Add(MergedToSorted[Membership[Map.FirstMembershipIndex + Slot]]);
					}
				}
			}

		private:
			struct FShader
			{
				FShaderLibraryResourceDescriptor Descriptor;
				EShaderPipelineUsageFlags PipelineUsage = EShaderPipelineUsageFlags::None;
				FIoChunkId LibraryChunkId;
			};
			/** In the order they were first added. */
			TArray<FShader> Shaders;
			TMap<FShaderHash, int32> ShaderByHash;
			/** The shader maps in the order they were first added; their membership is indices into Shaders. */
			TArray<FMapRow> Maps;
			TMap<FShaderHash, int32> MapByHash;
			TArray<uint32> Membership;
		};

		/** HeaderBytes and AddressLibraryNames are parallel; with more than one header the library is all of them together. */
		bool Initialize(TConstArrayView<FMemoryView> HeaderBytes, TConstArrayView<FString> AddressLibraryNames)
		{
			check(HeaderBytes.Num() == AddressLibraryNames.Num());
			ResourceHeaderBytes = sizeof(FStoredResourceHeader);
			const FName FormatName(FDataDrivenShaderPlatformInfo::GetShaderFormat(Platform).ToString()
				+ TEXT("-") + FDataDrivenShaderPlatformInfo::GetName(Platform).ToString());
			FHeader Merged;
			TArray<FIoChunkId> ShaderLibraryChunkIds;
			const bool bOneHeader = HeaderBytes.Num() == 1;
			{
				FHeaderMerge Merge;
				for (int32 Index = 0; Index < HeaderBytes.Num(); ++Index)
				{
					FHeader Header;
					if (!ReadHeader(HeaderBytes[Index], AddressLibraryNames[Index], FormatName, Header))
					{
						UE_LOGF(LogShaderLibrary, Warning, "Invalid ZLH5 shader library header of '%ls'", *AddressLibraryNames[Index]);
						return false;
					}
					if (bOneHeader)
					{
						Merged = MoveTemp(Header);
					}
					else if (!Merge.Add(Header))
					{
						UE_LOGF(LogShaderLibrary, Warning, "Shader library '%ls' disagrees with the libraries before it on a shader map or a stored shader",
							*AddressLibraryNames[Index]);
						return false;
					}
				}
				if (!bOneHeader)
				{
					Merge.Finish(Merged, ShaderLibraryChunkIds);
				}
			}
			Maps = MoveTemp(Merged.Maps);
			Shaders = MoveTemp(Merged.Shaders);
			ShaderPipelineUsages = MoveTemp(Merged.PipelineUsages);
			Membership = MoveTemp(Merged.Membership);

			ShaderToResource.SetNum(Shaders.Num());
			TMap<FIoHash, int32> ResourceLookup;
			TArray<int32> ResourceFirstShader;
			ResourceLookup.Reserve(Shaders.Num());
			ResourceFirstShader.Reserve(Shaders.Num());
			for (int32 Index = 0; Index < Shaders.Num(); ++Index)
			{
				const FShaderLibraryResourceDescriptor& Shader = Shaders[Index];
				if (const int32* Existing = ResourceLookup.Find(Shader.RawHash))
				{
					ShaderToResource[Index] = *Existing;
					const FShaderLibraryResourceDescriptor& Prior = Shaders[ResourceFirstShader[*Existing]];
					if (Prior.CompressedSize != Shader.CompressedSize
						|| Prior.UncompressedSize != Shader.UncompressedSize
						|| Prior.Frequency != Shader.Frequency)
					{
						return false;
					}
				}
				else
				{
					const int32 ResourceIndex = Resources.Num();
					FResourceRecord& Resource = Resources.AddDefaulted_GetRef();
					Resource.RawHash = Shader.RawHash;
					// A stored form is addressed through the library whose header selects it.
					Resource.ChunkId = GetRawResourceChunkId(bOneHeader ? Merged.LibraryChunkId : ShaderLibraryChunkIds[Index], Shader.RawHash);
					Resource.StoredSize = ResourceHeaderBytes + Shader.CompressedSize;
					ResourceFirstShader.Add(Index);
					ResourceLookup.Add(Shader.RawHash, ResourceIndex);
					ShaderToResource[Index] = ResourceIndex;
				}
			}
			MapHashTable.Clear(FMath::Min<uint32>(0x10000, 1u << FMath::CeilLogTwo(Maps.Num())), Maps.Num());
			for (int32 Index = 0; Index < Maps.Num(); ++Index)
			{
				MapHashTable.Add(GetTypeHash(Maps[Index].ResourceHash), Index);
			}
			ShaderHashTable.Clear(FMath::Min<uint32>(0x10000, 1u << FMath::CeilLogTwo(Shaders.Num())), Shaders.Num());
			for (int32 Index = 0; Index < Shaders.Num(); ++Index)
			{
				ShaderHashTable.Add(GetTypeHash(Shaders[Index].ShaderHash), Index);
			}
			INC_DWORD_STAT_BY(STAT_Shaders_ShaderResourceMemory, GetSizeBytes());
			bStatsCounted = true;
			return true;
		}

		virtual bool IsNativeLibrary() const override { return false; }
		virtual int32 GetNumShaderMaps() const override { return Maps.Num(); }
		virtual int32 GetNumShaders() const override { return Shaders.Num(); }
		virtual int32 GetNumShadersForShaderMap(int32 MapIndex) const override { return Maps[MapIndex].ShaderCount; }
		virtual int32 GetShaderIndex(int32 MapIndex, int32 Slot) const override
		{
			return Membership[Maps[MapIndex].FirstMembershipIndex + Slot];
		}
		virtual void GetAllShaderIndices(int32 MapIndex, TArray<int32>& OutIndices) const override
		{
			const FMapRow& Map = Maps[MapIndex];
			for (uint32 Slot = 0; Slot < Map.ShaderCount; ++Slot)
			{
				OutIndices.AddUnique(Membership[Map.FirstMembershipIndex + Slot]);
			}
		}
		virtual uint32 GetSizeBytes() const override
		{
			return sizeof(*this) + Maps.GetAllocatedSize() + Shaders.GetAllocatedSize()
				+ ShaderPipelineUsages.GetAllocatedSize()
				+ Membership.GetAllocatedSize() + ShaderToResource.GetAllocatedSize()
				+ Resources.GetAllocatedSize()
				+ MapHashTable.GetAllocatedSize() + ShaderHashTable.GetAllocatedSize();
		}
		virtual FShaderHash GetShaderHash(int32 MapIndex, int32 Slot) override { return Shaders[GetShaderIndex(MapIndex, Slot)].ShaderHash; }
		virtual FShaderHash GetShaderMapHash(int32 MapIndex) const override { return Maps[MapIndex].ResourceHash; }
		virtual int32 FindShaderMapIndex(const FShaderHash& Hash) override
		{
			const uint32 Key = GetTypeHash(Hash);
			for (uint32 Index = MapHashTable.First(Key); MapHashTable.IsValid(Index); Index = MapHashTable.Next(Index))
			{
				if (Maps[Index].ResourceHash == Hash) { return Index; }
			}
			return INDEX_NONE;
		}
		virtual int32 FindShaderIndex(const FShaderHash& Hash) override
		{
			const uint32 Key = GetTypeHash(Hash);
			for (uint32 Index = ShaderHashTable.First(Key); ShaderHashTable.IsValid(Index); Index = ShaderHashTable.Next(Index))
			{
				if (Shaders[Index].ShaderHash == Hash) { return Index; }
			}
			return INDEX_NONE;
		}
		virtual uint32 GetShaderSizeBytes(int32 ShaderIndex) const override { return Shaders[ShaderIndex].UncompressedSize; }
		virtual int32 GetGroupIndexForShader(int32 ShaderIndex) const override { return ShaderToResource[ShaderIndex]; }

		virtual bool ResolveShaderMap(int32 MapIndex, FCoreDelegates::FIoChunkIdResolvedFunc Callback) const override
		{
			const FMapRow& Map = Maps[MapIndex];
			for (uint32 Slot = 0; Slot < Map.ShaderCount; ++Slot)
			{
				const int32 ShaderIndex = Membership[Map.FirstMembershipIndex + Slot];
				if (ShouldSkipShader(ShaderIndex))
				{
					continue;
				}
				Callback(Resources[ShaderToResource[ShaderIndex]].ChunkId);
			}
			return true;
		}
		virtual bool IsShaderMapResolved(int32 MapIndex, bool bLogUnresolved = true) const override
		{
			const FMapRow& Map = Maps[MapIndex];
			for (uint32 Slot = 0; Slot < Map.ShaderCount; ++Slot)
			{
				const int32 ShaderIndex = Membership[Map.FirstMembershipIndex + Slot];
				if (ShouldSkipShader(ShaderIndex))
				{
					continue;
				}
				const FIoChunkId& ChunkId = Resources[ShaderToResource[ShaderIndex]].ChunkId;
				if (!Dispatcher.GetSizeForChunk(ChunkId).IsOk())
				{
					UE_CLOGF(bLogUnresolved, LogShaderLibrary, Warning, "Shadermap '%ls' (%d) not resolved in library %ls because IoChunk '%ls' is not available",
						*LexToString(Map.ResourceHash), MapIndex, *GetName(), *LexToString(ChunkId));
					return false;
				}
			}
			return true;
		}

		virtual bool IsPreloading(int32 ShaderIndex, FGraphEventArray& OutEvents) override;
		virtual bool PreloadShader(int32 ShaderIndex, FGraphEventArray& OutEvents) override;
		virtual bool PreloadShaderMap(int32 MapIndex, FGraphEventArray& OutEvents) override;
		virtual bool PreloadShaderMap(int32 MapIndex, FCoreDelegates::FAttachShaderReadRequestFunc Callback) override;
		virtual void RaiseShaderMapPreloadPriority(int32 MapIndex, int32 Priority) override;
		virtual void ReleasePreloadedShader(int32 ShaderIndex) override;
		virtual void AddRefPreloadedShaderGroup(int32 ResourceIndex) override;
		virtual void ReleasePreloadedShaderGroup(int32 ResourceIndex) override;
		virtual TRefCountPtr<FRHIShader> CreateShader(int32 ShaderIndex, bool bRequired) override;
		virtual void OnCloseShaderCode() override;
		virtual void Teardown() override;

	private:
		bool PreloadResource(int32 ResourceIndex, FGraphEventArray& OutEvents,
			FCoreDelegates::FAttachShaderReadRequestFunc* Callback = nullptr, TOptional<FIoBatch>* MapBatch = nullptr);
		bool PreloadMap(int32 MapIndex, FGraphEventArray& OutEvents,
			FCoreDelegates::FAttachShaderReadRequestFunc* Callback);
		void ReleaseResource(int32 ResourceIndex);
		bool MarkSkippedResource(int32 ResourceIndex);
		bool ShouldSkipShader(int32 ShaderIndex) const;

		FIoDispatcher& Dispatcher;
		uint32 ResourceHeaderBytes = 0;
		TArray<FMapRow> Maps;
		TArray<FShaderLibraryResourceDescriptor> Shaders;
		TArray<EShaderPipelineUsageFlags> ShaderPipelineUsages;
		TArray<uint32> Membership;
		TArray<int32> ShaderToResource;
		TArray<FResourceRecord> Resources;
		FHashTable MapHashTable;
		FHashTable ShaderHashTable;
		FCriticalSection ResourceLock;
		bool bClosed = false;
		bool bStatsCounted = false;
	};
}
namespace
{
	bool FZenShaderCodeArchive::ShouldSkipShader(int32 ShaderIndex) const
	{
#if RHI_RAYTRACING
		static IConsoleVariable* CreateOnLoad = IConsoleManager::Get().FindConsoleVariable(TEXT("r.CreateShadersOnLoad"));
		return !IsRayTracingAllowed() && !(CreateOnLoad && CreateOnLoad->GetInt() != 0)
			&& IsRayTracingShaderFrequency(static_cast<EShaderFrequency>(Shaders[ShaderIndex].Frequency));
#else
		return false;
#endif
	}

	bool FZenShaderCodeArchive::PreloadResource(int32 ResourceIndex, FGraphEventArray& OutEvents,
		FCoreDelegates::FAttachShaderReadRequestFunc* Callback, TOptional<FIoBatch>* MapBatch)
	{
		LLM_SCOPE(ELLMTag::Shaders);
		FScopeLock Lock(&ResourceLock);
		if (bClosed)
		{
			return false;
		}
		FResourceRecord& Resource = Resources[ResourceIndex];
		checkf(!Resource.bNeverToBePreloaded, TEXT("Attempted to read a shader resource skipped by runtime ray-tracing policy"));
		TSharedPtr<FResourceRead> Read = Resource.Read;
		if (!Read)
		{
			Read = MakeShared<FResourceRead>();
		}

		const bool bFailed = Read->bIssued && Read->Completion.IsValid() && Read->Completion->IsComplete()
			&& Read->Body->Request.GetResult() == nullptr
#if USE_MMAPPED_SHADERARCHIVE
			&& !Read->Body->MappedRegionStatus.IsOk()
#endif
			;
		if (bFailed)
		{
			// Keep any concurrent creator's snapshot immutable while retrying a failed read.
			Read = MakeShared<FResourceRead>();
		}
		if (!Read->bIssued)
		{
			FIoChunkPinsHandle Pins;
			if (!Read->Pins.IsValid()
				&& !FCoreInternalDelegates::TryAcquireIoChunkPins(MakeArrayView(&Resource.ChunkId, 1), Pins))
			{
				return false;
			}
			if (Pins.IsValid())
			{
				Read->Pins = MoveTemp(Pins);
			}
			Read->Body->StatBytes = Resource.StoredSize + sizeof(FResourceBody);
			INC_DWORD_STAT_BY(STAT_Shaders_ShaderPreloadMemory, Read->Body->StatBytes);
			Read->Completion = FGraphEvent::CreateGraphEvent();
			Read->bIssued = true;
			if (Callback)
			{
				// Borrowed callback must run while the package's IoBatch is on this stack.
				FCoreDelegates::FShaderReadRequestResult Result = (*Callback)(Resource.ChunkId, Read->Completion);
#if USE_MMAPPED_SHADERARCHIVE
				Read->Body->Request = Result.Key;
				Read->Body->MappedRegionStatus = Result.Value;
#else
				Read->Body->Request = Result;
#endif
			}
			else
			{
#if USE_MMAPPED_SHADERARCHIVE
				Read->Body->MappedRegionStatus = Dispatcher.OpenMapped(Resource.ChunkId, FIoReadOptions());
				if (Read->Body->MappedRegionStatus.IsOk())
				{
					Read->Completion->DispatchSubsequents();
					Read->Completion.SafeRelease();
				}
				else
#endif
				{
					if (MapBatch)
					{
						if (!MapBatch->IsSet()) { MapBatch->Emplace(Dispatcher.NewBatch()); }
						Read->Body->Request = MapBatch->GetValue().ReadWithCallback(Resource.ChunkId,
							FIoReadOptions(), GetShaderCodeArchivePriority(),
							[Completion = Read->Completion](TIoStatusOr<FIoBuffer>) { Completion->DispatchSubsequents(); });
					}
					else
					{
						FIoBatch Batch = Dispatcher.NewBatch();
						Read->Body->Request = Batch.Read(Resource.ChunkId, FIoReadOptions(), GetShaderCodeArchivePriority());
						Batch.IssueAndDispatchSubsequents(Read->Completion);
					}
				}
			}
		}

		// Publish a replacement only after pin acquisition succeeds; a refused retry
		// must leave the previous read and its outstanding claims intact.
		Resource.Read = MoveTemp(Read);
		const TSharedPtr<FResourceRead>& ActiveRead = Resource.Read;
		++Resource.References;
		if (!Callback && ActiveRead->Completion.IsValid() && !ActiveRead->Completion->IsComplete())
		{
			OutEvents.Add(ActiveRead->Completion);
		}
		return true;
	}

	void FZenShaderCodeArchive::ReleaseResource(int32 ResourceIndex)
	{
		FScopeLock Lock(&ResourceLock);
		FResourceRecord& Resource = Resources[ResourceIndex];
		check(Resource.References > 0);
		if (--Resource.References == 0)
		{
			Resource.bNeverToBePreloaded = false;
			Resource.Read.Reset();
		}
	}

	bool FZenShaderCodeArchive::MarkSkippedResource(int32 ResourceIndex)
	{
		FScopeLock Lock(&ResourceLock);
		if (bClosed) { return false; }
		FResourceRecord& Resource = Resources[ResourceIndex];
		if (Resource.References++ == 0)
		{
			Resource.bNeverToBePreloaded = true;
		}
		return true;
	}
	bool FZenShaderCodeArchive::IsPreloading(int32 ShaderIndex, FGraphEventArray& OutEvents)
	{
		FScopeLock Lock(&ResourceLock);
		const TSharedPtr<FResourceRead>& Read = Resources[ShaderToResource[ShaderIndex]].Read;
		if (Read && Read->Completion.IsValid() && !Read->Completion->IsComplete())
		{
			OutEvents.Add(Read->Completion);
			return true;
		}
		return false;
	}

	bool FZenShaderCodeArchive::PreloadShader(int32 ShaderIndex, FGraphEventArray& OutEvents)
	{
		LLM_SCOPE(ELLMTag::Shaders);
		if (ShouldSkipShader(ShaderIndex))
		{
			return MarkSkippedResource(ShaderToResource[ShaderIndex]);
		}
		return PreloadResource(ShaderToResource[ShaderIndex], OutEvents);
	}

	bool FZenShaderCodeArchive::PreloadMap(int32 MapIndex, FGraphEventArray& OutEvents,
		FCoreDelegates::FAttachShaderReadRequestFunc* Callback)
	{
		LLM_SCOPE(ELLMTag::Shaders);
		TRACE_IOSTORE_METADATA_SCOPE_TAG(*LibraryName);
		const FMapRow& Map = Maps[MapIndex];
		TOptional<FIoBatch> MapBatch;
		uint32 AcquiredSlots = 0;
		for (; AcquiredSlots < Map.ShaderCount; ++AcquiredSlots)
		{
			const int32 ShaderIndex = Membership[Map.FirstMembershipIndex + AcquiredSlots];
			if (ShouldSkipShader(ShaderIndex))
			{
				if (!MarkSkippedResource(ShaderToResource[ShaderIndex])) { break; }
			}
			else if (!PreloadResource(ShaderToResource[ShaderIndex], OutEvents, Callback, Callback ? nullptr : &MapBatch))
			{
				break;
			}
		}
		// Complete queued requests even on partial failure: other callers may already be waiting on them.
		if (MapBatch.IsSet()) { MapBatch->Issue(); }
		if (AcquiredSlots != Map.ShaderCount)
		{
			for (uint32 Slot = 0; Slot < AcquiredSlots; ++Slot)
			{
				const int32 ShaderIndex = Membership[Map.FirstMembershipIndex + Slot];
				ReleaseResource(ShaderToResource[ShaderIndex]);
			}
			return false;
		}
		return true;
	}

	bool FZenShaderCodeArchive::PreloadShaderMap(int32 MapIndex, FGraphEventArray& OutEvents)
	{
		return PreloadMap(MapIndex, OutEvents, nullptr);
	}

	bool FZenShaderCodeArchive::PreloadShaderMap(int32 MapIndex, FCoreDelegates::FAttachShaderReadRequestFunc Callback)
	{
		FGraphEventArray Unused;
		return PreloadMap(MapIndex, Unused, &Callback);
	}

	void FZenShaderCodeArchive::ReleasePreloadedShader(int32 ShaderIndex)
	{
		ReleaseResource(ShaderToResource[ShaderIndex]);
	}

	void FZenShaderCodeArchive::RaiseShaderMapPreloadPriority(int32 MapIndex, int32 Priority)
	{
		FScopeLock Lock(&ResourceLock);
		const FMapRow& Map = Maps[MapIndex];
		for (uint32 Slot = 0; Slot < Map.ShaderCount; ++Slot)
		{
			const TSharedPtr<FResourceRead>& Read = Resources[ShaderToResource[Membership[Map.FirstMembershipIndex + Slot]]].Read;
			if (Read && Read->Completion.IsValid() && !Read->Completion->IsComplete()
				&& Read->Body->Request.GetPriority() < Priority)
			{
				Read->Body->Request.UpdatePriority(Priority);
			}
		}
	}

	void FZenShaderCodeArchive::AddRefPreloadedShaderGroup(int32 ResourceIndex)
	{
		FScopeLock Lock(&ResourceLock);
		check(Resources.IsValidIndex(ResourceIndex));
		++Resources[ResourceIndex].References;
	}

	void FZenShaderCodeArchive::ReleasePreloadedShaderGroup(int32 ResourceIndex)
	{
		ReleaseResource(ResourceIndex);
	}

	void FZenShaderCodeArchive::OnCloseShaderCode()
	{
		FScopeLock Lock(&ResourceLock);
		bClosed = true;
		for (FResourceRecord& Resource : Resources)
		{
			if (Resource.Read && !Resource.Read->Pins.IsValid())
			{
				Resource.Read.Reset();
			}
		}
	}

	void FZenShaderCodeArchive::Teardown()
	{
		FScopeLock Lock(&ResourceLock);
		bClosed = true;
		for (FResourceRecord& Resource : Resources)
		{
			checkf(Resource.References == 0, TEXT("Zen shader resource preload claims remain during teardown"));
			Resource.Read.Reset();
		}
	}
}

static FRHIShaderLibrary* CreateZenShaderCodeArchiveFromHeaders(
	EShaderPlatform Platform, const FString& LibraryName, TConstArrayView<FString> AddressLibraryNames,
	FIoDispatcher& Dispatcher, TConstArrayView<FMemoryView> HeaderBytes)
{
	LLM_SCOPE(ELLMTag::Shaders);
	TRACE_CPUPROFILER_EVENT_SCOPE(CreateZenShaderCodeArchiveFromHeader);
	FZenShaderCodeArchive* Library = new FZenShaderCodeArchive(Platform, LibraryName, Dispatcher);
	if (!Library->Initialize(HeaderBytes, AddressLibraryNames))
	{
		TRefCountPtr<FZenShaderCodeArchive> FailedLibrary(Library);
		UE_LOGF(LogShaderLibrary, Warning, "Invalid ZLH5 shader library header for '%ls'", *LibraryName);
		return nullptr;
	}
	UE_LOGF(LogShaderLibrary, Display, "Using Zen shader code library '%ls' with %d maps and %d selected shaders.",
		*LibraryName, Library->GetNumShaderMaps(), Library->GetNumShaders());
	return Library;
}

FRHIShaderLibrary* CreateZenShaderCodeArchiveFromHeader(
	EShaderPlatform Platform, const FString& LibraryName, const FString& AddressLibraryName,
	FIoDispatcher& Dispatcher, FMemoryView HeaderBytes)
{
	return CreateZenShaderCodeArchiveFromHeaders(Platform, LibraryName, MakeArrayView(&AddressLibraryName, 1), Dispatcher, MakeArrayView(&HeaderBytes, 1));
}

FRHIShaderLibrary* CreateZenShaderCodeArchiveFromIndex(
	EShaderPlatform Platform, const FString& LibraryName, FIoDispatcher& Dispatcher, FMemoryView IndexBytes)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(CreateZenShaderCodeArchiveFromIndex);
	FWireReader Reader(IndexBytes);
	uint32 Tag = 0;
	uint32 Count = 0;
	if (!Reader.ReadU32(Tag) || Tag != LibraryIndexTag || !Reader.ReadU32(Count) || Count == 0 || Count > Reader.GetRemaining() / sizeof(uint32))
	{
		UE_LOGF(LogShaderLibrary, Warning, "Invalid shader library index for '%ls'", *LibraryName);
		return nullptr;
	}
	const FName FormatName(FDataDrivenShaderPlatformInfo::GetShaderFormat(Platform).ToString()
		+ TEXT("-") + FDataDrivenShaderPlatformInfo::GetName(Platform).ToString());
	TArray<FString> Names;
	Names.SetNum(Count);
	for (FString& Name : Names)
	{
		if (!Reader.ReadIdentity(Name) || Name.IsEmpty())
		{
			UE_LOGF(LogShaderLibrary, Warning, "Invalid shader library index for '%ls'", *LibraryName);
			return nullptr;
		}
	}
	if (Reader.GetRemaining() != 0)
	{
		UE_LOGF(LogShaderLibrary, Warning, "Invalid shader library index for '%ls'", *LibraryName);
		return nullptr;
	}
	TArray<FIoRequest> Requests;
	Requests.Reserve(Count);
	{
		FIoBatch Batch = Dispatcher.NewBatch();
		for (const FString& Name : Names)
		{
			Requests.Add(Batch.Read(ShaderCodeArchive::GetShaderCodeArchiveChunkId(Name, FormatName), FIoReadOptions(), IoDispatcherPriority_Max));
		}
		FEvent* Event = FPlatformProcess::GetSynchEventFromPool();
		Batch.IssueAndTriggerEvent(Event);
		Event->Wait();
		FPlatformProcess::ReturnSynchEventToPool(Event);
	}
	// A listed library that does not exist is left out: its cook stopped before publishing it. Any other failure fails the open.
	// Not every backend fails the read of a chunk that does not exist with NotFound, so any other failed read asks the
	// dispatcher whether the chunk exists.
	TArray<FString> PresentNames;
	TArray<FMemoryView> Headers;
	for (int32 Index = 0; Index < Requests.Num(); ++Index)
	{
		if (const FIoBuffer* Header = Requests[Index].GetResult())
		{
			PresentNames.Add(Names[Index]);
			Headers.Add(FMemoryView(Header->Data(), Header->DataSize()));
		}
		else if (Requests[Index].Status().GetErrorCode() != EIoErrorCode::NotFound
			&& Dispatcher.DoesChunkExist(ShaderCodeArchive::GetShaderCodeArchiveChunkId(Names[Index], FormatName)))
		{
			UE_LOGF(LogShaderLibrary, Warning, "Cannot read the shader library header of '%ls': %ls", *Names[Index], *Requests[Index].Status().ToString());
			return nullptr;
		}
	}
	if (Headers.IsEmpty())
	{
		UE_LOGF(LogShaderLibrary, Warning, "None of the %d package libraries of '%ls' exists", Names.Num(), *LibraryName);
		return nullptr;
	}
	if (Headers.Num() != Names.Num())
	{
		UE_LOGF(LogShaderLibrary, Display, "%d of the %d package libraries of '%ls' do not exist and are left out",
			Names.Num() - Headers.Num(), Names.Num(), *LibraryName);
	}
	return CreateZenShaderCodeArchiveFromHeaders(Platform, LibraryName, PresentNames, Dispatcher, Headers);
}
namespace
{
	static TRefCountPtr<FRHIShader> CreateRHIShader(EShaderFrequency Frequency, const FRHICreateShaderDesc& Desc)
	{
		TRefCountPtr<FRHIShader> Shader;
		switch (Frequency)
		{
		case SF_Vertex: Shader = RHICreateVertexShader(Desc); break;
		case SF_Mesh: Shader = RHICreateMeshShader(Desc); break;
		case SF_Amplification: Shader = RHICreateAmplificationShader(Desc); break;
		case SF_Pixel: Shader = RHICreatePixelShader(Desc); break;
		case SF_Geometry: Shader = RHICreateGeometryShader(Desc); break;
		case SF_Compute: Shader = RHICreateComputeShader(Desc); break;
		case SF_RayGen: case SF_RayMiss: case SF_RayHitGroup: case SF_RayCallable:
#if RHI_RAYTRACING
			if (GRHISupportsRayTracing && GRHISupportsRayTracingShaders)
			{
				Shader = RHICreateRayTracingShader(Desc, Frequency);
			}
#endif
			break;
		default: checkNoEntry(); break;
		}
		return Shader;
	}

	TRefCountPtr<FRHIShader> FZenShaderCodeArchive::CreateShader(int32 ShaderIndex, bool bRequired)
	{
		LLM_SCOPE(ELLMTag::Shaders);
		TRACE_CPUPROFILER_EVENT_SCOPE(FZenShaderCodeArchive::CreateShader);
		const FShaderLibraryResourceDescriptor& Descriptor = Shaders[ShaderIndex];
		const int32 ResourceIndex = ShaderToResource[ShaderIndex];
		FGraphEventArray Events;
		if (!PreloadResource(ResourceIndex, Events))
		{
			if (bRequired)
			{
				UE_LOGF(LogShaderLibrary, Fatal, "Cannot preload required Zen shader %ls from library '%ls'",
					*LexToString(Descriptor.ShaderHash), *GetName());
			}
			return nullptr;
		}

		TSharedPtr<FResourceRead> Read;
		{
			FScopeLock Lock(&ResourceLock);
			Read = Resources[ResourceIndex].Read;
			// Serialize all raises, including required creation, so another caller cannot lower priority.
			if (Read && Read->Completion.IsValid() && !Read->Completion->IsComplete()
				&& !Read->Body->Request.Status().IsCompleted())
			{
				Read->Body->Request.UpdatePriority(IoDispatcherPriority_Max);
			}
		}
		if (!Read)
		{
			ReleaseResource(ResourceIndex);
			if (bRequired)
			{
				UE_LOGF(LogShaderLibrary, Fatal, "Required Zen shader %ls lost its read state in library '%ls'",
					*LexToString(Descriptor.ShaderHash), *GetName());
			}
			return nullptr;
		}
		TSharedPtr<FResourceBody> Body = Read->Body;
		if (Read->Completion.IsValid() && !Read->Completion->IsComplete())
		{
			if (!bRequired)
			{
				ReleaseResource(ResourceIndex);
				return nullptr;
			}
			FTaskGraphInterface::Get().WaitUntilTaskCompletes(Read->Completion);
		}

		const uint8* Bytes = nullptr;
		uint64 ByteCount = 0;
#if USE_MMAPPED_SHADERARCHIVE
		if (Body->MappedRegionStatus.IsOk())
		{
			IMappedFileRegion* Mapped = Body->MappedRegionStatus.ValueOrDie().MappedFileRegion;
			Bytes = static_cast<const uint8*>(Mapped->GetMappedPtr());
			ByteCount = Mapped->GetMappedSize();
		}
		else
#endif
		if (const FIoBuffer* Buffer = Body->Request.GetResult())
		{
			Bytes = Buffer->Data();
			ByteCount = Buffer->DataSize();
		}

		bool bValid = Bytes && ByteCount == static_cast<uint64>(ResourceHeaderBytes) + Descriptor.CompressedSize;
		FStoredResourceHeader Header{};
		if (bValid)
		{
			FMemory::Memcpy(&Header, Bytes, sizeof(Header));
			bValid = Header.UncompressedSize == static_cast<int32>(Descriptor.UncompressedSize)
				&& Header.ShaderCodeSize >= 0
				&& Header.ShaderCodeSize <= Header.UncompressedSize
				&& Header.Frequency == static_cast<EShaderFrequency>(Descriptor.Frequency)
				&& !EnumHasAnyFlags(Header.PipelineUsage, ~EShaderPipelineUsageFlags::All) && Header.Pad1 == 0;
		}
		if (!bValid)
		{
			ReleaseResource(ResourceIndex);
			if (bRequired)
			{
				UE_LOGF(LogShaderLibrary, Fatal, "Unavailable or invalid Zen shader resource %ls in library '%ls'",
					*LexToString(Resources[ResourceIndex].RawHash), *GetName());
			}
			UE_LOGF(LogShaderLibrary, Warning, "Unavailable or invalid optional Zen shader resource %ls in library '%ls'",
				*LexToString(Resources[ResourceIndex].RawHash), *GetName());
			return nullptr;
		}

		const uint8* StoredCode = Bytes + ResourceHeaderBytes;
		TRefCountPtr<FRHIShader> Shader;
		const EShaderFrequency Frequency = static_cast<EShaderFrequency>(Descriptor.Frequency);
		if (Descriptor.CompressedSize != Descriptor.UncompressedSize)
		{
			TArray<uint8> Code;
			Code.SetNumUninitialized(Descriptor.UncompressedSize);
			ShaderCodeArchive::DecompressShaderWithOodle(Code.GetData(), Code.Num(), StoredCode, Descriptor.CompressedSize);
			FRHICreateShaderDesc Desc(MakeArrayView(Code.GetData(), Code.Num()), this, ShaderPipelineUsages[ShaderIndex]);
			Shader = CreateRHIShader(Frequency, Desc);
		}
		else
		{
			FRHICreateShaderDesc Desc(
				MakeArrayView(StoredCode, Descriptor.UncompressedSize),
				[Body](void*) { (void)Body; },
				this, ShaderPipelineUsages[ShaderIndex]);
			Shader = CreateRHIShader(Frequency, Desc);
		}
		ReleaseResource(ResourceIndex);
		if (Shader)
		{
			Shader->SetHash(Descriptor.ShaderHash);
			INC_DWORD_STAT(STAT_Shaders_NumShadersCreated);
		}
		return Shader;
	}
}
bool IsSelectedDirectZenShaderLibraryInput()
{
	if (IsRunningCookCommandlet() || !FPlatformProperties::RequiresCookedData()
		|| !FIoDispatcher::IsInitialized() || !UE::ShaderLibrary::Private::IsRunningWithZenStore())
	{
		return false;
	}
	static const bool bSelected = []()
	{
		// The selected streaming cook publishes Global as a header chunk only for
		// chunk-backed shaders. Ordinary streamed archives remain file inputs.
		const FName FormatAndPlatform(FDataDrivenShaderPlatformInfo::GetShaderFormat(GMaxRHIShaderPlatform).ToString()
			+ TEXT("-") + FDataDrivenShaderPlatformInfo::GetName(GMaxRHIShaderPlatform).ToString());
		return FIoDispatcher::Get().DoesChunkExist(
			ShaderCodeArchive::GetShaderCodeArchiveChunkId(TEXT("Global"), FormatAndPlatform));
	}();
	return bSelected;
}
