// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AppShortcutsValidation.h"

#include "Algo/AnyOf.h"
#include "Misc/Guid.h"

namespace UE::AppShortcuts
{
	namespace Private
	{
		bool IsAsciiAlnum(TCHAR C)
		{
			return (C >= TEXT('a') && C <= TEXT('z')) || (C >= TEXT('A') && C <= TEXT('Z')) || (C >= TEXT('0') && C <= TEXT('9'));
		}

		bool AllCharsMatch(FStringView Text, const TCHAR* Extra)
		{
			for (TCHAR C : Text)
			{
				// NUL checked explicitly: Strchr would find Extra's terminator, and JNI truncates strings at an embedded NUL.
				if (C == TEXT('\0') || (!IsAsciiAlnum(C) && !FCString::Strchr(Extra, C)))
				{
					return false;
				}
			}
			return true;
		}

		bool HasUriScheme(FStringView Link)
		{
			int32 Colon = INDEX_NONE;
			if (!Link.FindChar(TEXT(':'), Colon) || Colon == 0)
			{
				return false;
			}
			const TCHAR First = Link[0];
			if (!((First >= TEXT('a') && First <= TEXT('z')) || (First >= TEXT('A') && First <= TEXT('Z'))))
			{
				return false;
			}
			return AllCharsMatch(Link.Left(Colon), TEXT("+.-"));
		}

		// Prefixes are matched as raw text, so anything a URI parser would rewrite ("/play/../account" leaves "/play/")
		// is refused rather than decoded: dot segments, an encoded dot or separator ("..%2f" decodes to "../"), or a
		// backslash some parsers treat as '/'.
		bool IsCanonicalPath(FStringView Link)
		{
			if (Link.Contains(TEXT("\\")))
			{
				return false;
			}
			int32 End = Link.Len();
			for (int32 Index = 0; Index < Link.Len(); ++Index)
			{
				if (Link[Index] == TEXT('?') || Link[Index] == TEXT('#'))
				{
					End = Index;
					break;
				}
			}
			// Only the path is normalized, so encoded values in a query ("?next=a%2Fb") stay allowed.
			const FStringView Path = Link.Left(End);
			for (const TCHAR* Encoded : { TEXT("%2e"), TEXT("%2f"), TEXT("%5c") })
			{
				if (Path.Contains(Encoded, ESearchCase::IgnoreCase))
				{
					return false;
				}
			}
			// Every segment after the scheme, so "game:../x" is caught as well as "game://a/../x".
			int32 Colon = INDEX_NONE;
			Path.FindChar(TEXT(':'), Colon);
			FStringView Rest = Path.RightChop(Colon + 1);
			while (true)
			{
				int32 Slash = INDEX_NONE;
				const bool bMore = Rest.FindChar(TEXT('/'), Slash);
				const FStringView Segment = bMore ? Rest.Left(Slash) : Rest;
				if (Segment == TEXT(".") || Segment == TEXT(".."))
				{
					return false;
				}
				if (!bMore)
				{
					return true;
				}
				Rest.RightChopInline(Slash + 1);
			}
		}

		// "https://host" with nothing after the host: the next link char must end the authority.
		bool PrefixEndsInBareHost(FStringView Prefix)
		{
			const int32 SchemeEnd = Prefix.Find(TEXT("://"));
			if (SchemeEnd == INDEX_NONE)
			{
				return false;
			}
			// "game://" has no host at all, so there is nothing to confuse.
			const FStringView Authority = Prefix.RightChop(SchemeEnd + 3);
			for (TCHAR C : Authority)
			{
				// A path, query or fragment already ends the host, so whatever follows the prefix is free-form.
				if (C == TEXT('/') || C == TEXT('?') || C == TEXT('#'))
				{
					return false;
				}
			}
			return !Authority.IsEmpty();
		}
	}

	bool IsValidId(FStringView Id)
	{
		// ".lp" is the long-press OS id suffix; allowing it would let id "x.lp" collide with x's long-press entry.
		return Id.Len() >= 1 && Id.Len() <= MaxIdLength && Private::AllCharsMatch(Id, TEXT("._-"))
			&& !Algo::AnyOf(Id, [](TCHAR C) { return C >= TEXT('A') && C <= TEXT('Z'); })
			&& !Id.EndsWith(TEXT(".lp"), ESearchCase::IgnoreCase);
	}

	FString NormalizeId(const FString& Id)
	{
		return Id.ToLower();
	}

