// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AutoRTFM.h"
#include "Application/SlateApplicationBase.h"
#include "Containers/Map.h"
#include "Fonts/CompositeFont.h"
#include "Fonts/FontCache.h"
#include "Fonts/FontCacheUtils.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Rendering/SlateRenderer.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

#include <limits>

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::Slate::Test::FontCacheAbort
{
	/** A cache value: the abort handler finds an entry by its value */
	struct FValue
	{
		int32 Number = 0;
	};

	/** Owns a map like the font caches do, with the same kind of value */
	template<typename MapType>
	class TOwner : public TSharedFromThis<TOwner<MapType>>
	{
	public:
		MapType Map;
	};

	/** A compact map moves its last element into the slot of a removed one, so element ids change */
	using FCompactOwner = TOwner<TCompactMap<int32, TUniquePtr<FValue>>>;
	/** The default map, keyed by a float that can be NaN, which never compares equal to itself */
	using FFloatOwner = TOwner<TMap<float, TUniquePtr<FValue>>>;

	/** Adds an entry in the open, as the font caches do, and has it removed if the transaction aborts */
	template<typename OwnerType, typename KeyType>
	static void AddEntry(OwnerType& Owner, const KeyType Key, const int32 Number)
	{
		UE_AUTORTFM_OPEN
		{
			const FValue* const Value = Owner.Map.Add(Key, MakeUnique<FValue>(FValue{ Number })).Get();
			RemoveCacheEntryOnAbort(Owner, [](OwnerType& InOwner) -> auto& { return InOwner.Map; }, Key, Value);
		};
	}

	/** The numbers of the values in the map, in any order */
	template<typename MapType>
	static TArray<int32> GetNumbers(const MapType& Map)
	{
		TArray<int32> Numbers;
		for (const auto& Pair : Map)
		{
			Numbers.Add(Pair.Value->Number);
		}
		Numbers.Sort();
		return Numbers;
	}

	static bool EndedAsAsked(const AutoRTFM::ETransactionResult Result, const bool bAbort)
	{
		return Result == (bAbort ? AutoRTFM::ETransactionResult::AbortedByRequest : AutoRTFM::ETransactionResult::Committed);
	}
}

BEGIN_DEFINE_SPEC(FSlateCoreFontCacheAbortSpec, "Slate.Core.Fonts.RemoveCacheEntryOnAbort", EAutomationTestFlags::EngineFilter | EAutomationTestFlags_ApplicationContextMask)
	/** Reports and returns false when nothing can run inside a transaction */
	bool CanRun();
END_DEFINE_SPEC(FSlateCoreFontCacheAbortSpec)

bool FSlateCoreFontCacheAbortSpec::CanRun()
{
#if UE_AUTORTFM
	if (AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		return true;
	}
#endif
	AddInfo(TEXT("Skipped: the AutoRTFM runtime is disabled, so nothing runs inside a transaction."));
	return false;
}

