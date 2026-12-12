// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DNA3CookCache.h"

#include "DNA3Module.h"

#if WITH_EDITOR
#include "Containers/SharedString.h"
#include "DerivedDataCache.h"
#include "DerivedDataCacheInterface.h"
#include "DerivedDataCacheKey.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataValue.h"
#include "Hash/Blake3.h"
#include "Memory/SharedBuffer.h"

UE::DNA3Module::Private::FCookCacheResult UE::DNA3Module::Private::TakeOrBuildCooked(const FString& Owner, const TCHAR* What, const FString& CacheKey,
	TFunctionRef<FString(TArray<uint8>&&)> Gate, TFunctionRef<TArray<uint8>()> Build)
{
	using namespace UE::DerivedData;

	check(IsInGameThread());
	const FCacheKey Key = ConvertLegacyCacheKey(CacheKey);
	TArray<uint8> Cached;
	bool bCached = false;
	{
		FRequestOwner Blocking(EPriority::Blocking);
		GetCache().GetValue({FCacheGetValueRequest{UE::FSharedString(Owner), Key}}, Blocking, [&Cached, &bCached](FCacheGetValueResponse&& Response)
		{
			if (Response.Status == EStatus::Ok)
			{
				const FSharedBuffer Value = Response.Value.GetData().Decompress();
				Cached.Append(static_cast<const uint8*>(Value.GetData()), static_cast<int32>(Value.GetSize()));
				bCached = true;
			}
		});
		Blocking.Wait();
	}
	if (bCached)
	{
		const FString Refusal = Gate(MoveTemp(Cached));
		if (Refusal.IsEmpty())
		{
			return FCookCacheResult{ECookCacheOutcome::Cached, FString()};
		}
		UE_LOGF(LogDNA3, Log, "%ls: the %ls the derived data cache holds is refused: %ls: it is cooked again", *Owner, What, *Refusal);
	}
	TArray<uint8> Built = Build();
	if (Built.IsEmpty())
	{
		return FCookCacheResult{ECookCacheOutcome::NotBuilt, FString()};
	}
	// Made ahead of Gate, which takes the bytes: wasted only on a built value Gate refuses.
	FValue Value = FValue::Compress(FSharedBuffer::MakeView(Built.GetData(), static_cast<uint64>(Built.Num())));
	FString Refusal = Gate(MoveTemp(Built));
	if (!Refusal.IsEmpty())
	{
		return FCookCacheResult{ECookCacheOutcome::BuiltRefused, MoveTemp(Refusal)};
	}
	// Stored where an entry stands too; the put outlives its owner, as a put the cook does not wait for.
	FRequestOwner Storing(EPriority::Normal);
	GetCache().PutValue({FCachePutValueRequest{UE::FSharedString(Owner), Key, MoveTemp(Value), ECachePolicy::Store}}, Storing);
	Storing.KeepAlive();
	return FCookCacheResult{ECookCacheOutcome::Built, FString()};
}

FString UE::DNA3Module::Private::CookKeyOf(const TArray<FString>& Inputs)
{
	const FString Joined = FString::Join(Inputs, TEXT("\n"));
	const FBlake3Hash Key = FBlake3::HashBuffer(*Joined, static_cast<uint64>(Joined.Len()) * sizeof(TCHAR));
	return TEXT("DNA3COOK_") + BytesToHex(Key.GetBytes(), static_cast<int32>(sizeof(FBlake3Hash::ByteArray)));
}
#endif
