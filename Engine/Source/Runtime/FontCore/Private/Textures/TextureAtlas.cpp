// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Textures/TextureAtlas.h"
#include "Experimental/ConcurrentLinearAllocator.h"
#include "Fonts/FontCoreGlobals.h"
#include "Fonts/FontMemoryTags.h"
#include "Misc/MemStack.h"
#include "Stats/Stats.h"

#include <limits>

// Covers every texture atlas, font and brush alike, so it goes in the general memory group.
DECLARE_MEMORY_STAT(TEXT("Texture Atlas Memory (CPU)"), STAT_SlateTextureAtlasMemory, STATGROUP_Memory);


const TCHAR* LexToString(ETextureAtlasThreadId ThreadId)
{
	switch (ThreadId)
	{
		case ETextureAtlasThreadId::Unknown: 
			return TEXT("Unknown");
		case ETextureAtlasThreadId::Game: 
			return TEXT("Game");
		case ETextureAtlasThreadId::Render: 
			return TEXT("Render");
		default:
			checkNoEntry();
			break;
	}
	return TEXT("Unsupported thread ID");
}

ETextureAtlasThreadId GetCurrentTextureAtlasThreadId()
{
	// Note: For Game thread ownership, there is a point at which multiple worker threads operate on text simultaneously while the game thread is blocked
	// Access to the font cache is controlled through mutexes so we simply need to check that we are not accessing it from the render thread
	// Game thread access is also allowed when the game thread and render thread are the same
	if (!IsInActualRenderingThread())
	{
		return ETextureAtlasThreadId::Game;
	}
	else if (IsInRenderingThread())
	{
		return ETextureAtlasThreadId::Render;
	}

	return ETextureAtlasThreadId::Unknown;
}

const TCHAR* GetCurrentTextureAtlasThreadIdAsString()
{
	return LexToString(GetCurrentTextureAtlasThreadId());
}

uint32 GetFontAtlasContentBytesPerPixel(EFontAtlasContentType InContentType)
{
	switch (InContentType)
	{
		case EFontAtlasContentType::Alpha:
			return 1;
		case EFontAtlasContentType::Color:
		case EFontAtlasContentType::Msdf:
			return 4;
		default:
			checkNoEntry();
			return 0;
	}
}

/* FTextureAtlas helper class
 *****************************************************************************/

FTextureAtlas::FTextureAtlas( uint32 InWidth, uint32 InHeight, uint32 InBytesPerPixel, ETextureAtlasPaddingStyle InPaddingStyle, bool bInUpdatesAfterInitialization )
	: AtlasData()
	, AtlasUsedSlots(NULL)
	, AtlasEmptySlotsMap()
	, AtlasWidth( InWidth )
	, AtlasHeight( InHeight )
	, BytesPerPixel( InBytesPerPixel )
	, PaddingStyle( InPaddingStyle )
	, NumAllocatedSlots( 0 )
	, bNeedsUpdate( false )
	, bUpdatesAfterInitialization(bInUpdatesAfterInitialization)
#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	, AtlasOwnerThread( ETextureAtlasThreadId::Unknown )
#endif
{
	InitAtlasData();
}

FTextureAtlas::~FTextureAtlas()
{
	EmptyAtlasData();
}


/* FTextureAtlas interface
 *****************************************************************************/

void FTextureAtlas::EmptyAtlasData()
{
	// Remove all nodes
	for (FAtlasedTextureSlot* AtlasEmptySlots : AtlasEmptySlotsMap)
	{
		for (FAtlasedTextureSlot::TIterator SlotIt(AtlasEmptySlots); SlotIt;)
		{
			FAtlasedTextureSlot& CurSlot = *SlotIt;
			SlotIt.Next();
			delete &CurSlot;
		}
	}
	AtlasEmptySlotsMap.Reset();

	for (FAtlasedTextureSlot::TIterator SlotIt(AtlasUsedSlots); SlotIt;)
	{
		FAtlasedTextureSlot& CurSlot = *SlotIt;
		SlotIt.Next();
		delete &CurSlot;
	}
	AtlasUsedSlots = nullptr;
	NumAllocatedSlots = 0;

	STAT(SIZE_T MemoryBefore = AtlasData.GetAllocatedSize());

	// Clear all raw data
	AtlasData.Empty();

	STAT(SIZE_T MemoryAfter = AtlasData.GetAllocatedSize());
	DEC_MEMORY_STAT_BY(STAT_SlateTextureAtlasMemory, MemoryBefore-MemoryAfter);
}


