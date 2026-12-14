// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_TESTS

#include "CoreGlobals.h"
#include "Math/IntRect.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/TestHarnessAdapter.h"
#include "Textures/TextureAtlas.h"

#include <new>

namespace
{
	class FTestTextureAtlas : public FTextureAtlas
	{
	public:
		using FTextureAtlas::FTextureAtlas;
		using FTextureAtlas::FindSlotForTexture;
		using FTextureAtlas::InitAtlasData;
		using FTextureAtlas::ConsumeDirtyRegion;
		using FTextureAtlas::MarkSlotDirty;

		bool NeedsUpdate() const { return bNeedsUpdate; }
		void ClearNeedsUpdate() { bNeedsUpdate = false; }

		virtual void ConditionalUpdateTexture() override {}
		virtual void ReleaseResources() override {}
		virtual FSlateShaderResource* GetAtlasTexture() const override { return nullptr; }

		const TArray<uint8>& GetPixels() const 
		{ 
			return AtlasData; 
		}
	};

	struct FTestRequest
	{
		uint32 Width = 0;
		uint32 Height = 0;
	};

	FIntRect GetSlotRect(const FAtlasedTextureSlot& Slot)
	{
		return FIntRect(
			FIntPoint((int32)Slot.X, (int32)Slot.Y),
			FIntPoint((int32)(Slot.X + Slot.Width), (int32)(Slot.Y + Slot.Height)));
	}

	/** The texel region consumers publish, derived as FFontCache does for StartU/StartV/USize/VSize. */
	FIntRect GetSlotInteriorRect(const FAtlasedTextureSlot& Slot)
	{
		const int32 StartU = (int32)(Slot.X + Slot.Padding);
		const int32 StartV = (int32)(Slot.Y + Slot.Padding);
		const int32 USize = (int32)(Slot.Width - 2 * Slot.Padding);
		const int32 VSize = (int32)(Slot.Height - 2 * Slot.Padding);

		return FIntRect(FIntPoint(StartU, StartV), FIntPoint(StartU + USize, StartV + VSize));
	}

	uint8 ReadPixel(const FTestTextureAtlas& Atlas, int32 X, int32 Y)
	{
		return Atlas.GetPixels()[Y * (int32)Atlas.GetWidth() + X];
	}

	/** A texel of a four byte atlas. Msdf channels carry distances rather than colour. */
	struct FTestPixel
	{
		uint8 Channels[4] = { 0, 0, 0, 0 };

		bool operator==(const FTestPixel& Other) const
		{
			return Channels[0] == Other.Channels[0]
				&& Channels[1] == Other.Channels[1]
				&& Channels[2] == Other.Channels[2]
				&& Channels[3] == Other.Channels[3];
		}
	};

	FTestPixel ReadWidePixel(const FTestTextureAtlas& Atlas, int32 X, int32 Y)
	{
		const TArray<uint8>& Pixels = Atlas.GetPixels();
		const int32 Offset = (Y * (int32)Atlas.GetWidth() + X) * 4;

		return FTestPixel{ { Pixels[Offset], Pixels[Offset + 1], Pixels[Offset + 2], Pixels[Offset + 3] } };
	}

	const TArray<uint8> WideSourceData =
	{
		10, 11, 12, 13,		20, 21, 22, 23,
		30, 31, 32, 33,		40, 41, 42, 43,
	};

	const FTestPixel WideTopLeft{ { 10, 11, 12, 13 } };
	const FTestPixel WideTopRight{ { 20, 21, 22, 23 } };
	const FTestPixel WideBottomLeft{ { 30, 31, 32, 33 } };
	const FTestPixel WideBottomRight{ { 40, 41, 42, 43 } };

	const FTestRequest VariedRequests[] =
	{
		{ 13, 7 }, { 5, 5 }, { 40, 20 }, { 1, 1 }, { 64, 64 },
		{ 9, 33 }, { 22, 22 }, { 2, 50 }, { 31, 7 }, { 6, 6 },
		{ 17, 17 }, { 50, 50 }, { 3, 3 }, { 8, 29 }, { 45, 10 },
		{ 2, 2 }, { 19, 4 }, { 4, 19 }, { 12, 12 }, { 100, 5 },
	};
}

