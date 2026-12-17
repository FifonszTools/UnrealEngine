// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderResourceHandle.h"

#include "Containers/StringConv.h"
#include "Hash/xxhash.h"
#include "Misc/AssertionMacros.h"
#include "RenderResourceHandlePrivate.h"
#include "UObject/Object.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

namespace UE::RenderResource::Private
{
	// PackageId                 Index      Type
	// [00 01 02 03 04 05 06 07] [08 09 10] [11]
	FIoChunkId MakeRenderResourceChunkId(FPackageId PackageId, uint32 SubId)
	{
		checkf(SubId <= MaxSubId, TEXT("Render resource sub-id %u exceeds 23 bits."), SubId);
		const uint32 Index = NameIndexFlag | SubId;
		const uint64 PackageIdValue = PackageId.Value();
		uint8 Bytes[sizeof(FIoChunkId)];
		FMemory::Memcpy(Bytes, &PackageIdValue, sizeof(PackageIdValue));
		Bytes[8] = uint8(Index >> 16);
		Bytes[9] = uint8(Index >> 8);
		Bytes[10] = uint8(Index);
		Bytes[11] = uint8(EIoChunkType::DerivedData);
		FIoChunkId ChunkId;
		ChunkId.Set(Bytes, sizeof(Bytes));
		return ChunkId;
	}

	static FPackageId GetTransientPackageId()
	{
		static const FPackageId TransientPackageId = FPackageId::FromName(FName(TEXT("/Engine/Transient")));
		return TransientPackageId;
	}

	FPackageId GetPackageId(const FRenderResourceHandle& Handle)
	{
		const FIoChunkId& ChunkId = GetChunkId(Handle);
		if (ChunkId.GetChunkType() != EIoChunkType::DerivedData)
		{
			return FPackageId();
		}
		return GetIoChunkPackageId(ChunkId);
	}
}

FString LexToString(const FRenderResourceHandle& Handle)
{
	return LexToString(UE::RenderResource::Private::GetChunkId(Handle));
}

namespace UE::RenderResource
{
	FRenderResourceHandle MakeHandle(FPackageId PackageId, FStringView ObjectPathInPackage, uint8 Slot)
	{
		checkf(PackageId.IsValid(), TEXT("Render resource handles need a valid package id."));

		// Object paths compare case-insensitively, and TCHAR width differs per platform, so hash lowercase UTF-8.
		const FString LowerPath = FString(ObjectPathInPackage).ToLower();
		const auto Utf8Path = StringCast<UTF8CHAR>(*LowerPath, LowerPath.Len());

		TArray<uint8, TInlineAllocator<256>> Bytes;
		Bytes.Append(reinterpret_cast<const uint8*>(Utf8Path.Get()), Utf8Path.Length());
		Bytes.Add(Slot);

		// A 23-bit hash, so two resources of one package can get the same name: a chance of about N * (N - 1) / 2^24 for a package with N resources.
		// The first keeps the name in the editor; the second gets no handle, with an error, until one of the two objects is renamed. The cook does not use the name.
		const uint64 PathHash = FXxHash64::HashBuffer(Bytes.GetData(), Bytes.Num()).Hash;
		const uint32 SubId = uint32(PathHash & Private::MaxSubId);

		FRenderResourceHandle Handle;
		Private::GetChunkId(Handle) = Private::MakeRenderResourceChunkId(PackageId, SubId);
		return Handle;
	}

	FRenderResourceHandle MakeHandleForObject(const UObject& Object, uint8 Slot, FString* OutSourcePath)
	{
		const UPackage* Package = Object.GetPackage();
		if (OutSourcePath)
		{
			*OutSourcePath = Object.GetPathName();
		}
		if (Package == nullptr || Package == GetTransientPackage())
		{
			return AllocateTransientHandle();
		}
		return MakeHandle(FPackageId::FromName(Package->GetFName()), Object.GetPathName(Package), Slot);
	}

	FRenderResourceHandle AllocateTransientHandle()
	{
		static std::atomic<uint32> NextTransientSubId { 1 };
		uint32 SubId = NextTransientSubId.load(std::memory_order_relaxed);
		do
		{
			if (!ensureMsgf(SubId <= Private::MaxSubId, TEXT("Ran out of transient render resource handles; objects in the transient package get no render resource for the rest of the session.")))
			{
				return FRenderResourceHandle();
			}
		}
		while (!NextTransientSubId.compare_exchange_weak(SubId, SubId + 1, std::memory_order_relaxed));

		FRenderResourceHandle Handle;
		Private::GetChunkId(Handle) = Private::MakeRenderResourceChunkId(Private::GetTransientPackageId(), SubId);
		return Handle;
	}

	bool IsTransientHandle(const FRenderResourceHandle& Handle)
	{
		return Handle.IsValid() && Private::GetPackageId(Handle) == Private::GetTransientPackageId();
	}
}
