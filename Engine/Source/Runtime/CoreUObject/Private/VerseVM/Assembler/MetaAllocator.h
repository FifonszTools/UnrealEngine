// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * Copyright (C) 2010-2021 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1.  Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 * 2.  Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 * 3.  Neither the name of Apple Inc. ("Apple") nor the names of
 *     its contributors may be used to endorse or promote products derived
 *     from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE AND ITS CONTRIBUTORS "AS IS" AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL APPLE OR ITS CONTRIBUTORS BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#pragma once

#include "VerseVM/Assembler/JITCommon.h"

#if WITH_VERSE_VM_JIT

#include "Async/Mutex.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "VerseVM/Assembler/ExecutableMemoryHandle.h"
#include <atomic>

namespace Verse
{

// Intrusive red-black tree ported from WTF::RedBlackTree. Node allocation is managed by the caller.
template <class NodeType, typename KeyType>
class TRedBlackTree final
{
	static constexpr uint32 MaximumTreeDepth = 128;

	enum EColor
	{
		Red = 1,
		Black
	};

public:
	class FNode
	{
		friend class TRedBlackTree;

	public:
		const NodeType* Successor() const
		{
			const NodeType* X = static_cast<const NodeType*>(this);
			if (X->Right())
			{
				return TreeMinimum(X->Right());
			}
			const NodeType* Y = X->Parent();
			uint32 Depth = 0;
			while (Y && X == Y->Right())
			{
				check(++Depth <= MaximumTreeDepth);
				X = Y;
				Y = Y->Parent();
			}
			return Y;
		}

		const NodeType* Predecessor() const
		{
			const NodeType* X = static_cast<const NodeType*>(this);
			if (X->Left())
			{
				return TreeMaximum(X->Left());
			}
			const NodeType* Y = X->Parent();
			uint32 Depth = 0;
			while (Y && X == Y->Left())
			{
				check(++Depth <= MaximumTreeDepth);
				X = Y;
				Y = Y->Parent();
			}
			return Y;
		}

		NodeType* Successor()
		{
			return const_cast<NodeType*>(const_cast<const FNode*>(this)->Successor());
		}

		NodeType* Predecessor()
		{
			return const_cast<NodeType*>(const_cast<const FNode*>(this)->Predecessor());
		}

	private:
		void Reset()
		{
			LeftPtr = nullptr;
			RightPtr = nullptr;
			ParentAndRed = 1;
		}

		NodeType* Parent() const
		{
			return reinterpret_cast<NodeType*>(ParentAndRed & ~static_cast<uintptr_t>(1));
		}

		void SetParent(NodeType* NewParent)
		{
			ParentAndRed = reinterpret_cast<uintptr_t>(NewParent) | (ParentAndRed & 1);
		}

		NodeType* Left() const { return LeftPtr; }
		void SetLeft(NodeType* Node) { LeftPtr = Node; }

		NodeType* Right() const { return RightPtr; }
		void SetRight(NodeType* Node) { RightPtr = Node; }

		EColor Color() const { return (ParentAndRed & 1) ? Red : Black; }

		void SetColor(EColor Value)
		{
			if (Value == Red)
			{
				ParentAndRed |= 1;
			}
			else
			{
				ParentAndRed &= ~static_cast<uintptr_t>(1);
			}
		}

		NodeType* LeftPtr = nullptr;
		NodeType* RightPtr = nullptr;
		uintptr_t ParentAndRed = 1;
	};

	TRedBlackTree() = default;
	TRedBlackTree(const TRedBlackTree&) = delete;
	TRedBlackTree& operator=(const TRedBlackTree&) = delete;

	void Insert(NodeType* X)
	{
		X->Reset();
		TreeInsert(X);
		X->SetColor(Red);

		uint32 Depth = 0;
		while (X != Root && X->Parent()->Color() == Red)
		{
			check(++Depth <= MaximumTreeDepth);
			if (X->Parent() == X->Parent()->Parent()->Left())
			{
				NodeType* Y = X->Parent()->Parent()->Right();
				if (Y && Y->Color() == Red)
				{
					X->Parent()->SetColor(Black);
					Y->SetColor(Black);
					X->Parent()->Parent()->SetColor(Red);
					X = X->Parent()->Parent();
				}
				else
				{
					if (X == X->Parent()->Right())
					{
						X = X->Parent();
						LeftRotate(X);
					}
					X->Parent()->SetColor(Black);
					X->Parent()->Parent()->SetColor(Red);
					RightRotate(X->Parent()->Parent());
				}
			}
			else
			{
				NodeType* Y = X->Parent()->Parent()->Left();
				if (Y && Y->Color() == Red)
				{
					X->Parent()->SetColor(Black);
					Y->SetColor(Black);
					X->Parent()->Parent()->SetColor(Red);
					X = X->Parent()->Parent();
				}
				else
				{
					if (X == X->Parent()->Left())
					{
						X = X->Parent();
						RightRotate(X);
					}
					X->Parent()->SetColor(Black);
					X->Parent()->Parent()->SetColor(Red);
					LeftRotate(X->Parent()->Parent());
				}
			}
		}

		Root->SetColor(Black);
	}

