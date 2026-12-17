// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "Containers/StringView.h"
#include "HttpServerHttpVersion.h"

/**
 * HTTP field grammar from RFC 9110 section 5, shared by request parsing and response serialization.
 * Each character predicate takes a code unit as uint32, so it applies to a TCHAR or to an octet.
 */
namespace UE::HttpServer::FieldSyntax
{
	/** Maximum number of empty elements for each comma-list field name (RFC 9110 section 5.6.1.2). */
	inline constexpr int32 MaxEmptyListElements = 16;

	inline bool HasValidHttpVersionSyntax(FStringView HttpVersionStr)
	{
		return HttpVersionStr.Len() == 8 && HttpVersionStr.StartsWith(TEXT("HTTP/"), ESearchCase::CaseSensitive) && HttpVersionStr[5] >= TEXT('0') && HttpVersionStr[5] <= TEXT('9') && HttpVersionStr[6] == TEXT('.') && HttpVersionStr[7] >= TEXT('0') && HttpVersionStr[7] <= TEXT('9');
	}

	// RFC 9110 section 6.2 recommends processing higher HTTP/1 minor versions as HTTP/1.1.
	inline bool TryParseHttpVersion(FStringView HttpVersionStr, HttpVersion::EHttpServerHttpVersion& OutHttpVersion)
	{
		if (!HasValidHttpVersionSyntax(HttpVersionStr) || HttpVersionStr[5] != TEXT('1'))
		{
			return false;
		}
		OutHttpVersion = HttpVersionStr[7] == TEXT('0') ? HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_0 : HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
		return true;
	}

	/** tchar from RFC 9110 section 5.6.2: any VCHAR except DQUOTE and "(),/:;<=>?@[\]{}" */
	inline bool IsTokenCharacter(const uint32 Character)
	{
		if ((Character >= 'a' && Character <= 'z') || (Character >= 'A' && Character <= 'Z') || (Character >= '0' && Character <= '9'))
		{
			return true;
		}
		switch (Character)
		{
		case '!': case '#': case '$': case '%': case '&': case '\'': case '*':
		case '+': case '-': case '.': case '^': case '_': case '`': case '|': case '~':
			return true;
		default:
			return false;
		}
	}

	/** field-name = token, from RFC 9110 sections 5.1 and 5.6.2 */
	inline bool IsFieldName(const FStringView Name)
	{
		if (Name.IsEmpty())
		{
			return false;
		}
		for (const TCHAR Character : Name)
		{
			if (!IsTokenCharacter(static_cast<uint32>(Character)))
			{
				return false;
			}
		}
		return true;
	}

	/**
	 * Whether a field-line value can contain the code unit: SP, HTAB, VCHAR or obs-text from RFC 9110 section 5.5.
	 * Code units above U+007F become UTF-8 octets above %x7F, which are obs-text, so Unicode application text remains valid.
	 * CR, LF, NUL and the other CTLs are invalid in a field value.
	 */
	inline bool IsFieldValueCharacter(const uint32 Character)
	{
		return Character == '\t' || (Character >= ' ' && Character != 0x7F);
	}

	/**
	 * Whether the value serializes to field-line value octets. Leading and trailing SP and HTAB serialize as the OWS that
	 * RFC 9112 section 5 permits around a field-line value, so they are accepted.
	 */
	inline bool IsFieldValue(const FStringView Value)
	{
		for (const TCHAR Character : Value)
		{
			if (!IsFieldValueCharacter(static_cast<uint32>(Character)))
			{
				return false;
			}
		}
		return true;
	}
}
