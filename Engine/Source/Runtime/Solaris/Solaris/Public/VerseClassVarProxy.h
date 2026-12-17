// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "VerseVM/VVMVerseClass.h"

#define UE_API SOLARIS_API

#if WITH_VERSE_BPVM
class CVerseClassVarProxy final
{
public:
	using TAccessors = TMap<int, FVerseClassVarAccessor>;

	CVerseClassVarProxy() = default;
	CVerseClassVarProxy(const CVerseClassVarProxy&) = delete;
	CVerseClassVarProxy& operator=(const CVerseClassVarProxy&) = delete;
	CVerseClassVarProxy(CVerseClassVarProxy&&) = delete;
	CVerseClassVarProxy& operator=(CVerseClassVarProxy&&) = delete;
	UE_API ~CVerseClassVarProxy();

	static UE_API TWeakPtr<CVerseClassVarProxy, ESPMode::NotThreadSafe> New(UObject* Obj, FProperty* ResultType, const TAccessors* Accessors);
	static UE_API void Delete(CVerseClassVarProxy* P);

	// The common case has no live proxy anywhere; TMap::Find hashes before it checks the element count.
	static FORCEINLINE CVerseClassVarProxy* FindProxyOf(void* Key)
	{
		if (VoidPtrProxies.IsEmpty())
		{
			return nullptr;
		}
		return FindProxyOfSlow(Key);
	}
	static UE_API CVerseClassVarProxy* FindProxyOfSlow(void* Key);
	UE_API void MapTo(const void* X);

	UObject* GetObj() { return Obj.Get(); }

	// Returns `false` if encountered a Verse runtime error. `bWantsResult` false (removers) skips copying the result.
	UE_API bool Invoke(bool bWantsResult = true);

	bool IsInvoked() const { return State != EInvocation::NotCalledYet; }
	bool DidInvocationSucceed() { return State == EInvocation::Succeeded; }

	UE_API void AppendArg(FName Value);
	UE_API void AppendArg(int64 Value);
	UE_API void AppendArg(FProperty* Type, void* Value);
	UE_API void* SetSetterRHS(FProperty* Type);

	UE_API void SetResultType(FProperty* ResultType);
	UE_API void SetResultTypeOptionOf(FProperty* ResultType);
	UE_API void SetResultTypeReferenceTo(FProperty* ResultType);

	uint8* GetResultAddress() const { return reinterpret_cast<uint8*>(ExpectedResult.Data); }
	UE_API void CopyResultTo(void* Dest);

 private:

	struct FValue
	{
		enum class EOuter { None, Option };

		FProperty* Type{};
		void* Data{};
		EOuter Outer = EOuter::None;

		void Allocate();
		void CopyTo(void* Dest);

		bool IsOptional() const;
		void Free()
		{
			FMemory::Free(Data);
			Data = {};
		}
		void Destroy()
		{
			if (Type && Data)
			{
				Type->DestroyValue(Data);
			}
		}
		void DestroyAndFree()
		{
			Destroy();
			Free();
		}
	};

	UE_API void SetResultType(FProperty* Type, FValue::EOuter Outer);

	TWeakObjectPtr<UObject> Obj;
	const TAccessors* Accessors{};
	TArray<FValue> Args;
	FValue SetterRHS;

	FValue ExpectedResult;

	enum class EInvocation
	{
		NotCalledYet,
		Failed,
		Succeeded
	};
	EInvocation State{EInvocation::NotCalledYet};

	TSet<const void*> MappedPointers;
	static UE_API TMap<const void*, CVerseClassVarProxy*> VoidPtrProxies;
	// NOTE: We set this to be non-threadsafe specifically to instruct AutoRTFM not to defer
	// decrementing the refcount and potentially causing the memory to remain around, thus allowing it to still
	// be found from the `VoidPtrProxies` table.
	static UE_API TMap<CVerseClassVarProxy*, TSharedPtr<CVerseClassVarProxy, ESPMode::NotThreadSafe>> AllProxies;
};
#endif

#undef UE_API