TEST_CASE_NAMED(FTextureAtlasContractTest, "FontCore::TextureAtlas::Contract", "[FontCore][TextureAtlas]")
{
	SECTION("Allocation reserves the requested size plus padding on every side")
	{
		const ETextureAtlasPaddingStyle Styles[] = { NoPadding, DilateBorder, PadWithZero };

		for (ETextureAtlasPaddingStyle Style : Styles)
		{
			FTestTextureAtlas Atlas(64, 64, 1, Style, false);
			const uint8 ExpectedPadding = (Style == NoPadding) ? 0 : 1;

			const FAtlasedTextureSlot* Slot = Atlas.FindSlotForTexture(10, 12);
			CHECKED_IF(Slot != nullptr)
			{
				CHECK(Slot->Padding == ExpectedPadding);
				CHECK(Slot->Width == 10 + (2 * ExpectedPadding));
				CHECK(Slot->Height == 12 + (2 * ExpectedPadding));
			}
		}
	}

	SECTION("Published interior matches the requested size exactly")
	{
		const ETextureAtlasPaddingStyle Styles[] = { NoPadding, DilateBorder, PadWithZero };

		for (ETextureAtlasPaddingStyle Style : Styles)
		{
			FTestTextureAtlas Atlas(64, 64, 1, Style, false);

			const FAtlasedTextureSlot* Slot = Atlas.FindSlotForTexture(10, 12);
			CHECKED_IF(Slot != nullptr)
			{
				const FIntRect Interior = GetSlotInteriorRect(*Slot);
				CHECK(Interior.Width() == 10);
				CHECK(Interior.Height() == 12);
			}
		}
	}

	SECTION("Allocated slots never overlap and stay inside the atlas")
	{
		const ETextureAtlasPaddingStyle Styles[] = { NoPadding, DilateBorder };

		for (ETextureAtlasPaddingStyle Style : Styles)
		{
			FTestTextureAtlas Atlas(128, 128, 1, Style, false);
			const FIntRect AtlasRect(FIntPoint(0, 0), FIntPoint((int32)Atlas.GetWidth(), (int32)Atlas.GetHeight()));

			TArray<FIntRect> SlotRects;
			for (const FTestRequest& Request : VariedRequests)
			{
				if (const FAtlasedTextureSlot* Slot = Atlas.FindSlotForTexture(Request.Width, Request.Height))
				{
					SlotRects.Add(GetSlotRect(*Slot));
				}
			}

			CHECK(SlotRects.Num() > 0);

			for (const FIntRect& SlotRect : SlotRects)
			{
				CHECK(AtlasRect.Contains(SlotRect.Min));
				CHECK(SlotRect.Max.X <= AtlasRect.Max.X);
				CHECK(SlotRect.Max.Y <= AtlasRect.Max.Y);
			}

			// Padded extents must stay disjoint, otherwise bilinear sampling bleeds between glyphs.
			for (int32 IndexA = 0; IndexA < SlotRects.Num(); ++IndexA)
			{
				for (int32 IndexB = IndexA + 1; IndexB < SlotRects.Num(); ++IndexB)
				{
					CHECK_FALSE(SlotRects[IndexA].Intersect(SlotRects[IndexB]));
				}
			}
		}
	}

	SECTION("Published interiors never overlap")
	{
		FTestTextureAtlas Atlas(128, 128, 1, DilateBorder, false);

		TArray<FIntRect> InteriorRects;
		for (const FTestRequest& Request : VariedRequests)
		{
			if (const FAtlasedTextureSlot* Slot = Atlas.FindSlotForTexture(Request.Width, Request.Height))
			{
				InteriorRects.Add(GetSlotInteriorRect(*Slot));
			}
		}

		CHECK(InteriorRects.Num() > 0);

		for (int32 IndexA = 0; IndexA < InteriorRects.Num(); ++IndexA)
		{
			for (int32 IndexB = IndexA + 1; IndexB < InteriorRects.Num(); ++IndexB)
			{
				CHECK_FALSE(InteriorRects[IndexA].Intersect(InteriorRects[IndexB]));
			}
		}
	}

	SECTION("Requests that cannot fit are refused")
	{
		FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);

		CHECK(Atlas.FindSlotForTexture(65, 65) == nullptr);
		CHECK(Atlas.FindSlotForTexture(65, 64) == nullptr);
		CHECK(Atlas.FindSlotForTexture(64, 65) == nullptr);
	}

	SECTION("Padding is included in what must fit")
	{
		// Padding costs a texel per side, so the largest request a 64x64 atlas can take is 62x62.
		{
			FTestTextureAtlas Atlas(64, 64, 1, DilateBorder, false);
			CHECK(Atlas.FindSlotForTexture(64, 64) == nullptr);
		}
		{
			FTestTextureAtlas Atlas(64, 64, 1, DilateBorder, false);
			CHECK(Atlas.FindSlotForTexture(63, 63) == nullptr);
		}
		{
			FTestTextureAtlas Atlas(64, 64, 1, DilateBorder, false);
			CHECK(Atlas.FindSlotForTexture(62, 62) != nullptr);
		}
		{
			FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);
			CHECK(Atlas.FindSlotForTexture(64, 64) != nullptr);
		}
	}

	SECTION("A refused request leaves the atlas usable")
	{
		FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);

		CHECK(Atlas.FindSlotForTexture(65, 65) == nullptr);
		CHECK(Atlas.GetNumAllocatedSlots() == 0);
		CHECK(Atlas.FindSlotForTexture(16, 16) != nullptr);
		CHECK(Atlas.GetNumAllocatedSlots() == 1);
	}

	SECTION("An atlas that exactly divides into tiles accepts every tile")
	{
		FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);

		for (int32 Index = 0; Index < 16; ++Index)
		{
			CHECK(Atlas.FindSlotForTexture(16, 16) != nullptr);
		}

		CHECK(Atlas.FindSlotForTexture(16, 16) == nullptr);
		CHECK(Atlas.GetNumAllocatedSlots() == 16);
	}

	SECTION("Allocation count tracks successful allocations only")
	{
		FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);

		CHECK(Atlas.GetNumAllocatedSlots() == 0);

		Atlas.FindSlotForTexture(16, 16);
		CHECK(Atlas.GetNumAllocatedSlots() == 1);

		Atlas.FindSlotForTexture(16, 16);
		CHECK(Atlas.GetNumAllocatedSlots() == 2);

		Atlas.FindSlotForTexture(65, 65);
		CHECK(Atlas.GetNumAllocatedSlots() == 2);
	}

	SECTION("Allocated slots keep their identity and geometry as the atlas fills")
	{
		// Callers cache UVs baked at allocation time, and the atlas debug view keys off the slot
		// pointer, so neither may be invalidated by later allocations.
		FTestTextureAtlas Atlas(128, 128, 1, NoPadding, false);

		TArray<const FAtlasedTextureSlot*> Slots;
		TArray<FIntRect> RectsWhenAllocated;

		for (const FTestRequest& Request : VariedRequests)
		{
			if (const FAtlasedTextureSlot* Slot = Atlas.FindSlotForTexture(Request.Width, Request.Height))
			{
				Slots.Add(Slot);
				RectsWhenAllocated.Add(GetSlotRect(*Slot));
			}
		}

		CHECK(Slots.Num() > 1);

		for (int32 Index = 0; Index < Slots.Num(); ++Index)
		{
			CHECK(GetSlotRect(*Slots[Index]) == RectsWhenAllocated[Index]);
		}
	}

	SECTION("Writing a slot does not disturb an earlier slot")
	{
		FTestTextureAtlas Atlas(32, 32, 1, DilateBorder, false);
		const TArray<uint8> FirstData = { 10, 20, 30, 40 };
		const TArray<uint8> SecondData = { 50, 60, 70, 80 };

		const FAtlasedTextureSlot* FirstSlot = Atlas.AddTexture(2, 2, FirstData);
		const FAtlasedTextureSlot* SecondSlot = Atlas.AddTexture(2, 2, SecondData);

		CHECKED_IF((FirstSlot != nullptr && SecondSlot != nullptr))
		{
			const FIntRect FirstInterior = GetSlotInteriorRect(*FirstSlot);
			CHECK(ReadPixel(Atlas, FirstInterior.Min.X, FirstInterior.Min.Y) == 10);
			CHECK(ReadPixel(Atlas, FirstInterior.Min.X + 1, FirstInterior.Min.Y) == 20);
			CHECK(ReadPixel(Atlas, FirstInterior.Min.X, FirstInterior.Min.Y + 1) == 30);
			CHECK(ReadPixel(Atlas, FirstInterior.Min.X + 1, FirstInterior.Min.Y + 1) == 40);
		}
	}

	SECTION("Dilated padding repeats the edge texels of the interior")
	{
		FTestTextureAtlas Atlas(8, 8, 1, DilateBorder, false);
		const TArray<uint8> SourceData = { 10, 20, 30, 40 };

		const FAtlasedTextureSlot* Slot = Atlas.AddTexture(2, 2, SourceData);
		CHECKED_IF(Slot != nullptr)
		{
			const FIntRect Rect = GetSlotRect(*Slot);
			const uint8 Expected[4][4] =
			{
				{ 10, 10, 20, 20 },
				{ 10, 10, 20, 20 },
				{ 30, 30, 40, 40 },
				{ 30, 30, 40, 40 },
			};

			for (int32 Row = 0; Row < 4; ++Row)
			{
				for (int32 Col = 0; Col < 4; ++Col)
				{
					CHECK(ReadPixel(Atlas, Rect.Min.X + Col, Rect.Min.Y + Row) == Expected[Row][Col]);
				}
			}
		}
	}

	SECTION("Zeroed padding surrounds the interior with zeros")
	{
		FTestTextureAtlas Atlas(8, 8, 1, PadWithZero, false);
		const TArray<uint8> SourceData = { 10, 20, 30, 40 };

		const FAtlasedTextureSlot* Slot = Atlas.AddTexture(2, 2, SourceData);
		CHECKED_IF(Slot != nullptr)
		{
			const FIntRect Rect = GetSlotRect(*Slot);
			const uint8 Expected[4][4] =
			{
				{ 0, 0, 0, 0 },
				{ 0, 10, 20, 0 },
				{ 0, 30, 40, 0 },
				{ 0, 0, 0, 0 },
			};

			for (int32 Row = 0; Row < 4; ++Row)
			{
				for (int32 Col = 0; Col < 4; ++Col)
				{
					CHECK(ReadPixel(Atlas, Rect.Min.X + Col, Rect.Min.Y + Row) == Expected[Row][Col]);
				}
			}
		}
	}

	SECTION("Dilated padding repeats every channel of a four byte texel")
	{
		FTestTextureAtlas Atlas(8, 8, 4, DilateBorder, false);

		const FAtlasedTextureSlot* Slot = Atlas.AddTexture(2, 2, WideSourceData);
		CHECKED_IF(Slot != nullptr)
		{
			const FIntRect Rect = GetSlotRect(*Slot);
			const FIntRect Interior = GetSlotInteriorRect(*Slot);

			CHECK(ReadWidePixel(Atlas, Interior.Min.X, Interior.Min.Y) == WideTopLeft);
			CHECK(ReadWidePixel(Atlas, Interior.Min.X + 1, Interior.Min.Y) == WideTopRight);
			CHECK(ReadWidePixel(Atlas, Interior.Min.X, Interior.Min.Y + 1) == WideBottomLeft);
			CHECK(ReadWidePixel(Atlas, Interior.Min.X + 1, Interior.Min.Y + 1) == WideBottomRight);

			// Every padding texel repeats the interior texel nearest it, across all four channels.
			for (int32 Y = Rect.Min.Y; Y < Rect.Max.Y; ++Y)
			{
				for (int32 X = Rect.Min.X; X < Rect.Max.X; ++X)
				{
					const int32 NearestX = FMath::Clamp(X, Interior.Min.X, Interior.Max.X - 1);
					const int32 NearestY = FMath::Clamp(Y, Interior.Min.Y, Interior.Max.Y - 1);

					CHECK(ReadWidePixel(Atlas, X, Y) == ReadWidePixel(Atlas, NearestX, NearestY));
				}
			}
		}
	}

	SECTION("Zeroed padding clears every channel of a four byte texel")
	{
		FTestTextureAtlas Atlas(8, 8, 4, PadWithZero, false);

		const FAtlasedTextureSlot* Slot = Atlas.AddTexture(2, 2, WideSourceData);
		CHECKED_IF(Slot != nullptr)
		{
			const FIntRect Rect = GetSlotRect(*Slot);
			const FIntRect Interior = GetSlotInteriorRect(*Slot);
			const FTestPixel ZeroPixel;

			CHECK(ReadWidePixel(Atlas, Interior.Min.X, Interior.Min.Y) == WideTopLeft);
			CHECK(ReadWidePixel(Atlas, Interior.Min.X + 1, Interior.Min.Y) == WideTopRight);
			CHECK(ReadWidePixel(Atlas, Interior.Min.X, Interior.Min.Y + 1) == WideBottomLeft);
			CHECK(ReadWidePixel(Atlas, Interior.Min.X + 1, Interior.Min.Y + 1) == WideBottomRight);

			for (int32 Y = Rect.Min.Y; Y < Rect.Max.Y; ++Y)
			{
				for (int32 X = Rect.Min.X; X < Rect.Max.X; ++X)
				{
					if (!Interior.Contains(FIntPoint(X, Y)))
					{
						CHECK(ReadWidePixel(Atlas, X, Y) == ZeroPixel);
					}
				}
			}
		}
	}

	SECTION("Writing a four byte slot does not disturb an earlier slot")
	{
		FTestTextureAtlas Atlas(32, 32, 4, DilateBorder, false);
		const TArray<uint8> SecondData =
		{
			50, 51, 52, 53,		60, 61, 62, 63,
			70, 71, 72, 73,		80, 81, 82, 83,
		};

		const FAtlasedTextureSlot* FirstSlot = Atlas.AddTexture(2, 2, WideSourceData);
		const FAtlasedTextureSlot* SecondSlot = Atlas.AddTexture(2, 2, SecondData);

		CHECKED_IF((FirstSlot != nullptr && SecondSlot != nullptr))
		{
			const FIntRect FirstInterior = GetSlotInteriorRect(*FirstSlot);

			CHECK(ReadWidePixel(Atlas, FirstInterior.Min.X, FirstInterior.Min.Y) == WideTopLeft);
			CHECK(ReadWidePixel(Atlas, FirstInterior.Min.X + 1, FirstInterior.Min.Y) == WideTopRight);
			CHECK(ReadWidePixel(Atlas, FirstInterior.Min.X, FirstInterior.Min.Y + 1) == WideBottomLeft);
			CHECK(ReadWidePixel(Atlas, FirstInterior.Min.X + 1, FirstInterior.Min.Y + 1) == WideBottomRight);
		}
	}

	SECTION("A zero-area request is accepted")
	{
		// Whitespace glyphs rasterize to nothing but still need a slot.
		FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);
		const TArray<uint8> EmptyData;

		const FAtlasedTextureSlot* Slot = Atlas.AddTexture(0, 0, EmptyData);
		CHECK(Slot != nullptr);
		CHECK(Atlas.GetNumAllocatedSlots() == 1);
	}

	SECTION("A request served after the atlas is nearly full is either refused or valid")
	{
		FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);

		const FAtlasedTextureSlot* LargeSlot = Atlas.FindSlotForTexture(63, 63);
		CHECKED_IF(LargeSlot != nullptr)
		{
			const FIntRect LargeRect = GetSlotRect(*LargeSlot);

			// Refusing is permitted; placing it overlapping or out of bounds is not.
			if (const FAtlasedTextureSlot* SmallSlot = Atlas.FindSlotForTexture(1, 1))
			{
				const FIntRect SmallRect = GetSlotRect(*SmallSlot);
				CHECK_FALSE(LargeRect.Intersect(SmallRect));
				CHECK(SmallRect.Max.X <= (int32)Atlas.GetWidth());
				CHECK(SmallRect.Max.Y <= (int32)Atlas.GetHeight());
			}
		}
	}

	SECTION("EmptyAtlasData releases every allocation and all pixel data")
	{
		FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);

		Atlas.FindSlotForTexture(16, 16);
		Atlas.FindSlotForTexture(16, 16);
		Atlas.EmptyAtlasData();

		CHECK(Atlas.GetNumAllocatedSlots() == 0);
		CHECK(Atlas.GetPixels().Num() == 0);
	}

	SECTION("Emptying then initialising restores a fresh atlas")
	{
		FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);

		Atlas.FindSlotForTexture(64, 64);
		Atlas.EmptyAtlasData();
		Atlas.InitAtlasData();

		CHECK(Atlas.GetNumAllocatedSlots() == 0);
		CHECK(Atlas.GetPixels().Num() == 64 * 64);

		// Exactly one atlas worth of space, so the whole plane is available once and only once.
		CHECK(Atlas.FindSlotForTexture(64, 64) != nullptr);
		CHECK(Atlas.FindSlotForTexture(1, 1) == nullptr);
		CHECK(Atlas.GetNumAllocatedSlots() == 1);
	}