	bool IsAllowedLink(FStringView Link, TConstArrayView<FString> Prefixes)
	{
		if (Link.IsEmpty() || Link.Len() > MaxLinkLength)
		{
			return false;
		}
		for (TCHAR C : Link)
		{
			// Rejects whitespace, control chars and anything non-ASCII: a valid URI is percent-encoded ASCII.
			if (C <= 0x20 || C >= 0x7F)
			{
				return false;
			}
		}
		if (!Private::HasUriScheme(Link) || !Private::IsCanonicalPath(Link))
		{
			return false;
		}

		for (const FString& Prefix : Prefixes)
		{
			if (Prefix.IsEmpty() || !Link.StartsWith(Prefix, ESearchCase::IgnoreCase))
			{
				continue;
			}
			if (Private::PrefixEndsInBareHost(Prefix) && Link.Len() > Prefix.Len())
			{
				const TCHAR Next = Link[Prefix.Len()];
				if (Next != TEXT('/') && Next != TEXT('?') && Next != TEXT('#'))
				{
					continue;
				}
			}
			return true;
		}
		return false;
	}

	bool IsValidResourceName(FStringView Name)
	{
		if (Name.IsEmpty())
		{
			return true;
		}
		if (Name.Len() > MaxResourceNameLength)
		{
			return false;
		}
		if (Name.StartsWith(TEXT("sf:")))
		{
			const FStringView Symbol = Name.RightChop(3);
			return !Symbol.IsEmpty() && Private::AllCharsMatch(Symbol, TEXT("._"));
		}
		return Private::AllCharsMatch(Name, TEXT("_.-"));
	}

	bool IsAllowedImage(TConstArrayView<uint8> Bytes)
	{
		const int64 Num = Bytes.Num();
		if (Num == 0)
		{
			return true;
		}
		if (Num > MaxImageBytes)
		{
			return false;
		}

		static constexpr uint8 PngSig[] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
		if (Num >= UE_ARRAY_COUNT(PngSig) && FMemory::Memcmp(Bytes.GetData(), PngSig, UE_ARRAY_COUNT(PngSig)) == 0)
		{
			return true;
		}
		if (Num >= 3 && Bytes[0] == 0xFF && Bytes[1] == 0xD8 && Bytes[2] == 0xFF)
		{
			return true;
		}
		return Num >= 12
			&& Bytes[0] == 'R' && Bytes[1] == 'I' && Bytes[2] == 'F' && Bytes[3] == 'F'
			&& Bytes[8] == 'W' && Bytes[9] == 'E' && Bytes[10] == 'B' && Bytes[11] == 'P';
	}

	bool IsValidLabel(const FString& Label)
	{
		if (Label.TrimStartAndEnd().IsEmpty() || Label.Len() > MaxLabelLength)
		{
			return false;
		}
		for (TCHAR C : Label)
		{
			if (C < 0x20 || C == 0x7F)
			{
				return false;
			}
		}
		return true;
	}

	FString ValidateRequest(const FAppShortcutRequest& Request, TConstArrayView<FString> AllowedPrefixes)
	{
		if (!IsValidId(Request.Id))
		{
			return TEXT("invalid_id");
		}
		constexpr int32 KnownPlacements = static_cast<int32>(EAppShortcutPlacement::HomeScreen | EAppShortcutPlacement::LongPress);
		if ((Request.Placement & KnownPlacements) == 0 || (Request.Placement & ~KnownPlacements) != 0)
		{
			return TEXT("invalid_placement");
		}
		if (AllowedPrefixes.IsEmpty())
		{
			return TEXT("no_allowed_link_prefixes");
		}
		if (!IsAllowedLink(Request.Link, AllowedPrefixes))
		{
			return TEXT("link_not_allowed");
		}
		if (!IsValidLabel(Request.Label.ToString()))
		{
			return TEXT("invalid_label");
		}
		if (!Request.LongLabel.IsEmpty() && !IsValidLabel(Request.LongLabel.ToString()))
		{
			return TEXT("invalid_long_label");
		}
		if (Request.IconVersion < 0 || Request.IconVersion > MAX_uint32)
		{
			return TEXT("icon_version_out_of_range");
		}
		if (!IsValidResourceName(Request.Icon.ResourceName))
		{
			return TEXT("invalid_resource_name");
		}
		if (!IsAllowedImage(Request.Icon.ImageData))
		{
			return TEXT("image_not_allowed");
		}
		return FString();
	}

	FString GenerateId()
	{
		return FGuid::NewGuid().ToString(EGuidFormats::DigitsLower);
	}
}
