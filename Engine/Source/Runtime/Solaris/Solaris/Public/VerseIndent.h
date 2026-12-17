// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"

namespace Verse
{

namespace Private
{

template<typename CharType, CharType Char, int IndentSize, int InitialIndents>
struct TIndent;

// This code uses a retained string long enough to act storage for a CharType* that
// will be the text for the given indent amount.  Since these pointers can be cached, 
// we can't resize the existing string so we just allocate another string while not
// deallocating the prior string.
//
// If the InitialIndents is reasonably large enough, we should never need more than one
// string.
template<typename CharType, CharType Char, int IndentSize, int InitialIndents>
struct TIndentFactory
{
	using IndentType = TIndent<CharType, Char, IndentSize, InitialIndents>;
	TArray<TString<CharType>> Strings;

	TIndentFactory()
	{
		PushString(IndentSize * InitialIndents);
	}

	const CharType* GetIndentText(int IndentAmount)
	{
		int Needed = IndentAmount * IndentSize;
		if (!CheckRoom(Needed))
		{
			// If the requests are sane, this should be fine
			PushString(Needed * 2);
			check(CheckRoom(Needed));
		}
		return *Strings.Last() + Strings.Last().Len() - Needed;
	}

	bool CheckRoom(int Size)
	{
		return Size <= Strings.Last().Len();
	}

	void PushString(int Size)
	{
		Strings.Emplace(TString<CharType>::ChrN(Size, Char));
	}

	IndentType Indent(int SubAmount);
};

template<typename CharType, CharType Char, int IndentSize, int InitialIndents>
struct TIndent
{
	using FactoryType = TIndentFactory<CharType, Char, IndentSize, InitialIndents>;

	FactoryType& Factory;
	int Amount;
	const CharType* Text;

	const CharType* operator*() const { return Text; }
	TIndent operator[](int SubAmount) const { return Factory.Indent(Amount + SubAmount); }
};

template<typename CharType, CharType Char, int IndentSize, int InitialIndents>
inline TIndent<CharType, Char, IndentSize, InitialIndents> TIndentFactory<CharType, Char, IndentSize, InitialIndents>::Indent(int SubAmount)
{
	return IndentType
	{
		.Factory = *this,
		.Amount = SubAmount,
		.Text = GetIndentText(SubAmount),
	};
}

} // namespace Private

using FIndent = Private::TIndent<ANSICHAR, ' ', 4, 16>;

} // namespace Verse