#if WITH_ATLAS_DEBUGGING
	SECTION("GetSlotAtPosition resolves a texel to the slot covering it")
	{
		FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);

		const FAtlasedTextureSlot* FirstSlot = Atlas.FindSlotForTexture(16, 16);
		const FAtlasedTextureSlot* SecondSlot = Atlas.FindSlotForTexture(16, 16);
		const FAtlasedTextureSlot* ThirdSlot = Atlas.FindSlotForTexture(32, 32);

		CHECKED_IF((FirstSlot != nullptr && SecondSlot != nullptr && ThirdSlot != nullptr))
		{
			const FAtlasedTextureSlot* Slots[] = { FirstSlot, SecondSlot, ThirdSlot };
			for (const FAtlasedTextureSlot* Slot : Slots)
			{
				const FIntRect Rect = GetSlotRect(*Slot);
				CHECK(Atlas.GetSlotAtPosition(Rect.Min) == Slot);
				CHECK(Atlas.GetSlotAtPosition(FIntPoint(Rect.Max.X - 1, Rect.Max.Y - 1)) == Slot);
			}
		}

		CHECK(Atlas.GetSlotAtPosition(FIntPoint(63, 63)) == nullptr);
	}
#endif // WITH_ATLAS_DEBUGGING
}

/**
 * Observations of the layout today's allocator produces. Unlike the contract above, these are not
 * promises to callers: an allocator that packs differently may legitimately need them regenerated.
 */