const FAtlasedTextureSlot* FTextureAtlas::AddTexture( uint32 TextureWidth, uint32 TextureHeight, const TArray<uint8>& Data )
{
	// Find a spot for the character in the texture
	const FAtlasedTextureSlot* NewSlot = FindSlotForTexture(TextureWidth, TextureHeight);

	// handle cases like space, where the size of the glyph is zero. The copy data code doesn't handle zero sized source data with a padding
	// so make sure to skip this call.
	if (NewSlot && TextureWidth > 0 && TextureHeight > 0)
	{
		CopyDataIntoSlot(NewSlot, Data);
		MarkSlotDirty(*NewSlot);
	}

	return NewSlot;
}

void FTextureAtlas::MarkTextureDirty()
{
	MarkSlotDirty(FAtlasedTextureSlot(0, 0, AtlasWidth, AtlasHeight, 0));
}

void FTextureAtlas::MarkSlotDirty(const FAtlasedTextureSlot& Slot)
{
#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	{
		const ETextureAtlasThreadId AtlasThreadId = GetCurrentTextureAtlasThreadId();
		check(AtlasThreadId != ETextureAtlasThreadId::Unknown);

		check((GSlateLoadingThreadId != 0) || (AtlasOwnerThread == AtlasThreadId));
	}
#endif

	const FIntRect SlotRect(Slot.X, Slot.Y, Slot.X + Slot.Width, Slot.Y + Slot.Height);
	check(SlotRect.Max.X <= (int32)AtlasWidth && SlotRect.Max.Y <= (int32)AtlasHeight);
	if (DirtyRegion.IsEmpty())
	{
		DirtyRegion = SlotRect;
	}
	else
	{
		DirtyRegion.Union(SlotRect);
	}

	bNeedsUpdate = true;
}

FIntRect FTextureAtlas::ConsumeDirtyRegion()
{
	const FIntRect Region = DirtyRegion;
	DirtyRegion = FIntRect();
	return Region;
}

void FTextureAtlas::InitAtlasData()
{
	LLM_SCOPE_BYTAG(UI_Texture);

	check(AtlasEmptySlotsMap.IsEmpty() && AtlasData.Num() == 0);

	const int32 MapSlotCount = GetFreeSlotSearchIndex(AtlasWidth, AtlasHeight) + 1;
	AtlasEmptySlotsMap.SetNumZeroed(MapSlotCount);
	AddFreeSlot(0, 0, AtlasWidth, AtlasHeight);

	AtlasData.Reserve(AtlasWidth * AtlasHeight * BytesPerPixel);
	AtlasData.AddZeroed(AtlasWidth * AtlasHeight * BytesPerPixel);

	// New data, so the first upload after this one covers the whole texture
	DirtyRegion = FIntRect(0, 0, AtlasWidth, AtlasHeight);

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	AtlasOwnerThread = GetCurrentTextureAtlasThreadId();
	check(AtlasOwnerThread != ETextureAtlasThreadId::Unknown);
#endif

	INC_MEMORY_STAT_BY(STAT_SlateTextureAtlasMemory, AtlasData.GetAllocatedSize());
}


void FTextureAtlas::CopyRow( const FCopyRowData& CopyRowData )
{
	const uint8* Data = CopyRowData.SrcData;
	uint8* Start = CopyRowData.DestData;
	const uint32 SourceWidth = CopyRowData.SrcTextureWidth;
	const uint32 DestWidth = CopyRowData.DestTextureWidth;
	const uint32 SrcRow = CopyRowData.SrcRow;
	const uint32 DestRow = CopyRowData.DestRow;
	// this can only be one or zero
	const uint32 Padding = GetPaddingAmount();

	const uint8* SourceDataAddr = &Data[(SrcRow * SourceWidth) * BytesPerPixel];
	uint8* DestDataAddr = &Start[(DestRow * DestWidth + Padding) * BytesPerPixel];
	FMemory::Memcpy(DestDataAddr, SourceDataAddr, SourceWidth * BytesPerPixel);

	if (Padding > 0)
	{ 
		uint8* DestPaddingPixelLeft = &Start[(DestRow * DestWidth) * BytesPerPixel];
		uint8* DestPaddingPixelRight = DestPaddingPixelLeft + ((CopyRowData.RowWidth - 1) * BytesPerPixel);
		if (PaddingStyle == ETextureAtlasPaddingStyle::DilateBorder)
		{
			const uint8* FirstPixel = SourceDataAddr; 
			const uint8* LastPixel = SourceDataAddr + ((SourceWidth - 1) * BytesPerPixel);
			FMemory::Memcpy(DestPaddingPixelLeft, FirstPixel, BytesPerPixel);
			FMemory::Memcpy(DestPaddingPixelRight, LastPixel, BytesPerPixel);
		}
		else
		{
			FMemory::Memzero(DestPaddingPixelLeft, BytesPerPixel);
			FMemory::Memzero(DestPaddingPixelRight, BytesPerPixel);
		}

	} 
}

