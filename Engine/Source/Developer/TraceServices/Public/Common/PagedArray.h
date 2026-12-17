// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "TraceServices/Containers/Allocators.h"
#include "Concepts/Arithmetic.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Math/Interval.h"
#include "Templates/Function.h"
#include "Templates/Less.h"
#include "Templates/Requires.h"

#include <type_traits>

#ifndef TRACESERVICES_PAGED_ARRAY_ITERATOR_V2
#define TRACESERVICES_PAGED_ARRAY_ITERATOR_V2 0 // enables a simpler implementation of TPagedArrayIterator, for debug purposes
#endif

#ifndef TRACESERVICES_PAGED_ARRAY_ITERATOR_DEBUG_ENABLED
#define TRACESERVICES_PAGED_ARRAY_ITERATOR_DEBUG_ENABLED 0
#endif

namespace TraceServices
{

template<typename ItemType>
struct TPagedArrayPage
{
	ItemType* Items = nullptr;
	uint64 Count = 0;
};

template<typename ItemType>
inline const ItemType* GetData(const TPagedArrayPage<ItemType>& Page)
{
	return Page.Items;
}

template<typename ItemType>
inline SIZE_T GetNum(const TPagedArrayPage<ItemType>& Page)
{
	return Page.Count;
}

template<typename ItemType>
inline const ItemType* GetFirstItem(const TPagedArrayPage<ItemType>& Page)
{
	return Page.Items;
}

template<typename ItemType>
inline const ItemType* GetLastItem(const TPagedArrayPage<ItemType>& Page)
{
	if (Page.Count)
	{
		return Page.Items + Page.Count - 1;
	}
	else
	{
		return nullptr;
	}
}

template<typename ItemType, typename PageType>
class TPagedArray;

#if !TRACESERVICES_PAGED_ARRAY_ITERATOR_V2

/**
 * Iterates the items of a TPagedArray, in both directions.
 *
 * An iterator that is not on an item is either at the end (after the last item) or before the first item.
 * In both cases it is not valid (operator bool), its current item is null and it compares equal to end().
 * Moving forward from the last item (or page) puts it at the end; moving forward again does nothing.
 * Moving backward from the first item (or page) puts it before the first item; moving backward again does nothing.
 * The iterator of an empty array is at the end.
 *
 * An iterator is not valid after items are added to the array (PushBack, EmplaceBack, PushBackUninitialized, Insert).
 * It keeps the last item of its page, so it would not see the items added to that page.
 */
template<typename ItemType, typename PageType>
class TPagedArrayIterator
{
public:
	TPagedArrayIterator()
	{
	}

	TPagedArrayIterator(const TPagedArray<ItemType, PageType>& InOuter, uint64 InItemIndex)
		: Outer(&InOuter)
	{
#if TRACESERVICES_PAGED_ARRAY_ITERATOR_DEBUG_ENABLED
		TotalItemCount = Outer->Num();
		TotalPageCount = Outer->PagesArray.Num();
#endif

		SetPositionInternal(InItemIndex);
		DebugCheckState();
	}

	//////////////////////////////////////////////////
	// Page Iterator

	uint64 GetCurrentPageIndex() const
	{
		return CurrentPageIndex;
	}

	const PageType* GetCurrentPage() const
	{
		return Outer->FirstPage + CurrentPageIndex;
	}

	const PageType* SetCurrentPage(uint64 PageIndex)
	{
		DebugCheckState();
		uint64 ItemIndex = PageIndex * Outer->PageSize;
		if (ItemIndex >= Outer->Num()) // end()
		{
			ItemIndex = Outer->Num();
			CurrentPageIndex = Outer->PagesArray.Num();
			CurrentPageFirstItem = nullptr;
			CurrentPageLastItem = nullptr;
			CurrentItemIndex = ItemIndex;
			CurrentItem = nullptr;
			DebugCheckState();
			return nullptr;
		}
		else
		{
			check(PageIndex < Outer->PagesArray.Num());
			CurrentPageIndex = PageIndex;
			OnCurrentPageChanged();
			CurrentItemIndex = ItemIndex;
			PageType* CurrentPage = Outer->FirstPage + CurrentPageIndex;
			check(CurrentPage->Count > 0);
			CurrentItem = CurrentPage->Items;
			DebugCheckState();
			return CurrentPage;
		}
	}

	/**
	 * Moves to the last item of the previous page; from the end, to the last item of the last page.
	 * @returns The page, or null if there is no such page.
	 */
	const PageType* PrevPage()
	{
		DebugCheckState();
		// At the end the page index is the number of pages, so the previous page is the last one.
		if (CurrentPageIndex == 0)
		{
			// On the first page or before the first item (also the end of an empty array).
			CurrentItem = nullptr;
			CurrentPageFirstItem = nullptr;
			CurrentPageLastItem = nullptr;
			CurrentItemIndex = Outer->Num();
			DebugCheckState();
			return nullptr;
		}
		--CurrentPageIndex;
		OnCurrentPageChanged();
		CurrentItemIndex = CurrentPageIndex * Outer->PageSize + (CurrentPageLastItem - CurrentPageFirstItem);
		CurrentItem = CurrentPageLastItem;
		DebugCheckState();
		return GetCurrentPage();
	}