TEST_CASE_NAMED(FTextureAtlasCurrentLayoutTest, "FontCore::TextureAtlas::CurrentLayout", "[FontCore][TextureAtlas]")
{
	SECTION("Placement sequence on an empty atlas")
	{
		FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);

		const FAtlasedTextureSlot* Slot1 = Atlas.FindSlotForTexture(16, 16);
		CHECKED_IF(Slot1 != nullptr)
		{
			CHECK(GetSlotRect(*Slot1) == FIntRect(FIntPoint(0, 0), FIntPoint(16, 16)));
		}

		const FAtlasedTextureSlot* Slot2 = Atlas.FindSlotForTexture(16, 16);
		CHECKED_IF(Slot2 != nullptr)
		{
			CHECK(GetSlotRect(*Slot2) == FIntRect(FIntPoint(0, 16), FIntPoint(16, 32)));
		}

		const FAtlasedTextureSlot* Slot3 = Atlas.FindSlotForTexture(32, 32);
		CHECKED_IF(Slot3 != nullptr)
		{
			CHECK(GetSlotRect(*Slot3) == FIntRect(FIntPoint(16, 0), FIntPoint(48, 32)));
		}

		const FAtlasedTextureSlot* Slot4 = Atlas.FindSlotForTexture(8, 8);
		CHECKED_IF(Slot4 != nullptr)
		{
			CHECK(GetSlotRect(*Slot4) == FIntRect(FIntPoint(48, 0), FIntPoint(56, 8)));
		}

		const FAtlasedTextureSlot* Slot5 = Atlas.FindSlotForTexture(4, 4);
		CHECKED_IF(Slot5 != nullptr)
		{
			CHECK(GetSlotRect(*Slot5) == FIntRect(FIntPoint(56, 0), FIntPoint(60, 4)));
		}

		CHECK(Atlas.GetNumAllocatedSlots() == 5);
	}

	SECTION("Free space is reused most-recently-split first")
	{
		FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);

		Atlas.FindSlotForTexture(16, 16);
		Atlas.FindSlotForTexture(16, 16);
		Atlas.FindSlotForTexture(32, 32);

		// Two free regions fit; the newer one wins.
		const FAtlasedTextureSlot* Slot = Atlas.FindSlotForTexture(16, 32);
		CHECKED_IF(Slot != nullptr)
		{
			CHECK(GetSlotRect(*Slot) == FIntRect(FIntPoint(48, 0), FIntPoint(64, 32)));
		}
	}

	SECTION("Remainders below the minimum slot size are discarded")
	{
		FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);

		Atlas.FindSlotForTexture(63, 63);

		// The 1px remainder on each axis is dropped rather than tracked, so this area is lost.
		CHECK(Atlas.FindSlotForTexture(1, 1) == nullptr);
	}

	SECTION("EmptyAtlasData leaves no free space behind")
	{
		FTestTextureAtlas Atlas(64, 64, 1, NoPadding, false);

		Atlas.FindSlotForTexture(16, 16);
		Atlas.EmptyAtlasData();

		// The atlas stays unusable until it is initialised again.
		CHECK(Atlas.FindSlotForTexture(1, 1) == nullptr);
	}
}