void FSlateCoreFontCacheAbortSpec::Define()
{
	using namespace UE::Slate::Test::FontCacheAbort;

	for (const bool bAbort : { false, true })
	{
		It(FString::Printf(TEXT("EntryMovedByARemoval.%s"), bAbort ? TEXT("Aborts") : TEXT("Commits")), [this, bAbort]()
		{
			if (!CanRun())
			{
				return;
			}
			const TSharedRef<FCompactOwner> Owner = MakeShared<FCompactOwner>();
			Owner->Map.Add(1, MakeUnique<FValue>(FValue{ 1 }));
			Owner->Map.Add(2, MakeUnique<FValue>(FValue{ 2 }));
			const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&Owner, bAbort]()
			{
				AddEntry(*Owner, 3, 3);
				// Removing the first element moves the entry that the transaction added into its slot
				UE_AUTORTFM_OPEN
				{
					Owner->Map.Remove(1);
				};
				if (bAbort)
				{
					AutoRTFM::AbortTransaction();
				}
			});
			TestTrue(TEXT("The transaction ends as asked"), EndedAsAsked(Result, bAbort));
			TestEqual(TEXT("Only a commit keeps the entry that the transaction added"), GetNumbers(Owner->Map), bAbort ? TArray<int32>{ 2 } : TArray<int32>{ 2, 3 });
		});

		It(FString::Printf(TEXT("KeyThatNeverMatches.%s"), bAbort ? TEXT("Aborts") : TEXT("Commits")), [this, bAbort]()
		{
			if (!CanRun())
			{
				return;
			}
			const TSharedRef<FFloatOwner> Owner = MakeShared<FFloatOwner>();
			Owner->Map.Add(1.0f, MakeUnique<FValue>(FValue{ 1 }));
			const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&Owner, bAbort]()
			{
				AddEntry(*Owner, std::numeric_limits<float>::quiet_NaN(), 2);
				AddEntry(*Owner, 3.0f, 3);
				if (bAbort)
				{
					AutoRTFM::AbortTransaction();
				}
			});
			TestTrue(TEXT("The transaction ends as asked"), EndedAsAsked(Result, bAbort));
			TestEqual(TEXT("Only a commit keeps the entries that the transaction added"), GetNumbers(Owner->Map), bAbort ? TArray<int32>{ 1 } : TArray<int32>{ 1, 2, 3 });
		});

		It(FString::Printf(TEXT("OwnerWithoutASharedPointer.%s"), bAbort ? TEXT("Aborts") : TEXT("Commits")), [this, bAbort]()
		{
			if (!CanRun())
			{
				return;
			}
			FFloatOwner Owner;
			Owner.Map.Add(1.0f, MakeUnique<FValue>(FValue{ 1 }));
			const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&Owner, bAbort]()
			{
				AddEntry(Owner, 2.0f, 2);
				if (bAbort)
				{
					AutoRTFM::AbortTransaction();
				}
			});
			TestTrue(TEXT("The transaction ends as asked"), EndedAsAsked(Result, bAbort));
			TestEqual(TEXT("Only a commit keeps the entry that the transaction added"), GetNumbers(Owner.Map), bAbort ? TArray<int32>{ 1 } : TArray<int32>{ 1, 2 });
		});
	}

	It("IdReusedAfterAFlush", [this]()
	{
		if (!CanRun())
		{
			return;
		}
		// The entry that takes the id after the flush isn't the one the handler was registered for, so it stays.
		// Its value is made before the flush, so that it can't get the address of the value that the flush frees.
		const TSharedRef<FFloatOwner> Owner = MakeShared<FFloatOwner>();
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&Owner]()
		{
			AddEntry(*Owner, 1.0f, 1);
			UE_AUTORTFM_OPEN
			{
				TUniquePtr<FValue> Value = MakeUnique<FValue>(FValue{ 2 });
				Owner->Map.Empty();
				Owner->Map.Add(2.0f, MoveTemp(Value));
			};
			AutoRTFM::AbortTransaction();
		});
		TestTrue(TEXT("The transaction aborts"), EndedAsAsked(Result, /*bAbort*/true));
		TestEqual(TEXT("The entry added in the open after the flush stays"), GetNumbers(Owner->Map), TArray<int32>{ 2 });
	});

	It("StorageReleasedWhenTheAbortEmptiesTheMap", [this]()
	{
		if (!CanRun())
		{
			return;
		}
		// The abort frees an owner that the transaction made without its destructor, so the abort has to release the storage
		// that the map allocated in the open. Owners that outlive the abort show whether it does.
		const TSharedRef<FFloatOwner> Owner = MakeShared<FFloatOwner>();
		const TSharedRef<FCompactOwner> CompactOwner = MakeShared<FCompactOwner>();
		const TSharedRef<FFloatOwner> KeptOwner = MakeShared<FFloatOwner>();
		KeptOwner->Map.Add(1.0f, MakeUnique<FValue>(FValue{ 1 }));
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&Owner, &CompactOwner, &KeptOwner]()
		{
			AddEntry(*Owner, 1.0f, 1);
			AddEntry(*Owner, 2.0f, 2);
			AddEntry(*CompactOwner, 1, 1);
			AddEntry(*KeptOwner, 2.0f, 2);
			AutoRTFM::AbortTransaction();
		});
		TestTrue(TEXT("The transaction aborts"), EndedAsAsked(Result, /*bAbort*/true));
		TestEqual(TEXT("The abort empties the map"), Owner->Map.Num(), 0);
		TestEqual(TEXT("The emptied map has no storage"), Owner->Map.GetAllocatedSize(), SIZE_T(0));
		TestEqual(TEXT("The abort empties the compact map"), CompactOwner->Map.Num(), 0);
		TestEqual(TEXT("The emptied compact map has no storage"), CompactOwner->Map.GetAllocatedSize(), SIZE_T(0));
		TestEqual(TEXT("A map with an entry from before the transaction keeps it"), GetNumbers(KeptOwner->Map), TArray<int32>{ 1 });
	});

	It("OwnerMadeInTheTransaction", [this]()
	{
		if (!CanRun())
		{
			return;
		}
		// The abort handlers run on an owner that the abort frees afterwards
		int32 NumInTransaction = 0;
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&NumInTransaction]()
		{
			const TSharedRef<FCompactOwner> Owner = MakeShared<FCompactOwner>();
			AddEntry(*Owner, 1, 1);
			AddEntry(*Owner, 2, 2);
			const int32 Num = Owner->Map.Num();
			UE_AUTORTFM_OPEN
			{
				NumInTransaction = Num;
			};
			AutoRTFM::AbortTransaction();
		});
		TestTrue(TEXT("The transaction aborts"), EndedAsAsked(Result, /*bAbort*/true));
		TestEqual(TEXT("The owner has the entries in the transaction"), NumInTransaction, 2);
	});

	It("OwnerReleasedBeforeTheAbort", [this]()
	{
		if (!CanRun())
		{
			return;
		}
		TWeakPtr<FCompactOwner> WeakOwner;
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&WeakOwner]()
		{
			UE_AUTORTFM_OPEN
			{
				TSharedPtr<FCompactOwner> Owner = MakeShared<FCompactOwner>();
				WeakOwner = Owner;
				AddEntry(*Owner, 1, 1);
				Owner.Reset();
			};
			AutoRTFM::AbortTransaction();
		});
		TestTrue(TEXT("The transaction aborts"), EndedAsAsked(Result, /*bAbort*/true));
		TestFalse(TEXT("The owner is gone, and the handler leaves it alone"), WeakOwner.IsValid());
	});
}