	/**
	 * Moves to the first item of the next page; from before the first item, to the first item of the first page.
	 * @returns The page, or null if there is no such page.
	 */
	const PageType* NextPage()
	{
		DebugCheckState();
		// An iterator that is not on an item is before the first item (page index 0), so the next page is the first one,
		// or at the end (the page index is the number of pages).
		const uint64 NextPageIndex = CurrentItem ? CurrentPageIndex + 1 : CurrentPageIndex;
		if (NextPageIndex >= static_cast<uint64>(Outer->PagesArray.Num()))
		{
			CurrentPageIndex = Outer->PagesArray.Num();
			CurrentItem = nullptr;
			CurrentPageFirstItem = nullptr;
			CurrentPageLastItem = nullptr;
			CurrentItemIndex = Outer->Num();
			DebugCheckState();
			return nullptr;
		}
		CurrentPageIndex = NextPageIndex;
		OnCurrentPageChanged();
		CurrentItemIndex = CurrentPageIndex * Outer->PageSize;
		CurrentItem = CurrentPageFirstItem;
		DebugCheckState();
		return GetCurrentPage();
	}

	//////////////////////////////////////////////////
	// Item Iterator

	uint64 GetCurrentItemIndex() const
	{
		return CurrentItemIndex;
	}

	const ItemType* GetCurrentItem() const
	{
		return CurrentItem;
	}

	const ItemType* SetPosition(uint64 InItemIndex)
	{
		DebugCheckState();
		SetPositionInternal(InItemIndex);
		DebugCheckState();
		return CurrentItem;
	}

	/**
	 * Moves to the previous item; from the end, to the last item.
	 * @returns The item, or null if there is no such item.
	 */
	const ItemType* PrevItem()
	{
		if (CurrentItem == CurrentPageFirstItem)
		{
			// On the first item of a page, or not on an item.
			if (!PrevPage())
			{
				return nullptr;
			}
			else
			{
				return CurrentItem;
			}
		}
		DebugCheckState();
		--CurrentItemIndex;
		--CurrentItem;
		DebugCheckState();
		return CurrentItem;
	}

	/**
	 * Moves to the next item; from before the first item, to the first item.
	 * @returns The item, or null if there is no such item.
	 */
	const ItemType* NextItem()
	{
		if (CurrentItem == CurrentPageLastItem)
		{
			// On the last item of a page, or not on an item.
			if (!NextPage())
			{
				return nullptr;
			}
			else
			{
				return CurrentItem;
			}
		}
		DebugCheckState();
		++CurrentItemIndex;
		++CurrentItem;
		DebugCheckState();
		return CurrentItem;
	}

	//////////////////////////////////////////////////
	// operators

	const ItemType& operator*() const
	{
		return *CurrentItem;
	}

	const ItemType* operator->() const
	{
		return CurrentItem;
	}

	explicit operator bool() const
	{
		return CurrentItem != nullptr;
	}

	TPagedArrayIterator& operator++()
	{
		NextItem();
		return *this;
	}

	TPagedArrayIterator operator++(int)
	{
		TPagedArrayIterator Tmp(*this);
		NextItem();
		return Tmp;
	}

	TPagedArrayIterator& operator--()
	{
		PrevItem();
		return *this;
	}

	TPagedArrayIterator operator--(int)
	{
		TPagedArrayIterator Tmp(*this);
		PrevItem();
		return Tmp;
	}

private:
	void OnCurrentPageChanged()
	{
		PageType* CurrentPage = Outer->FirstPage + CurrentPageIndex;
		CurrentPageFirstItem = CurrentPage->Items;
		if (CurrentPage->Items)
		{
			CurrentPageLastItem = CurrentPage->Items + CurrentPage->Count - 1;
		}
		else
		{
			CurrentPageLastItem = nullptr;
		}
	}

	void SetPositionInternal(uint64 InItemIndex)
	{
		CurrentPageIndex = InItemIndex / Outer->PageSize;
		CurrentItemIndex = InItemIndex;

		if (InItemIndex == Outer->Num()) // end()
		{
			CurrentPageIndex = Outer->PagesArray.Num();
			CurrentPageFirstItem = nullptr;
			CurrentPageLastItem = nullptr;
			CurrentItem = nullptr;
		}
		else
		{
			check(InItemIndex < Outer->Num());
			check(CurrentPageIndex < Outer->PagesArray.Num());
			OnCurrentPageChanged();

			PageType* CurrentPage = Outer->FirstPage + CurrentPageIndex;
			uint64 ItemIndexInPage = InItemIndex % Outer->PageSize;
			check(ItemIndexInPage < CurrentPage->Count);
			CurrentItem = CurrentPage->Items + ItemIndexInPage;
		}
	}