void FTextureAtlas::ZeroRow( const FCopyRowData& CopyRowData )
{
	const uint32 SourceWidth = CopyRowData.SrcTextureWidth;
	const uint32 DestWidth = CopyRowData.DestTextureWidth;
	const uint32 DestRow = CopyRowData.DestRow;

	uint8* DestDataAddr = &CopyRowData.DestData[DestRow * DestWidth * BytesPerPixel];
	FMemory::Memzero(DestDataAddr, CopyRowData.RowWidth * BytesPerPixel);
}


void FTextureAtlas::CopyDataIntoSlot( const FAtlasedTextureSlot* SlotToCopyTo, const TArray<uint8>& Data )
{
	// Copy pixel data to the texture
	uint8* Start = &AtlasData[SlotToCopyTo->Y*AtlasWidth*BytesPerPixel + SlotToCopyTo->X*BytesPerPixel];
	
	// Account for same padding on each sides
	const uint32 Padding = GetPaddingAmount();
	const uint32 AllPadding = Padding*2;

	// Make sure the actual slot is not zero-area (otherwise padding could corrupt other images in the atlas)
	check(SlotToCopyTo->Width > AllPadding);
	check(SlotToCopyTo->Height > AllPadding);

	// The width of the source texture without padding (actual width)
	const uint32 SourceWidth = SlotToCopyTo->Width - AllPadding; 
	const uint32 SourceHeight = SlotToCopyTo->Height - AllPadding;

	FCopyRowData CopyRowData;
	CopyRowData.DestData = Start;
	CopyRowData.SrcData = Data.GetData();
	CopyRowData.DestTextureWidth = AtlasWidth;
	CopyRowData.SrcTextureWidth = SourceWidth;
	CopyRowData.RowWidth = SlotToCopyTo->Width;

	// Apply the padding for bilinear filtering. 
	// Not used if no padding (assumes sampling outside boundaries of the sub texture is not possible)
	if (Padding > 0)
	{
		// Copy first color row into padding.  
		CopyRowData.SrcRow = 0;
		CopyRowData.DestRow = 0;

		if (PaddingStyle == ETextureAtlasPaddingStyle::DilateBorder)
		{
			CopyRow(CopyRowData);
		}
		else
		{
			ZeroRow(CopyRowData);
		}
	}

	// Copy each row of the texture
	for (uint32 Row = Padding; Row < SlotToCopyTo->Height-Padding; ++Row)
	{
		CopyRowData.SrcRow = Row-Padding;
		CopyRowData.DestRow = Row;

		CopyRow(CopyRowData);
	}

	if (Padding > 0)
	{
		// Copy last color row into padding row for bilinear filtering
		CopyRowData.SrcRow = SourceHeight - 1;
		CopyRowData.DestRow = SlotToCopyTo->Height - Padding;

		if (PaddingStyle == ETextureAtlasPaddingStyle::DilateBorder)
		{
			CopyRow(CopyRowData);
		}
		else
		{
			ZeroRow(CopyRowData);
		}
	}
}

#if WITH_ATLAS_DEBUGGING
const FAtlasedTextureSlot* FTextureAtlas::GetSlotAtPosition(FIntPoint InPosition) const
{
	for (FAtlasedTextureSlot::TIterator SlotIt(AtlasUsedSlots); SlotIt; SlotIt++)
	{
		FAtlasedTextureSlot& CurSlot = *SlotIt;

		checkSlow(CurSlot.X <= (uint32)std::numeric_limits<int32>::max());
		checkSlow(CurSlot.Y <= (uint32)std::numeric_limits<int32>::max());
		checkSlow(CurSlot.X + CurSlot.Width <= (uint32)std::numeric_limits<int32>::max());
		checkSlow(CurSlot.Y + CurSlot.Height <= (uint32)std::numeric_limits<int32>::max());
		FIntRect CurSlotRect(FIntPoint((int32)CurSlot.X, (int32)CurSlot.Y), FIntPoint((int32)(CurSlot.X + CurSlot.Width), (int32)(CurSlot.Y + CurSlot.Height)));
		if (CurSlotRect.Contains(InPosition))
		{
			return &CurSlot;
		}
	}

	return nullptr;
}
#endif