namespace
{
	class FTestFlushableAtlasCache : public FFlushableAtlasCache
	{
	public:
		using FFlushableAtlasCache::FFlushableAtlasCache;

		virtual void RequestFlushCache(const FString& Reason) override
		{
			++NumFlushRequests;
		}

		int32 NumFlushRequests = 0;
	};
}

TEST_CASE_NAMED(FFlushableAtlasCacheInitialFrameCounterTest, "FontCore::FlushableAtlasCache::InitialFrameCounter", "[FontCore][TextureAtlas]")
{
	// A frame counter well past the start, so that the frame of the last flush request must come from the constructor
	TGuardValue<uint64> FrameCounterGuard(GFrameCounter, 1000);

	// Construct the cache on memory that holds garbage equal to the current frame counter, so that an uninitialized
	// frame of the last flush request deterministically reads "a flush was requested this frame".
	alignas(16) uint64 Storage[64];
	static_assert(sizeof(FTestFlushableAtlasCache) <= sizeof(Storage), "Storage is too small");
	for (uint64& Word : Storage)
	{
		Word = GFrameCounter;
	}

	const FAtlasFlushParams FlushParams; // 1 page, frame window of 1
	FTestFlushableAtlasCache* Cache = new (Storage) FTestFlushableAtlasCache(&FlushParams);

	// Grow beyond the maximum number of pages: no flush was ever requested, so this must request one.
	Cache->UpdateFlushCounters(0, 2, 0, 0);
	CHECK(Cache->NumFlushRequests == 1);

	Cache->~FTestFlushableAtlasCache();
}