	FORCEINLINE friend bool operator!=(const TPagedArrayIterator& Lhs, const TPagedArrayIterator& Rhs)
	{
		checkSlow(Lhs.Outer == Rhs.Outer); // Needs to be iterators of the same array
		return Lhs.CurrentItemIndex != Rhs.CurrentItemIndex;
	}

#if TRACESERVICES_PAGED_ARRAY_ITERATOR_DEBUG_ENABLED
	void DebugCheckState()
	{
		if (Outer)
		{
			check(TotalPageCount == Outer->PagesArray.Num());
			check(TotalItemCount == Outer->Num());

			if (CurrentItemIndex == TotalItemCount) // end()
			{
				check(CurrentItem == nullptr);

				// The end, or before the first item.
				check(CurrentPageIndex == TotalPageCount || CurrentPageIndex == 0);
				check(CurrentPageFirstItem == nullptr);
				check(CurrentPageLastItem == nullptr);
			}
			else
			{
				check(CurrentItemIndex < TotalItemCount);
				check(CurrentItem != nullptr);

				check(CurrentPageIndex < TotalPageCount);
				PageType* CurrentPage = Outer->FirstPage + CurrentPageIndex;
				check(CurrentPage->Count > 0);

				uint64 ItemIndexInPage = CurrentItemIndex % Outer->PageSize;
				check(ItemIndexInPage < CurrentPage->Count);

				check(CurrentPageFirstItem == CurrentPage->Items);
				check(CurrentPageLastItem == CurrentPage->Items + CurrentPage->Count - 1);
				check(CurrentItem == CurrentPage->Items + ItemIndexInPage);
			}
		}
		else
		{
			check(TotalPageCount == 0);
			check(TotalItemCount == 0);

			check(CurrentPageIndex == 0);
			check(CurrentPageFirstItem == nullptr);
			check(CurrentPageLastItem == nullptr);
			check(CurrentItemIndex == 0);
			check(CurrentItem == nullptr);
		}
	}
#else
	void DebugCheckState()
	{
	}
#endif

private:
	const TPagedArray<ItemType, PageType>* Outer = nullptr;
	// The index of the current page. An end iterator has the number of pages here; an iterator before the first item has 0.
	uint64 CurrentPageIndex = 0;
	const ItemType* CurrentPageFirstItem = nullptr;
	const ItemType* CurrentPageLastItem = nullptr;
	uint64 CurrentItemIndex = 0;
	const ItemType* CurrentItem = nullptr;
#if TRACESERVICES_PAGED_ARRAY_ITERATOR_DEBUG_ENABLED
	uint64 TotalPageCount = 0;
	uint64 TotalItemCount = 0;
#endif
};

#else // TRACESERVICES_PAGED_ARRAY_ITERATOR_V2

/**
 * A simpler implementation of the iterator, for debug purposes.
 * It keeps only the index of the current item and looks up the page and the item on each call.
 * It moves and reports its position like the default implementation.
 * As with the default implementation, an iterator is not valid after items are added to the array.
 */
template<typename ItemType, typename PageType>
class TPagedArrayIterator
{
public:
	TPagedArrayIterator()
	{
	}

	TPagedArrayIterator(const TPagedArray<ItemType, PageType>& InOuter, uint64 InItemIndex)
		: Outer(&InOuter)
	{
		SetPositionInternal(InItemIndex);
	}

	//////////////////////////////////////////////////
	// Page Iterator

	uint64 GetCurrentPageIndex() const
	{
		if (IsOnItem())
		{
			return CurrentItemIndex / Outer->PageSize;
		}
		return bIsBeforeFirst ? 0 : Outer->NumPages();
	}

	const PageType* GetCurrentPage() const
	{
		return Outer->FirstPage + GetCurrentPageIndex();
	}

	const PageType* SetCurrentPage(uint64 PageIndex)
	{
		const uint64 ItemIndex = PageIndex * Outer->PageSize;
		if (ItemIndex >= Outer->Num()) // end()
		{
			SetPositionInternal(Outer->Num());
			return nullptr;
		}
		SetPositionInternal(ItemIndex);
		return GetCurrentPage();
	}

	/**
	 * Moves to the last item of the previous page; from the end, to the last item of the last page.
	 * @returns The page, or null if there is no such page.
	 */
	const PageType* PrevPage()
	{
		const uint64 PageIndex = GetCurrentPageIndex();
		if (PageIndex == 0)
		{
			// On the first page or before the first item (also the end of an empty array).
			CurrentItemIndex = Outer->Num();
			bIsBeforeFirst = true;
			return nullptr;
		}
		const PageType* Page = Outer->FirstPage + (PageIndex - 1);
		SetPositionInternal((PageIndex - 1) * Outer->PageSize + Page->Count - 1);
		return Page;
	}

	/**
	 * Moves to the first item of the next page; from before the first item, to the first item of the first page.
	 * @returns The page, or null if there is no such page.
	 */
	const PageType* NextPage()
	{
		// An iterator that is not on an item has the page index 0 before the first item and the number of pages at the end.
		const uint64 PageIndex = GetCurrentPageIndex();
		return SetCurrentPage(IsOnItem() ? PageIndex + 1 : PageIndex);
	}

	//////////////////////////////////////////////////
	// Item Iterator

	uint64 GetCurrentItemIndex() const
	{
		return CurrentItemIndex;
	}

	const ItemType* GetCurrentItem() const
	{
		return IsOnItem() ? &(*Outer)[CurrentItemIndex] : nullptr;
	}

	const ItemType* SetPosition(uint64 InItemIndex)
	{
		SetPositionInternal(InItemIndex);
		return GetCurrentItem();
	}

	/**
	 * Moves to the previous item; from the end, to the last item.
	 * @returns The item, or null if there is no such item.
	 */
	const ItemType* PrevItem()
	{
		if (bIsBeforeFirst || CurrentItemIndex == 0)
		{
			// On the first item or before it (also the end of an empty array).
			CurrentItemIndex = Outer->Num();
			bIsBeforeFirst = true;
			return nullptr;
		}
		--CurrentItemIndex;
		return GetCurrentItem();
	}

	/**
	 * Moves to the next item; from before the first item, to the first item.
	 * @returns The item, or null if there is no such item.
	 */
	const ItemType* NextItem()
	{
		if (bIsBeforeFirst)
		{
			SetPositionInternal(0);
		}
		else if (IsOnItem())
		{
			++CurrentItemIndex;
		}
		return GetCurrentItem();
	}

	//////////////////////////////////////////////////
	// operators

	const ItemType& operator*() const
	{
		return (*Outer)[CurrentItemIndex];
	}

	const ItemType* operator->() const
	{
		return GetCurrentItem();
	}

	explicit operator bool() const
	{
		return IsOnItem();
	}

	TPagedArrayIterator& operator++()
	{
		NextItem();
		return *this;
	}

	TPagedArrayIterator operator++(int)
	{
		TPagedArrayIterator Tmp(*this);
		NextItem();
		return Tmp;
	}