#if WITH_EDITOR && WITH_FREETYPE
/**
 * FFontFaceData::SetData resets the preprocessed geometries in the closed. When EnsurePreprocessedFontGeometry builds them
 * again in the same transaction and it aborts, the font face data has to get its geometries from before the transaction back.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateCorePreprocessedGeometryInTransactionTest, "Slate.Core.Fonts.PreprocessedGeometryInTransaction", EAutomationTestFlags::EngineFilter | EAutomationTestFlags_ApplicationContextMask)
bool FSlateCorePreprocessedGeometryInTransactionTest::RunTest(const FString& Parameters)
{
#if UE_AUTORTFM
	const bool bRuntimeEnabled = AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled();
#else
	const bool bRuntimeEnabled = false;
#endif
	if (!bRuntimeEnabled)
	{
		AddInfo(TEXT("Skipped: the AutoRTFM runtime is disabled, so nothing runs inside a transaction."));
		return true;
	}
	FSlateRenderer* const Renderer = FSlateApplicationBase::IsInitialized() ? FSlateApplicationBase::Get().GetRenderer() : nullptr;
	if (!Renderer || !IsSlateSdfTextFeatureEnabled())
	{
		AddInfo(TEXT("Skipped: there is no font cache, or signed distance field text is disabled, so nothing is preprocessed."));
		return true;
	}
	TArray<uint8> FontFile;
	if (!FFileHelper::LoadFileToArray(FontFile, *(FPaths::EngineContentDir() / TEXT("Slate/Fonts/Roboto-Regular.ttf"))))
	{
		AddInfo(TEXT("Skipped: the Roboto font file isn't available."));
		return true;
	}
	FSlateFontCache& FontCache = *Renderer->GetFontCache();
	const FFontFaceDataRef FontFaceData = FFontFaceData::MakeFontFaceData(CopyTemp(FontFile));
	TestTrue(TEXT("The geometries are built outside a transaction"), FontCache.EnsurePreprocessedFontGeometry(FontFaceData));
	const UE::FontCore::FPreprocessedFontGeometry* const GeometriesBefore = FontFaceData->GetPreprocessedFontGeometries().GetData();
	const int32 NumBefore = FontFaceData->GetPreprocessedFontGeometries().Num();
	const SIZE_T SizeBefore = FontFaceData->GetAllocatedSize();
	TestTrue(TEXT("The font has geometries"), NumBefore > 0);

	bool bBuiltInTransaction = false;
	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&FontCache, &FontFaceData, &FontFile, &bBuiltInTransaction]()
	{
		FontFaceData->SetData(CopyTemp(FontFile));
		const bool bBuilt = FontCache.EnsurePreprocessedFontGeometry(FontFaceData);
		UE_AUTORTFM_OPEN
		{
			bBuiltInTransaction = bBuilt;
		};
		AutoRTFM::AbortTransaction();
	});
	TestTrue(TEXT("The transaction aborts"), Result == AutoRTFM::ETransactionResult::AbortedByRequest);
	TestTrue(TEXT("The geometries are built again in the transaction"), bBuiltInTransaction);
	TestTrue(TEXT("The abort gives the geometries from before the transaction back"), FontFaceData->GetPreprocessedFontGeometries().GetData() == GeometriesBefore);
	TestEqual(TEXT("The abort gives the number of geometries back"), FontFaceData->GetPreprocessedFontGeometries().Num(), NumBefore);
	TestEqual(TEXT("The abort gives the allocated size back"), FontFaceData->GetAllocatedSize(), SizeBefore);
	return true;
}
#endif // WITH_EDITOR && WITH_FREETYPE

#endif // WITH_DEV_AUTOMATION_TESTS