const FAtlasedTextureSlot* FTextureAtlas::FindSlotForTexture(uint32 InWidth, uint32 InHeight)
{
	// Account for padding on both sides
	const uint8 Padding = GetPaddingAmount();
	const uint32 TotalPadding = Padding * 2;
	const uint32 PaddedWidth = InWidth + TotalPadding;
	const uint32 PaddedHeight = InHeight + TotalPadding;
	const int32 StartSearchIndex = GetFreeSlotSearchIndex(PaddedWidth, PaddedHeight);
	for (int32 SlotsIndex = StartSearchIndex; SlotsIndex < AtlasEmptySlotsMap.Num(); ++SlotsIndex)
	{
		FAtlasedTextureSlot* const AtlasEmptySlots = AtlasEmptySlotsMap[SlotsIndex];
		for (FAtlasedTextureSlot::TIterator SlotIt(AtlasEmptySlots); SlotIt; SlotIt++)
		{
			FAtlasedTextureSlot& CurSlot = *SlotIt;
			if (PaddedWidth <= CurSlot.Width && PaddedHeight <= CurSlot.Height)
			{
				// The width and height of the new child node(s)
				const uint32 RemainingWidth = CurSlot.Width - PaddedWidth;
				const uint32 RemainingHeight = CurSlot.Height - PaddedHeight;

				// New slots must have a minimum width/height, to avoid excessive slots i.e. excessive memory usage and iteration.
				// No glyphs seem to use slots this small, and cutting these slots out improves performance/memory-usage a fair bit
				const uint32 MinSlotDim = 2;

				// Split the remaining area around this slot into two children.
				if (RemainingHeight >= MinSlotDim || RemainingWidth >= MinSlotDim)
				{
					if (RemainingHeight <= RemainingWidth)
					{
						// Split vertically
						// - - - - - - - - -
						// |       |       |
						// |  Slot |       |
						// |       |       |
						// | - - - | Right |
						// |       |       |
						// |  Left |       |
						// |       |       |
						// - - - - - - - - -
						AddFreeSlot(CurSlot.X + PaddedWidth, CurSlot.Y, RemainingWidth, CurSlot.Height);
						if (RemainingHeight >= MinSlotDim)
						{
							AddFreeSlot(CurSlot.X, CurSlot.Y + PaddedHeight, PaddedWidth, RemainingHeight);
						}
					}
					else
					{
						// Split horizontally
						// - - - - - - - - -
						// |       |       |
						// |  Slot | Left  |
						// |       |       |
						// | - - - - - - - |
						// |               |
						// |     Right     |
						// |               |
						// - - - - - - - - -
						AddFreeSlot(CurSlot.X, CurSlot.Y + PaddedHeight, CurSlot.Width, RemainingHeight);
						if (RemainingWidth >= MinSlotDim)
						{
							AddFreeSlot(CurSlot.X + PaddedWidth, CurSlot.Y, RemainingWidth, PaddedHeight);
						}
					}
				}

				// Shrink and moved to used slot list
				CurSlot.Width = PaddedWidth;
				CurSlot.Height = PaddedHeight;
				CurSlot.Unlink();
				CurSlot.LinkHead(AtlasUsedSlots);

				++NumAllocatedSlots;

				return &CurSlot;
			}
		}
	}

	return nullptr;
}

int32 FTextureAtlas::GetNumAllocatedSlots() const
{
	return NumAllocatedSlots;
}

int32 FTextureAtlas::GetFreeSlotSearchIndex(uint32 InWidth, uint32 InHeight)
{
	// Currently only bucketing by width, but leaving this open to be extended
	return FMath::CeilLogTwo(InWidth);
}

void FTextureAtlas::AddFreeSlot(uint32 InX, uint32 InY, uint32 InWidth, uint32 InHeight)
{
	FAtlasedTextureSlot* NewSlot = new FAtlasedTextureSlot(InX, InY, InWidth, InHeight, GetPaddingAmount());
	const uint32 SlotIndex = GetFreeSlotSearchIndex(InWidth, InHeight);
	NewSlot->LinkHead(AtlasEmptySlotsMap[SlotIndex]);
} //-V773