	TPagedArrayIterator& operator--()
	{
		PrevItem();
		return *this;
	}

	TPagedArrayIterator operator--(int)
	{
		TPagedArrayIterator Tmp(*this);
		PrevItem();
		return Tmp;
	}

private:
	bool IsOnItem() const
	{
		// A default constructed iterator has no array and is not on an item.
		return Outer && !bIsBeforeFirst && CurrentItemIndex < Outer->Num();
	}

	void SetPositionInternal(uint64 InItemIndex)
	{
		check(InItemIndex <= Outer->Num());
		CurrentItemIndex = InItemIndex;
		bIsBeforeFirst = false;
	}

	FORCEINLINE friend bool operator!=(const TPagedArrayIterator& Lhs, const TPagedArrayIterator& Rhs)
	{
		checkSlow(Lhs.Outer == Rhs.Outer); // Needs to be iterators of the same array
		return Lhs.CurrentItemIndex != Rhs.CurrentItemIndex;
	}

	const TPagedArray<ItemType, PageType>* Outer = nullptr;
	// The index of the current item. An iterator that is not on an item has the number of items here.
	uint64 CurrentItemIndex = 0;
	// True when the iterator moved back from the first item and is now before it.
	bool bIsBeforeFirst = false;
};

#endif // TRACESERVICES_PAGED_ARRAY_ITERATOR_V2

template<typename InItemType, typename InPageType = TPagedArrayPage<InItemType>>
class TPagedArray
{
public:
	typedef InItemType ItemType;
	typedef InPageType PageType;
	typedef TPagedArrayIterator<InItemType, InPageType> TIterator;

	TPagedArray(ILinearAllocator& InAllocator, uint64 InPageSize)
		: Allocator(InAllocator)
		, PageSize(InPageSize)
	{
		check(InPageSize > 0);
	}

	// A copy would share the pages of its source and destroy the items a second time.
	TPagedArray(const TPagedArray&) = delete;
	TPagedArray& operator=(const TPagedArray&) = delete;

	// Takes over the pages of the other array and leaves it empty.
	TPagedArray(TPagedArray&& Other)
		: Allocator(Other.Allocator)
		, PagesArray(MoveTemp(Other.PagesArray))
		, PageSize(Other.PageSize)
		, TotalItemCount(Other.TotalItemCount)
	{
		if (PagesArray.Num() > 0)
		{
			FirstPage = PagesArray.GetData();
			LastPage = &PagesArray.Last();
		}
		Other.FirstPage = nullptr;
		Other.LastPage = nullptr;
		Other.TotalItemCount = 0;
	}

	~TPagedArray()
	{
		for (PageType& Page : PagesArray)
		{
			ItemType* PageEnd = Page.Items + Page.Count;
			for (ItemType* Item = Page.Items; Item != PageEnd; ++Item)
			{
				Item->~ItemType();
			}
		}
	}

	uint64 Num() const
	{
		return TotalItemCount;
	}

	uint64 GetPageSize() const
	{
		return PageSize;
	}

	uint64 NumPages() const
	{
		return PagesArray.Num();
	}

	/**
	 * Adds the memory of one more item at the end and returns it. The item is not constructed.
	 * The caller must construct an item in that memory before anything else uses the array.
	 */
	ItemType* PushBackUninitialized()
	{
		if (!LastPage || LastPage->Count == PageSize)
		{
			LastPage = &PagesArray.AddDefaulted_GetRef();
			FirstPage = PagesArray.GetData();
			LastPage->Items = reinterpret_cast<ItemType*>(Allocator.Allocate(PageSize * sizeof(ItemType)));
		}
		++TotalItemCount;
		return LastPage->Items + LastPage->Count++;
	}

	ItemType& PushBack()
	{
		return *new (PushBackUninitialized()) ItemType();
	}

	template <typename... ArgsType>
	ItemType& EmplaceBack(ArgsType&&... Args)
	{
		return *new (PushBackUninitialized()) ItemType(Forward<ArgsType>(Args)...);
	}

	/**
	 * Inserts a default constructed item at the given index. The items from that index on move one position up.
	 * An index past the last item adds the item at the end.
	 * The items are moved as raw memory, as TArray does.
	 */
	ItemType& Insert(uint64 Index)
	{
		if (Index >= TotalItemCount)
		{
			return PushBack();
		}
		// Make room at the end. The last item is moved into it.
		PushBackUninitialized();
		uint64 PageIndex = Index / PageSize;
		uint64 PageItemIndex = Index % PageSize;
		// The casts to void* say that moving the items as raw memory is intended, also for an item type that is not trivially copyable.
		for (uint64 CurrentPageIndex = PagesArray.Num() - 1; CurrentPageIndex > PageIndex; --CurrentPageIndex)
		{
			PageType* CurrentPage = FirstPage + CurrentPageIndex;
			memmove(static_cast<void*>(CurrentPage->Items + 1), CurrentPage->Items, sizeof(ItemType) * (CurrentPage->Count - 1));
			PageType* PrevPage = CurrentPage - 1;
			memcpy(static_cast<void*>(CurrentPage->Items), PrevPage->Items + PrevPage->Count - 1, sizeof(ItemType));
		}
		PageType* Page = FirstPage + PageIndex;
		memmove(static_cast<void*>(Page->Items + PageItemIndex + 1), Page->Items + PageItemIndex, sizeof(ItemType) * (Page->Count - PageItemIndex - 1));
		// The item that was at this index is now one position up. Its old place gets a new item.
		return *new (Page->Items + PageItemIndex) ItemType();
	}

	PageType* GetLastPage()
	{
		return LastPage;
	}