	NodeType* Remove(NodeType* Z)
	{
		checkSlow(Z);
		checkSlow(Z->Parent() || Z == Root);

		NodeType* Y = (!Z->Left() || !Z->Right()) ? Z : Z->Successor();
		NodeType* X = Y->Left() ? Y->Left() : Y->Right();

		NodeType* XParent;
		if (X)
		{
			X->SetParent(Y->Parent());
			XParent = X->Parent();
		}
		else
		{
			XParent = Y->Parent();
		}

		if (!Y->Parent())
		{
			Root = X;
		}
		else if (Y == Y->Parent()->Left())
		{
			Y->Parent()->SetLeft(X);
		}
		else
		{
			Y->Parent()->SetRight(X);
		}

		if (Y != Z)
		{
			if (Y->Color() == Black)
			{
				RemoveFixup(X, XParent);
			}

			Y->SetParent(Z->Parent());
			Y->SetColor(Z->Color());
			Y->SetLeft(Z->Left());
			Y->SetRight(Z->Right());

			if (Z->Left())
			{
				Z->Left()->SetParent(Y);
			}
			if (Z->Right())
			{
				Z->Right()->SetParent(Y);
			}
			if (Z->Parent())
			{
				if (Z->Parent()->Left() == Z)
				{
					Z->Parent()->SetLeft(Y);
				}
				else
				{
					Z->Parent()->SetRight(Y);
				}
			}
			else
			{
				checkSlow(Root == Z);
				Root = Y;
			}
		}
		else if (Y->Color() == Black)
		{
			RemoveFixup(X, XParent);
		}

		return Z;
	}

	NodeType* Remove(const KeyType& Key)
	{
		NodeType* Result = FindExact(Key);
		if (!Result)
		{
			return nullptr;
		}
		return Remove(Result);
	}

	NodeType* FindExact(const KeyType& Key) const
	{
		uint32 Depth = 0;
		for (NodeType* Current = Root; Current;)
		{
			check(++Depth <= MaximumTreeDepth);
			if (Current->Key() == Key)
			{
				return Current;
			}
			if (Key < Current->Key())
			{
				Current = Current->Left();
			}
			else
			{
				Current = Current->Right();
			}
		}
		return nullptr;
	}

	NodeType* FindLeastGreaterThanOrEqual(const KeyType& Key) const
	{
		NodeType* Best = nullptr;
		uint32 Depth = 0;
		for (NodeType* Current = Root; Current;)
		{
			check(++Depth <= MaximumTreeDepth);
			if (Current->Key() == Key)
			{
				return Current;
			}
			if (Current->Key() < Key)
			{
				Current = Current->Right();
			}
			else
			{
				Best = Current;
				Current = Current->Left();
			}
		}
		return Best;
	}

	NodeType* FindGreatestLessThanOrEqual(const KeyType& Key) const
	{
		NodeType* Best = nullptr;
		uint32 Depth = 0;
		for (NodeType* Current = Root; Current;)
		{
			check(++Depth <= MaximumTreeDepth);
			if (Current->Key() == Key)
			{
				return Current;
			}
			if (Current->Key() > Key)
			{
				Current = Current->Left();
			}
			else
			{
				Best = Current;
				Current = Current->Right();
			}
		}
		return Best;
	}

	template <typename FunctionType>
	void Iterate(FunctionType Function) const
	{
		if (!Root)
		{
			return;
		}

		TArray<NodeType*, TInlineAllocator<16>> ToIterate;
		uint32 Count = 0;
		ToIterate.Add(Root);
		while (!ToIterate.IsEmpty())
		{
			check(++Count < std::numeric_limits<uint32>::max());
			NodeType* Current = ToIterate.Pop(EAllowShrinking::No);
			bool bIterateLeft = false;
			bool bIterateRight = false;
			Function(*Current, bIterateLeft, bIterateRight);
			if (bIterateLeft && Current->Left())
			{
				ToIterate.Add(Current->Left());
			}
			if (bIterateRight && Current->Right())
			{
				ToIterate.Add(Current->Right());
			}
		}
	}