FFlushableAtlasCache::FFlushableAtlasCache(const FAtlasFlushParams* InFlushParams)
	: FlushParams(InFlushParams)
	// No flush was requested yet: use a frame far in the past (not 0), so the first growth beyond the limit requests a flush
	// instead of being treated as a regrowth right after a flush, even during the first frames of the process.
	, FrameCounterLastFlushRequest(MAX_uint64 / 2)
{
	check(FlushParams);

	CurrentMaxGrayscaleAtlasPagesBeforeFlushRequest = FlushParams->InitialMaxAtlasPagesBeforeFlushRequest;
	CurrentMaxColorAtlasPagesBeforeFlushRequest = FlushParams->InitialMaxAtlasPagesBeforeFlushRequest;
	CurrentMaxMsdfAtlasPagesBeforeFlushRequest = FlushParams->InitialMaxAtlasPagesBeforeFlushRequest;
	CurrentMaxNonAtlasedTexturesBeforeFlushRequest = FlushParams->InitialMaxNonAtlasPagesBeforeFlushRequest;
}

void FFlushableAtlasCache::ResetFlushCounters()
{
	CurrentMaxGrayscaleAtlasPagesBeforeFlushRequest = FlushParams->InitialMaxAtlasPagesBeforeFlushRequest;
	CurrentMaxColorAtlasPagesBeforeFlushRequest = FlushParams->InitialMaxAtlasPagesBeforeFlushRequest;
	CurrentMaxMsdfAtlasPagesBeforeFlushRequest = FlushParams->InitialMaxAtlasPagesBeforeFlushRequest;
	CurrentMaxNonAtlasedTexturesBeforeFlushRequest = FlushParams->InitialMaxNonAtlasPagesBeforeFlushRequest;
	FrameCounterLastFlushRequest = GFrameCounter;
}

void FFlushableAtlasCache::UpdateFlushCounters(int32 NumGrayscale, int32 NumColor, int32 NumMsdf, int32 NumNonAtlased)
{
	bool bFlushRequested = false;
	bFlushRequested |= UpdateInternal(NumGrayscale, CurrentMaxGrayscaleAtlasPagesBeforeFlushRequest, FlushParams->InitialMaxAtlasPagesBeforeFlushRequest, FlushParams->GrowAtlasFrameWindow);
	bFlushRequested |= UpdateInternal(NumColor, CurrentMaxColorAtlasPagesBeforeFlushRequest, FlushParams->InitialMaxAtlasPagesBeforeFlushRequest, FlushParams->GrowAtlasFrameWindow);
	bFlushRequested |= UpdateInternal(NumMsdf, CurrentMaxMsdfAtlasPagesBeforeFlushRequest, FlushParams->InitialMaxAtlasPagesBeforeFlushRequest, FlushParams->GrowAtlasFrameWindow);
	bFlushRequested |= UpdateInternal(NumNonAtlased, CurrentMaxNonAtlasedTexturesBeforeFlushRequest, FlushParams->InitialMaxNonAtlasPagesBeforeFlushRequest, FlushParams->GrowNonAtlasFrameWindow);

	if (bFlushRequested)
	{
		ResetFlushCounters();
	}
}

bool FFlushableAtlasCache::UpdateInternal(int32 CurrentNum, int32& MaxNum, int32 InitialMax, int32 FrameWindowNum)
{
	const uint64 LastFlushRequestFrameDelta = GFrameCounter - FrameCounterLastFlushRequest;

	if (CurrentNum > MaxNum)
	{
		// The InitialMaxNonAtlasedTexturesBeforeFlushRequest may have changed since last flush,
		// so double check that we're below the current max or initial, if we're under it,
		// update the current to the initial.
		if (CurrentNum <= InitialMax)
		{
			MaxNum = InitialMax;
		}
		// If we grew back up to this number of non-atlased textures within the same or next frame of the previous flush request, then we likely legitimately have 
		// a lot of data cached. We should update CurrentMaxNonAtlasedTexturesBeforeFlushRequest to give us a bit more flexibility before the next flush request
		else if (LastFlushRequestFrameDelta <= FrameWindowNum)
		{
			MaxNum = CurrentNum;
			UE_LOGF(LogFontCore, Warning, "Setting the threshold to trigger a flush to %d non-atlased textures as there is a lot of font data being cached.", CurrentNum);
		}
		else
		{
			// We've grown beyond our current stable limit - try and request a flush
			RequestFlushCache(FString::Printf(TEXT("Large atlases out of space; %d/%d Textures; frames since last flush: %llu"), CurrentNum, MaxNum, LastFlushRequestFrameDelta));
			
			return true;
		}
	}

	return false;
}