	const PageType* GetLastPage() const
	{
		return LastPage;
	}

	PageType* GetPage(uint64 PageIndex)
	{
		checkSlow(PageIndex < NumPages());
		return FirstPage + PageIndex;
	}

	const PageType* GetPage(uint64 PageIndex) const
	{
		checkSlow(PageIndex < NumPages());
		return FirstPage + PageIndex;
	}

	PageType* GetItemPage(uint64 ItemIndex)
	{
		checkSlow(ItemIndex < TotalItemCount);
		uint64 PageIndex = ItemIndex / PageSize;
		return FirstPage + PageIndex;
	}

	const PageType* GetItemPage(uint64 ItemIndex) const
	{
		checkSlow(ItemIndex < TotalItemCount);
		uint64 PageIndex = ItemIndex / PageSize;
		return FirstPage + PageIndex;
	}

	TIterator GetIterator() const
	{
		return TIterator(*this, 0);
	}

	TIterator GetIteratorFromPage(uint64 PageIndex) const
	{
		return TIterator(*this, PageIndex * PageSize);
	}

	TIterator GetIteratorFromItem(uint64 ItemIndex) const
	{
		return TIterator(*this, ItemIndex);
	}

	const PageType* GetPages() const
	{
		return FirstPage;
	}

	ItemType& operator[](uint64 Index)
	{
		checkSlow(Index < TotalItemCount);
		uint64 PageIndex = Index / PageSize;
		uint64 IndexInPage = Index % PageSize;
		PageType* Page = FirstPage + PageIndex;
		ItemType* Item = Page->Items + IndexInPage;
		return *Item;
	}

	const ItemType& operator[](uint64 Index) const
	{
		return const_cast<TPagedArray&>(*this)[Index];
	}

	ItemType& First()
	{
		checkSlow(TotalItemCount > 0);
		ItemType* Item = FirstPage->Items;
		return *Item;
	}

	const ItemType& First() const
	{
		checkSlow(TotalItemCount > 0);
		const ItemType* Item = FirstPage->Items;
		return *Item;
	}

	ItemType& Last()
	{
		checkSlow(TotalItemCount > 0);
		ItemType* Item = LastPage->Items + LastPage->Count - 1;
		return *Item;
	}

	const ItemType& Last() const
	{
		checkSlow(TotalItemCount > 0);
		const ItemType* Item = LastPage->Items + LastPage->Count - 1;
		return *Item;
	}

	FORCEINLINE TIterator begin() { return TIterator(*this, 0); }
	FORCEINLINE TIterator begin() const { return TIterator(*this, 0); }
	FORCEINLINE TIterator end() { return TIterator(*this, TotalItemCount); }
	FORCEINLINE TIterator end() const { return TIterator(*this, TotalItemCount); }

private:
	template<typename ItemType, typename PageType>
	friend class TPagedArrayIterator;