	NodeType* First() const
	{
		if (!Root)
		{
			return nullptr;
		}
		return TreeMinimum(Root);
	}

	NodeType* Last() const
	{
		if (!Root)
		{
			return nullptr;
		}
		return TreeMaximum(Root);
	}

	bool IsEmpty() const { return !Root; }

private:
	static NodeType* TreeMinimum(NodeType* X)
	{
		uint32 Depth = 0;
		while (X->Left())
		{
			check(++Depth <= MaximumTreeDepth);
			X = X->Left();
		}
		return X;
	}

	static NodeType* TreeMaximum(NodeType* X)
	{
		uint32 Depth = 0;
		while (X->Right())
		{
			check(++Depth <= MaximumTreeDepth);
			X = X->Right();
		}
		return X;
	}

	static const NodeType* TreeMinimum(const NodeType* X)
	{
		uint32 Depth = 0;
		while (X->Left())
		{
			check(++Depth <= MaximumTreeDepth);
			X = X->Left();
		}
		return X;
	}

	static const NodeType* TreeMaximum(const NodeType* X)
	{
		uint32 Depth = 0;
		while (X->Right())
		{
			check(++Depth <= MaximumTreeDepth);
			X = X->Right();
		}
		return X;
	}

	void TreeInsert(NodeType* Z)
	{
		checkSlow(!Z->Left());
		checkSlow(!Z->Right());
		checkSlow(!Z->Parent());
		checkSlow(Z->Color() == Red);

		NodeType* Y = nullptr;
		NodeType* X = Root;
		uint32 Depth = 0;
		while (X)
		{
			check(++Depth <= MaximumTreeDepth);
			Y = X;
			if (Z->Key() < X->Key())
			{
				X = X->Left();
			}
			else
			{
				X = X->Right();
			}
		}
		Z->SetParent(Y);
		if (!Y)
		{
			Root = Z;
		}
		else if (Z->Key() < Y->Key())
		{
			Y->SetLeft(Z);
		}
		else
		{
			Y->SetRight(Z);
		}
	}

	NodeType* LeftRotate(NodeType* X)
	{
		NodeType* Y = X->Right();
		X->SetRight(Y->Left());
		if (Y->Left())
		{
			Y->Left()->SetParent(X);
		}

		Y->SetParent(X->Parent());
		if (!X->Parent())
		{
			Root = Y;
		}
		else if (X == X->Parent()->Left())
		{
			X->Parent()->SetLeft(Y);
		}
		else
		{
			X->Parent()->SetRight(Y);
		}

		Y->SetLeft(X);
		X->SetParent(Y);
		return Y;
	}

	NodeType* RightRotate(NodeType* Y)
	{
		NodeType* X = Y->Left();
		Y->SetLeft(X->Right());
		if (X->Right())
		{
			X->Right()->SetParent(Y);
		}

		X->SetParent(Y->Parent());
		if (!Y->Parent())
		{
			Root = X;
		}
		else if (Y == Y->Parent()->Left())
		{
			Y->Parent()->SetLeft(X);
		}
		else
		{
			Y->Parent()->SetRight(X);
		}

		X->SetRight(Y);
		Y->SetParent(X);
		return X;
	}

	void RemoveFixup(NodeType* X, NodeType* XParent)
	{
		uint32 Depth = 0;
		while (X != Root && (!X || X->Color() == Black))
		{
			check(++Depth <= MaximumTreeDepth);
			if (X == XParent->Left())
			{
				NodeType* W = XParent->Right();
				checkSlow(W);
				if (W->Color() == Red)
				{
					W->SetColor(Black);
					XParent->SetColor(Red);
					LeftRotate(XParent);
					W = XParent->Right();
				}
				if ((!W->Left() || W->Left()->Color() == Black)
					&& (!W->Right() || W->Right()->Color() == Black))
				{
					W->SetColor(Red);
					X = XParent;
					XParent = X->Parent();
				}
				else
				{
					if (!W->Right() || W->Right()->Color() == Black)
					{
						W->Left()->SetColor(Black);
						W->SetColor(Red);
						RightRotate(W);
						W = XParent->Right();
					}
					W->SetColor(XParent->Color());
					XParent->SetColor(Black);
					if (W->Right())
					{
						W->Right()->SetColor(Black);
					}
					LeftRotate(XParent);
					X = Root;
					XParent = X->Parent();
				}
			}
			else
			{
				NodeType* W = XParent->Left();
				checkSlow(W);
				if (W->Color() == Red)
				{
					W->SetColor(Black);
					XParent->SetColor(Red);
					RightRotate(XParent);
					W = XParent->Left();
				}
				if ((!W->Right() || W->Right()->Color() == Black)
					&& (!W->Left() || W->Left()->Color() == Black))
				{
					W->SetColor(Red);
					X = XParent;
					XParent = X->Parent();
				}
				else
				{
					if (!W->Left() || W->Left()->Color() == Black)
					{
						W->Right()->SetColor(Black);
						W->SetColor(Red);
						LeftRotate(W);
						W = XParent->Left();
					}
					W->SetColor(XParent->Color());
					XParent->SetColor(Black);
					if (W->Left())
					{
						W->Left()->SetColor(Black);
					}
					RightRotate(XParent);
					X = Root;
					XParent = X->Parent();
				}
			}
		}
		if (X)
		{
			X->SetColor(Black);
		}
	}