// An RHI page uploads only the pixels written since its last upload, so the dirty region must cover every write.
// Catches a glyph missing on screen (a write outside the region) or a whole-atlas upload per glyph.
TEST_CASE_NAMED(FTextureAtlasDirtyRegionTest, "FontCore::TextureAtlas::DirtyRegion", "[FontCore][TextureAtlas]")
{
	FTestTextureAtlas Atlas(64, 64, 1, PadWithZero, true);
	const FIntRect WholeAtlas(0, 0, 64, 64);

	// A new atlas is uploaded whole, once
	CHECK(Atlas.ConsumeDirtyRegion() == WholeAtlas);
	CHECK(Atlas.ConsumeDirtyRegion().IsEmpty());

	TArray<uint8> Data;
	Data.Init(7, 10 * 12);

	SECTION("One texture marks its slot, padding included")
	{
		const FAtlasedTextureSlot* Slot = Atlas.AddTexture(10, 12, Data);
		REQUIRE(Slot != nullptr);
		CHECK(Atlas.NeedsUpdate());
		CHECK(Atlas.ConsumeDirtyRegion() == GetSlotRect(*Slot));
		CHECK(Atlas.ConsumeDirtyRegion().IsEmpty());
	}

	SECTION("Textures between two uploads mark the union of their slots")
	{
		const FAtlasedTextureSlot* First = Atlas.AddTexture(10, 12, Data);
		const FAtlasedTextureSlot* Second = Atlas.AddTexture(10, 12, Data);
		const FAtlasedTextureSlot* Third = Atlas.AddTexture(10, 12, Data);
		REQUIRE(First != nullptr);
		REQUIRE(Second != nullptr);
		REQUIRE(Third != nullptr);

		FIntRect Expected = GetSlotRect(*First);
		Expected.Union(GetSlotRect(*Second));
		Expected.Union(GetSlotRect(*Third));
		const FIntRect Region = Atlas.ConsumeDirtyRegion();
		CHECK(Region == Expected);
		CHECK(Region != WholeAtlas);

		// Every pixel the atlas holds is inside the region
		for (int32 Y = 0; Y < 64; ++Y)
		{
			for (int32 X = 0; X < 64; ++X)
			{
				if (ReadPixel(Atlas, X, Y) != 0)
				{
					CHECK(Region.Contains(FIntPoint(X, Y)));
				}
			}
		}
	}

	SECTION("An empty texture marks nothing")
	{
		Atlas.ClearNeedsUpdate();
		Atlas.AddTexture(0, 0, TArray<uint8>());
		CHECK(!Atlas.NeedsUpdate());
		CHECK(Atlas.ConsumeDirtyRegion().IsEmpty());
	}

	SECTION("MarkTextureDirty marks the whole atlas")
	{
		// After the first upload, one glyph marks only its slot
		Atlas.ConsumeDirtyRegion();
		Atlas.AddTexture(10, 12, Data);
		CHECK(Atlas.ConsumeDirtyRegion() != WholeAtlas);
		// After its upload nothing is pending, until MarkTextureDirty
		Atlas.ClearNeedsUpdate();
		Atlas.MarkTextureDirty();
		CHECK(Atlas.NeedsUpdate());
		CHECK(Atlas.ConsumeDirtyRegion() == WholeAtlas);
	}

	SECTION("New atlas data marks the whole atlas")
	{
		Atlas.AddTexture(10, 12, Data);
		Atlas.ConsumeDirtyRegion();
		Atlas.EmptyAtlasData();
		Atlas.InitAtlasData();
		CHECK(Atlas.ConsumeDirtyRegion() == WholeAtlas);
	}

	SECTION("A slot at the far corner stays inside the atlas")
	{
		Atlas.MarkSlotDirty(FAtlasedTextureSlot(60, 60, 4, 4, 0));
		CHECK(Atlas.ConsumeDirtyRegion() == FIntRect(60, 60, 64, 64));
	}
}

#endif // WITH_TESTS