	ILinearAllocator& Allocator;
	TArray<PageType> PagesArray;
	PageType* FirstPage = nullptr;
	PageType* LastPage = nullptr;
	uint64 PageSize;
	uint64 TotalItemCount = 0;
};

template<typename ItemType, typename PageType>
inline const PageType* GetData(const TPagedArray<ItemType, PageType>& PagedArray)
{
	return PagedArray.GetPages();
}

template<typename ItemType, typename PageType>
inline SIZE_T GetNum(const TPagedArray<ItemType, PageType>& PagedArray)
{
	return PagedArray.NumPages();
}

/**
 * Use binary search to find the first and last element inside a TPagedArray that overlaps a given input interval.
 * This requires the elements in the array to be sorted by the value returned from the Projection.
 * Example usage for Timeline events would require a projection that returns Item.StartTime and the resulting range.Min
 * will point to the last element where Item.End > StartTime and range.Max to the last element where
 * Item.StartTime < EndTime.
 */
template<typename ItemType, typename PageType>
FInt32Interval GetElementRangeOverlappingGivenRange(const TPagedArray<ItemType, PageType>& PagedArray,
	double StartTime, double EndTime,
	TFunctionRef<double(const ItemType&)> ItemStartProjection,
	TFunctionRef<double(const ItemType&)> ItemEndProjection)
{
	FInt32Interval Result = { -1, -1 };
	check(EndTime >= StartTime);

	const PageType* PageData = PagedArray.GetPages();
	if (!PageData)
	{
		return Result;
	}

	const int32 NumPoints = static_cast<int32>(PagedArray.Num());
	const int32 NumPages = static_cast<int32>(PagedArray.NumPages());
	const int32 PageSize = static_cast<int32>(PagedArray.GetPageSize());

	if (ItemStartProjection(PagedArray.First()) > EndTime || ItemEndProjection(PagedArray.Last()) <= StartTime)
	{
		return Result;
	}

	TArrayView<const PageType, int32> Pages = MakeArrayView(PageData, NumPages);

	// find the page before the first page that's already inside the range (thus -1)
	int32 StartPageIndex = Algo::UpperBoundBy(Pages, StartTime,
		[&ItemEndProjection](const PageType& Page) { return ItemEndProjection(Page.Items[0]); });
	StartPageIndex -= 1;

	if (StartPageIndex < 0)
	{
		Result.Min = 0;
		StartPageIndex = 0;
	}
	else
	{
		// if we went past the end with StartPageIndex we still have to search the last page
		const PageType& Page = PageData[StartPageIndex];
		TArrayView<ItemType, int32> PageValues(Page.Items, static_cast<int32>(Page.Count));
		const int32 Index = Algo::UpperBoundBy(PageValues, StartTime, ItemEndProjection);
		check(Index >= 0);
		// Index may point past the end of the page, but the first item in the next page could be valid
		// as long as we're not in the last page
		if (Index >= Page.Count && StartPageIndex + 1 == NumPages)
		{
			return Result;
		}

		Result.Min = StartPageIndex * PageSize + Index;
		check(Index <= NumPoints);
	}

	TArrayView<const PageType, int32> RemainingPages = MakeArrayView(&PageData[StartPageIndex], NumPages - StartPageIndex);

	int32 EndPageIndex = Algo::UpperBoundBy(RemainingPages, EndTime,
		[&ItemStartProjection](const PageType& Page) { return ItemStartProjection(Page.Items[0]); });
	// EndPageIndex needs to be remapped back to the full page range
	EndPageIndex += StartPageIndex;

	// past the end means we still have to search the last page, so no early out here
	check(EndPageIndex > 0);
	// find the page before the first page that outside the range (thus -1)
	EndPageIndex -= 1;

	{
		const PageType& Page = PageData[EndPageIndex];
		TArrayView<ItemType, int32> PageValues(Page.Items, static_cast<int32>(Page.Count));
		int32 Index = Algo::UpperBoundBy(PageValues, EndTime, ItemStartProjection);
		check(Index >= 0);
		// Index may point past the end of the page, that means include last element in result
		if (Index >= PageValues.Num())
		{
			Index = PageValues.Num() - 1;
		}
		else
		{
			Index -= 1;
		}
		Result.Max = EndPageIndex * PageSize + Index;
	}

	return Result;
}

namespace PagedArrayAlgoImpl
{

/**
 * Performs binary search, resulting in position of the first element with projected value >= Value.
 *
 * @param PagedArray The paged array to search through; must be already sorted by SortPredicate.
 * @param Value The value to look for
 * @param Projection The functor or data member pointer; called via Invoke to compare to Value.
 * @param SortPredicate The predicate for sort comparison; defaults to <.
 *
 * @returns The position of the first element with projected value >= Value; may be == Num.
 */
template<typename SizeType, typename ItemType, typename PageType, typename ValueType, typename ProjectionType, typename SortPredicateType = TLess<>>
FORCEINLINE SizeType LowerBoundInternal(const TPagedArray<ItemType, PageType>& PagedArray, const ValueType& Value, ProjectionType Projection, SortPredicateType SortPredicate)
{
	TArrayView<const PageType, int32> Pages = MakeArrayView(PagedArray.GetPages(), (int32)PagedArray.NumPages());

	// Find the first page with projected value of the first item >= searched Value.
	int32 PageIndex = Algo::LowerBoundBy(Pages, Value, [&Projection](const PageType& Page) { return Invoke(Projection, Page.Items[0]); }, SortPredicate);
	if (PageIndex == 0)
	{
		return 0;
	}

	// The first item of the previous page has a projected value < searched Value, so the searched position is in that page or right after it.
	const PageType& Page = Pages[PageIndex - 1];
	TArrayView<const ItemType, int32> PageItems(Page.Items, static_cast<int32>(Page.Count));

	// In the last page the searched position is often after the last item (items are added in order), so that item is checked first.
	if (PageIndex == Pages.Num() && SortPredicate(Invoke(Projection, PageItems.Last()), Value))
	{
		return PagedArray.Num();
	}

	const int32 PageItemIndex = Algo::LowerBoundBy(PageItems, Value, Projection, SortPredicate);
	return (PageIndex - 1) * PagedArray.GetPageSize() + PageItemIndex;
}

/**
 * Performs binary search, resulting in position of the first element with projected value > Value.
 *
 * @param PagedArray The paged array to search through; must be already sorted by SortPredicate.
 * @param Value The value to look for
 * @param Projection The functor or data member pointer; called via Invoke to compare to Value.
 * @param SortPredicate The predicate for sort comparison; defaults to <.
 *
 * @returns The position of the first element with projected value > Value; may be == Num.
 */
template<typename SizeType, typename ItemType, typename PageType, typename ValueType, typename ProjectionType, typename SortPredicateType = TLess<>>
FORCEINLINE SizeType UpperBoundInternal(const TPagedArray<ItemType, PageType>& PagedArray, const ValueType& Value, ProjectionType Projection, SortPredicateType SortPredicate)
{
	TArrayView<const PageType, int32> Pages = MakeArrayView(PagedArray.GetPages(), (int32)PagedArray.NumPages());

	// Find the first page with projected value of the first item > searched Value.
	int32 PageIndex = Algo::UpperBoundBy(Pages, Value, [&Projection](const PageType& Page) { return Invoke(Projection, Page.Items[0]); }, SortPredicate);
	if (PageIndex == 0)
	{
		return 0;
	}

	// The first item of the previous page has a projected value <= searched Value, so the searched position is in that page or right after it.
	const PageType& Page = Pages[PageIndex - 1];
	TArrayView<const ItemType, int32> PageItems(Page.Items, static_cast<int32>(Page.Count));

	// In the last page the searched position is often after the last item (items are added in order), so that item is checked first.
	if (PageIndex == Pages.Num() && !SortPredicate(Value, Invoke(Projection, PageItems.Last())))
	{
		return PagedArray.Num();
	}

	const int32 PageItemIndex = Algo::UpperBoundBy(PageItems, Value, Projection, SortPredicate);
	return (PageIndex - 1) * PagedArray.GetPageSize() + PageItemIndex;
}

/**
 * Returns the distance between two values: the smaller value is subtracted from the larger one.
 * Integer values are subtracted as unsigned values and the distance has the unsigned type.
 * So the distance is also correct for unsigned types and for signed values that are further apart than the largest value of their type.
 */
template<typename ValueTypeA, typename ValueTypeB>
FORCEINLINE auto GetDistance(const ValueTypeA& A, const ValueTypeB& B)
{
	using CommonType = std::common_type_t<ValueTypeA, ValueTypeB>;
	if constexpr (std::is_integral_v<CommonType>)
	{
		using UnsignedType = std::make_unsigned_t<CommonType>;
		const UnsignedType UnsignedA = static_cast<UnsignedType>(A);
		const UnsignedType UnsignedB = static_cast<UnsignedType>(B);
		return static_cast<UnsignedType>(A < B ? UnsignedB - UnsignedA : UnsignedA - UnsignedB);
	}
	else
	{
		return A < B ? B - A : A - B;
	}
}

/**
 * Performs binary search, resulting in position of the first element with projected value closest to Value.
 *
 * @param PagedArray The paged array to search through; must be already sorted by SortPredicate.
 * @param Value The value to look for
 * @param Projection The functor or data member pointer; called via Invoke to compare to Value.
 * @param SortPredicate The predicate for sort comparison; defaults to <.
 *
 * @returns The position of the first element with projected value closest to Value; == 0 if Num == 0, otherwise is a value in range [0 .. Num-1].
 */
template<typename SizeType, typename ItemType, typename PageType, UE::CArithmetic ValueType, typename ProjectionType, typename SortPredicateType = TLess<>>
FORCEINLINE SizeType BinarySearchClosestInternal(const TPagedArray<ItemType, PageType>& PagedArray, ValueType Value, ProjectionType Projection, SortPredicateType SortPredicate)
{
	if (PagedArray.Num() <= 1)
	{
		return 0;
	}

	// Find the first item with projected value >= searched Value (the upper item).
	const SizeType UpperIndex = LowerBoundInternal<SizeType>(PagedArray, Value, Projection, SortPredicate);
	if (UpperIndex == 0)
	{
		return 0;
	}

	// The item before it (the lower item) is the last one with projected value < searched Value.
	// The closest item is one of these two. The lower item is chosen when both are equally close.
	const auto LowerValue = Invoke(Projection, PagedArray[UpperIndex - 1]);
	if (UpperIndex < PagedArray.Num())
	{
		// An upper item with a projected value equal to the searched Value is the closest one.
		// This is checked without a distance: the distance between two infinite values is not a number.
		const auto UpperValue = Invoke(Projection, PagedArray[UpperIndex]);
		if (!SortPredicate(Value, UpperValue) || GetDistance(LowerValue, Value) > GetDistance(UpperValue, Value))
		{
			return UpperIndex;
		}
	}

	// The lower item is the closest one. Find the first item with the same projected value.
	return LowerBoundInternal<SizeType>(PagedArray, LowerValue, Projection, SortPredicate);
}

} // namespace PagedArrayAlgoImpl

namespace PagedArrayAlgo
{

/**
 * Performs binary search, resulting in position of the first element >= Value.
 *
 * @param PagedArray The paged array to search through; must be already sorted by SortPredicate.
 * @param Value The value to look for
 * @param SortPredicate Predicate for sort comparison; defaults to <.
 *
 * @returns Position of the first element >= Value; may be == Num.
 */
template <typename ItemType, typename PageType, typename SortPredicateType>
FORCEINLINE auto LowerBound(const TPagedArray<ItemType, PageType>& PagedArray, const ItemType& Value, SortPredicateType SortPredicate) -> decltype(GetNum(PagedArray))
{
	using SizeType = decltype(GetNum(PagedArray));
	return PagedArrayAlgoImpl::LowerBoundInternal<SizeType>(PagedArray, Value, FIdentityFunctor(), SortPredicate);
}
template <typename ItemType, typename PageType>
FORCEINLINE auto LowerBound(const TPagedArray<ItemType, PageType>& PagedArray, const ItemType& Value) -> decltype(GetNum(PagedArray))
{
	using SizeType = decltype(GetNum(PagedArray));
	return PagedArrayAlgoImpl::LowerBoundInternal<SizeType>(PagedArray, Value, FIdentityFunctor(), TLess<>());
}

/**
 * Performs binary search, resulting in position of the first element with projected value >= Value.
 *
 * @param PagedArray The paged array to search through, must be already sorted by SortPredicate.
 * @param Value The value to look for
 * @param Projection Functor or data member pointer; called via Invoke to compare to Value.
 * @param SortPredicate Predicate for sort comparison; defaults to <.
 *
 * @returns Position of the first element with projected value >= Value; may be == Num.
 */
template <typename ItemType, typename PageType, typename ValueType, typename ProjectionType, typename SortPredicateType>
FORCEINLINE auto LowerBoundBy(const TPagedArray<ItemType, PageType>& PagedArray, const ValueType& Value, ProjectionType Projection, SortPredicateType SortPredicate) -> decltype(GetNum(PagedArray))
{
	using SizeType = decltype(GetNum(PagedArray));
	return PagedArrayAlgoImpl::LowerBoundInternal<SizeType>(PagedArray, Value, Projection, SortPredicate);
}
template <typename ItemType, typename PageType, typename ValueType, typename ProjectionType>
FORCEINLINE auto LowerBoundBy(const TPagedArray<ItemType, PageType>& PagedArray, const ValueType& Value, ProjectionType Projection) -> decltype(GetNum(PagedArray))
{
	using SizeType = decltype(GetNum(PagedArray));
	return PagedArrayAlgoImpl::LowerBoundInternal<SizeType>(PagedArray, Value, Projection, TLess<>());
}

/**
 * Performs binary search, resulting in position of the first element > Value.
 *
 * @param PagedArray The paged array to search through, must be already sorted by SortPredicate.
 * @param Value The value to look for
 * @param SortPredicate Predicate for sort comparison; defaults to <.
 *
 * @returns Position of the first element > Value; may be == Num.
 */
template <typename ItemType, typename PageType, typename SortPredicateType>
FORCEINLINE auto UpperBound(const TPagedArray<ItemType, PageType>& PagedArray, const ItemType& Value, SortPredicateType SortPredicate) -> decltype(GetNum(PagedArray))
{
	using SizeType = decltype(GetNum(PagedArray));
	return PagedArrayAlgoImpl::UpperBoundInternal<SizeType>(PagedArray, Value, FIdentityFunctor(), SortPredicate);
}
template <typename ItemType, typename PageType>
FORCEINLINE auto UpperBound(const TPagedArray<ItemType, PageType>& PagedArray, const ItemType& Value) -> decltype(GetNum(PagedArray))
{
	using SizeType = decltype(GetNum(PagedArray));
	return PagedArrayAlgoImpl::UpperBoundInternal<SizeType>(PagedArray, Value, FIdentityFunctor(), TLess<>());
}

/**
 * Performs binary search, resulting in position of the first element with projected value > Value.
 *
 * @param PagedArray The paged array to search through, must be already sorted by SortPredicate.
 * @param Value The value to look for
 * @param Projection Functor or data member pointer; called via Invoke to compare to Value.
 * @param SortPredicate Predicate for sort comparison; defaults to <.
 *
 * @returns Position of the first element with projected value > Value; may be == Num.
 */
template <typename ItemType, typename PageType, typename ValueType, typename ProjectionType, typename SortPredicateType>
FORCEINLINE auto UpperBoundBy(const TPagedArray<ItemType, PageType>& PagedArray, const ValueType& Value, ProjectionType Projection, SortPredicateType SortPredicate) -> decltype(GetNum(PagedArray))
{
	using SizeType = decltype(GetNum(PagedArray));
	return PagedArrayAlgoImpl::UpperBoundInternal<SizeType>(PagedArray, Value, Projection, SortPredicate);
}
template <typename ItemType, typename PageType, typename ValueType, typename ProjectionType>
FORCEINLINE auto UpperBoundBy(const TPagedArray<ItemType, PageType>& PagedArray, const ValueType& Value, ProjectionType Projection) -> decltype(GetNum(PagedArray))
{
	using SizeType = decltype(GetNum(PagedArray));
	return PagedArrayAlgoImpl::UpperBoundInternal<SizeType>(PagedArray, Value, Projection, TLess<>());
}

/**
 * Performs binary search, resulting in position of the first element closest to Value.
 *
 * @param PagedArray The paged array to search through; must be already sorted by SortPredicate.
 * @param Value The value to look for
  * @param SortPredicate The predicate for sort comparison; defaults to <.
 *
 * @returns The position of the first element closest to Value; == 0 if Num == 0, otherwise is a value in range [0 .. Num-1].
 */
template <typename ItemType, typename PageType, typename SortPredicateType>
FORCEINLINE auto BinarySearchClosest(const TPagedArray<ItemType, PageType>& PagedArray, const ItemType& Value, SortPredicateType SortPredicate) -> decltype(GetNum(PagedArray))
{
	using SizeType = decltype(GetNum(PagedArray));
	return PagedArrayAlgoImpl::BinarySearchClosestInternal<SizeType>(PagedArray, Value, FIdentityFunctor(), SortPredicate);
}
template <typename ItemType, typename PageType>
FORCEINLINE auto BinarySearchClosest(const TPagedArray<ItemType, PageType>& PagedArray, const ItemType& Value) -> decltype(GetNum(PagedArray))
{
	using SizeType = decltype(GetNum(PagedArray));
	return PagedArrayAlgoImpl::BinarySearchClosestInternal<SizeType>(PagedArray, Value, FIdentityFunctor(), TLess<>());
}

/**
 * Performs binary search, resulting in position of the first element with projected value closest to Value.
 *
 * @param PagedArray The paged array to search through; must be already sorted by SortPredicate.
 * @param Value The value to look for
 * @param Projection The functor or data member pointer; called via Invoke to compare to Value.
 * @param SortPredicate The predicate for sort comparison; defaults to <.
 *
 * @returns The position of the first element with projected value closest to Value; == 0 if Num == 0, otherwise is a value in range [0 .. Num-1].
 */
template <typename ItemType, typename PageType, typename ValueType, typename ProjectionType, typename SortPredicateType>
FORCEINLINE auto BinarySearchClosestBy(const TPagedArray<ItemType, PageType>& PagedArray, const ValueType& Value, ProjectionType Projection, SortPredicateType SortPredicate) -> decltype(GetNum(PagedArray))
{
	using SizeType = decltype(GetNum(PagedArray));
	return PagedArrayAlgoImpl::BinarySearchClosestInternal<SizeType>(PagedArray, Value, Projection, SortPredicate);
}
template <typename ItemType, typename PageType, typename ValueType, typename ProjectionType>
FORCEINLINE auto BinarySearchClosestBy(const TPagedArray<ItemType, PageType>& PagedArray, const ValueType& Value, ProjectionType Projection) -> decltype(GetNum(PagedArray))
{
	using SizeType = decltype(GetNum(PagedArray));
	return PagedArrayAlgoImpl::BinarySearchClosestInternal<SizeType>(PagedArray, Value, Projection, TLess<>());
}

} // namespace PagedArrayAlgo
} // namespace TraceServices

#if UE_ENABLE_INCLUDE_ORDER_DEPRECATED_IN_6_0
#include "Templates/IsArithmetic_DeprecatedIncludeOrder.h"
#endif
