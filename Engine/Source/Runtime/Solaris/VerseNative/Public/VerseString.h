// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Containers/StringView.h"
#include "VerseVM/VVMNativeString.h"

namespace verse
{
using string = ::Verse::FNativeString;

using char8 = UTF8CHAR;
using char32 = UTF32CHAR;
}

inline verse::string FStringToVerseString(const FString& String)
{ 
	return verse::string(String);
}

inline FString VerseStringToFString(const verse::string& VerseString)
{ 
	// TODO: Switch to FString(VerseString) once VNI errors on invalid UTF-8 and interior nuls.
	// This truncate-on-nul version remains from when verse::string was uLang::CUTF8String.
	return FString(*VerseString);
}

inline verse::string FUtf8StringViewToVerseString(const FUtf8StringView& StringView)
{
	return verse::string(StringView);
}

inline FUtf8StringView VerseStringToFUtf8StringView(const verse::string& VerseString)
{ 
	return FUtf8StringView(VerseString);
}