	NodeType* Root = nullptr;
};

// Best-fit sub-allocator over one or more page-granular regions. Pages are committed through
// NotifyNeedPage the first time any allocation touches them and decommitted through
// NotifyPageIsFree when the last allocation on them is released, so a region can be reserved
// up front and only costs physical memory for the code that is actually live.
class FMetaAllocator
{
public:
	FMetaAllocator(UE::FMutex& InMutex, size_t InAllocationGranule, size_t InPageSize);
	virtual ~FMetaAllocator();

	FMetaAllocator(const FMetaAllocator&) = delete;
	FMetaAllocator& operator=(const FMetaAllocator&) = delete;

	// Returns null when no space is available and AllocateNewSpace cannot provide more.
	TSharedPtr<FExecutableMemoryHandle> Allocate(size_t SizeInBytes);
	TSharedPtr<FExecutableMemoryHandle> AllocateLocked(size_t SizeInBytes);

	size_t BytesAllocated() const { return AllocatedBytes.load(std::memory_order_relaxed); }
	size_t BytesReserved() const { return ReservedBytes.load(std::memory_order_relaxed); }
	size_t BytesCommitted() const { return CommittedBytes.load(std::memory_order_relaxed); }

	// Call from the subclass constructor when operating within a fixed reservation.
	void AddFreshFreeSpace(void* Start, size_t SizeInBytes);
	void AddFreshFreeSpaceLocked(void* Start, size_t SizeInBytes);

	bool IsInAllocatedMemory(const void* Address);
	bool IsInAllocatedMemoryLocked(const void* Address) const;

	UE::FMutex& GetMutex() { return Mutex; }

protected:
	// Reserve new virtual space without committing it. May return more pages than requested,
	// in which case NumPages is updated. Returns null when the allocator cannot grow.
	virtual uint8* AllocateNewSpace(size_t& NumPages) = 0;

	virtual void NotifyNeedPage(void* Page, size_t Count) = 0;
	virtual void NotifyPageIsFree(void* Page, size_t Count) = 0;

	// Called with the mutex held when a handle dies.
	virtual void Release(FExecutableMemoryHandle& Handle);

private:
	friend class FExecutableMemoryHandle;

	class FFreeSpaceNode final : public TRedBlackTree<FFreeSpaceNode, size_t>::FNode
	{
	public:
		FFreeSpaceNode(uint8* InStart, uint8* InEnd)
			: Start(InStart)
			, End(InEnd)
		{
		}

		size_t SizeInBytes() const { return End - Start; }
		size_t Key() const { return SizeInBytes(); }

		uint8* Start;
		uint8* End;
	};

	uint8* FindAndRemoveFreeSpace(size_t SizeInBytes);
	void AddFreeSpaceFromReleasedHandle(uint8* Start, size_t SizeInBytes);
	void AddFreeSpace(uint8* Start, size_t SizeInBytes);

	void IncrementPageOccupancy(void* Address, size_t SizeInBytes);
	void DecrementPageOccupancy(void* Address, size_t SizeInBytes);

	size_t RoundUp(size_t SizeInBytes) const;

	size_t AllocationGranule;
	size_t PageSize;
	uint32 LogAllocationGranule;
	uint32 LogPageSize;

	TRedBlackTree<FFreeSpaceNode, size_t> FreeSpaceSizeMap;
	TMap<uintptr_t, FFreeSpaceNode*> FreeSpaceStartAddressMap;
	TMap<uintptr_t, FFreeSpaceNode*> FreeSpaceEndAddressMap;
	TMap<uintptr_t, int32> PageOccupancyMap;

	std::atomic<size_t> AllocatedBytes{0};
	std::atomic<size_t> ReservedBytes{0};
	std::atomic<size_t> CommittedBytes{0};

	UE::FMutex& Mutex;
};

} // namespace Verse

#endif // WITH_VERSE_VM_JIT
