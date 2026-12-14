// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AppShortcutsValidation.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::AppShortcuts::Tests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsValidationIdTest, "AppShortcuts.Validation.Id", UE::AppShortcuts::Tests::TestFlags)
bool FAppShortcutsValidationIdTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts;
	TestTrue(TEXT("alnum"), IsValidId(TEXT("abc123")));
	TestTrue(TEXT("dot dash underscore"), IsValidId(TEXT("a.b-c_d")));
	TestTrue(TEXT("64 chars"), IsValidId(FString::ChrN(64, TEXT('a'))));
	TestTrue(TEXT("generated"), IsValidId(GenerateId()));
	TestFalse(TEXT("65 chars"), IsValidId(FString::ChrN(65, TEXT('a'))));
	TestFalse(TEXT("empty"), IsValidId(TEXT("")));
	TestFalse(TEXT("slash"), IsValidId(TEXT("a/b")));
	TestFalse(TEXT("traversal"), IsValidId(TEXT("../../etc")));
	TestFalse(TEXT("space"), IsValidId(TEXT("a b")));
	TestFalse(TEXT("unicode"), IsValidId(TEXT("café")));
	TestFalse(TEXT("newline"), IsValidId(TEXT("a\nb")));
	TestFalse(TEXT("long-press suffix"), IsValidId(TEXT("x.lp")));
	TestFalse(TEXT("long-press suffix any case"), IsValidId(TEXT("x.LP")));
	TestTrue(TEXT("lp elsewhere"), IsValidId(TEXT("x.lpa")));
	TestFalse(TEXT("uppercase"), IsValidId(TEXT("Island_1")));
	// FString TestEqual ignores case, which is the very thing under test.
	TestTrue(TEXT("normalized"), NormalizeId(TEXT("Island_1")).Equals(TEXT("island_1"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("normalized is valid"), IsValidId(NormalizeId(TEXT("ABC-def.9"))));
	// AppendChar drops NUL, so the string is built from an explicit length.
	const FString WithNul = FString::ConstructFromPtrSize(TEXT("ab\0cd"), 5);
	TestEqual(TEXT("embedded NUL kept by FString"), WithNul.Len(), 5);
	TestFalse(TEXT("embedded NUL"), IsValidId(WithNul));
	TestFalse(TEXT("embedded NUL resource name"), IsValidResourceName(WithNul));
	TestFalse(TEXT("embedded NUL sf symbol"), IsValidResourceName(FString::ConstructFromPtrSize(TEXT("sf:a\0b"), 6)));
	TestNotEqual(TEXT("generated ids differ"), GenerateId(), GenerateId());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsValidationLinkTest, "AppShortcuts.Validation.Link", UE::AppShortcuts::Tests::TestFlags)
bool FAppShortcutsValidationLinkTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts;
	const TArray<FString> Prefixes = { TEXT("game://"), TEXT("game:"), TEXT("https://www.example.com/play/"), TEXT("https://play.example.net") };

	TestTrue(TEXT("custom scheme"), IsAllowedLink(TEXT("game://island/1234-5678-9012"), Prefixes));
	TestTrue(TEXT("custom scheme no slashes"), IsAllowedLink(TEXT("game:island"), Prefixes));
	TestTrue(TEXT("https path prefix"), IsAllowedLink(TEXT("https://www.example.com/play/island/1"), Prefixes));
	TestTrue(TEXT("case-insensitive"), IsAllowedLink(TEXT("HTTPS://WWW.EXAMPLE.COM/play/x"), Prefixes));
	TestTrue(TEXT("bare host exact"), IsAllowedLink(TEXT("https://play.example.net"), Prefixes));
	TestTrue(TEXT("bare host then path"), IsAllowedLink(TEXT("https://play.example.net/abc"), Prefixes));
	TestTrue(TEXT("bare host then query"), IsAllowedLink(TEXT("https://play.example.net?x=1"), Prefixes));

	TestFalse(TEXT("bare host confusion"), IsAllowedLink(TEXT("https://play.example.net.evil.com/x"), Prefixes));
	TestFalse(TEXT("bare host userinfo confusion"), IsAllowedLink(TEXT("https://play.example.net@evil.com/"), Prefixes));
	TestFalse(TEXT("other https path"), IsAllowedLink(TEXT("https://www.example.com/other"), Prefixes));

	const TArray<FString> QueryPrefixes = { TEXT("https://example.com?campaign="), TEXT("https://example.com#frag=") };
	TestTrue(TEXT("query prefix continues"), IsAllowedLink(TEXT("https://example.com?campaign=123"), QueryPrefixes));
	TestTrue(TEXT("fragment prefix continues"), IsAllowedLink(TEXT("https://example.com#frag=abc"), QueryPrefixes));
	TestFalse(TEXT("query prefix other query"), IsAllowedLink(TEXT("https://example.com?other=1"), QueryPrefixes));
	TestFalse(TEXT("other scheme"), IsAllowedLink(TEXT("javascript:alert(1)"), Prefixes));
	TestFalse(TEXT("empty prefixes"), IsAllowedLink(TEXT("game://x"), TArray<FString>()));
	TestFalse(TEXT("empty link"), IsAllowedLink(TEXT(""), Prefixes));
	TestFalse(TEXT("whitespace"), IsAllowedLink(TEXT("game://a b"), Prefixes));
	TestFalse(TEXT("newline"), IsAllowedLink(TEXT("game://a\nb"), Prefixes));
	TestFalse(TEXT("non-ascii"), IsAllowedLink(TEXT("game://café"), Prefixes));
	TestFalse(TEXT("no scheme"), IsAllowedLink(TEXT("island/1"), TArray<FString>({ TEXT("island") })));
	TestTrue(TEXT("2048 chars"), IsAllowedLink(TEXT("game://") + FString::ChrN(2048 - 7, TEXT('a')), Prefixes));
	TestFalse(TEXT("2049 chars"), IsAllowedLink(TEXT("game://") + FString::ChrN(2049 - 7, TEXT('a')), Prefixes));

	// A URI parser would resolve these out of the allowed path, so they're refused rather than matched as text.
	TestFalse(TEXT("dot-dot escapes the prefix"), IsAllowedLink(TEXT("https://www.example.com/play/../account"), Prefixes));
	TestFalse(TEXT("dot segment"), IsAllowedLink(TEXT("https://www.example.com/play/./x"), Prefixes));
	TestFalse(TEXT("trailing dot-dot"), IsAllowedLink(TEXT("https://www.example.com/play/x/.."), Prefixes));
	TestFalse(TEXT("trailing dot"), IsAllowedLink(TEXT("https://www.example.com/play/x/."), Prefixes));
	TestFalse(TEXT("dot-dot before query"), IsAllowedLink(TEXT("https://www.example.com/play/..?x=1"), Prefixes));
	TestFalse(TEXT("encoded dot lower"), IsAllowedLink(TEXT("https://www.example.com/play/%2e%2e/account"), Prefixes));
	TestFalse(TEXT("encoded dot upper"), IsAllowedLink(TEXT("https://www.example.com/play/%2E%2E/account"), Prefixes));
	TestFalse(TEXT("backslash"), IsAllowedLink(TEXT("https://www.example.com/play/..\\account"), Prefixes));
	TestFalse(TEXT("encoded slash"), IsAllowedLink(TEXT("https://www.example.com/play/..%2faccount"), Prefixes));
	TestFalse(TEXT("encoded slash upper"), IsAllowedLink(TEXT("https://www.example.com/play/..%2Faccount"), Prefixes));
	TestFalse(TEXT("encoded backslash"), IsAllowedLink(TEXT("https://www.example.com/play/..%5caccount"), Prefixes));
	TestTrue(TEXT("encoded slash in the query"), IsAllowedLink(TEXT("https://www.example.com/play/x?next=a%2Fb"), Prefixes));
	TestTrue(TEXT("encoded dot in the fragment"), IsAllowedLink(TEXT("https://www.example.com/play/x#a%2Eb"), Prefixes));
	TestFalse(TEXT("custom scheme dot-dot"), IsAllowedLink(TEXT("game://island/../x"), Prefixes));
	TestFalse(TEXT("opaque dot-dot"), IsAllowedLink(TEXT("game:../x"), Prefixes));
	TestFalse(TEXT("opaque dot"), IsAllowedLink(TEXT("game:./x"), Prefixes));
	TestTrue(TEXT("dots inside an opaque name"), IsAllowedLink(TEXT("game:..x"), Prefixes));
	TestTrue(TEXT("dots inside a segment"), IsAllowedLink(TEXT("https://www.example.com/play/a..b"), Prefixes));
	TestTrue(TEXT("version segment"), IsAllowedLink(TEXT("https://www.example.com/play/v1.2"), Prefixes));
	TestTrue(TEXT("dots in the query"), IsAllowedLink(TEXT("https://www.example.com/play/x?y=../z"), Prefixes));
	TestTrue(TEXT("dots in the fragment"), IsAllowedLink(TEXT("https://www.example.com/play/x#/../y"), Prefixes));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsValidationIconTest, "AppShortcuts.Validation.Icon", UE::AppShortcuts::Tests::TestFlags)
bool FAppShortcutsValidationIconTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts;
	TestTrue(TEXT("empty resource"), IsValidResourceName(TEXT("")));
	TestTrue(TEXT("android resource"), IsValidResourceName(TEXT("ic_shortcut_island")));
	TestTrue(TEXT("sf symbol"), IsValidResourceName(TEXT("sf:gamecontroller.fill")));
	TestFalse(TEXT("empty sf symbol"), IsValidResourceName(TEXT("sf:")));
	TestFalse(TEXT("path"), IsValidResourceName(TEXT("../drawable/x")));

	TestTrue(TEXT("no image"), IsAllowedImage(TArray<uint8>()));
	TestTrue(TEXT("png"), IsAllowedImage(TArray<uint8>({ 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0 })));
	TestTrue(TEXT("jpeg"), IsAllowedImage(TArray<uint8>({ 0xFF, 0xD8, 0xFF, 0xE0 })));
	TestTrue(TEXT("webp"), IsAllowedImage(TArray<uint8>({ 'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'E', 'B', 'P' })));
	TestFalse(TEXT("gif"), IsAllowedImage(TArray<uint8>({ 'G', 'I', 'F', '8', '9', 'a' })));
	TestFalse(TEXT("truncated png"), IsAllowedImage(TArray<uint8>({ 0x89, 'P', 'N' })));

	TArray<uint8> Oversize;
	Oversize.SetNumZeroed(MaxImageBytes + 1);
	Oversize[0] = 0xFF;
	Oversize[1] = 0xD8;
	Oversize[2] = 0xFF;
	TestFalse(TEXT("over 20 MB"), IsAllowedImage(Oversize));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAppShortcutsValidationRequestTest, "AppShortcuts.Validation.Request", UE::AppShortcuts::Tests::TestFlags)
bool FAppShortcutsValidationRequestTest::RunTest(const FString& Parameters)
{
	using namespace UE::AppShortcuts;
	const TArray<FString> Prefixes = { TEXT("game://") };

	FAppShortcutRequest Good;
	Good.Id = TEXT("island_1");
	Good.Label = FText::FromString(TEXT("Island"));
	Good.Link = TEXT("game://island/1");
	Good.IconVersion = MAX_uint32;
	TestEqual(TEXT("valid"), ValidateRequest(Good, Prefixes), FString());

	FAppShortcutRequest R = Good;
	R.Label = FText::FromString(TEXT("   "));
	TestEqual(TEXT("blank label"), ValidateRequest(R, Prefixes), FString(TEXT("invalid_label")));

	R = Good;
	R.Label = FText::FromString(TEXT("a\tb"));
	TestEqual(TEXT("control char label"), ValidateRequest(R, Prefixes), FString(TEXT("invalid_label")));

	R = Good;
	R.IconVersion = int64(MAX_uint32) + 1;
	TestEqual(TEXT("version too big"), ValidateRequest(R, Prefixes), FString(TEXT("icon_version_out_of_range")));

	R = Good;
	R.IconVersion = -1;
	TestEqual(TEXT("negative version"), ValidateRequest(R, Prefixes), FString(TEXT("icon_version_out_of_range")));

	R = Good;
	R.Placement = 0;
	TestEqual(TEXT("no placement"), ValidateRequest(R, Prefixes), FString(TEXT("invalid_placement")));

	R = Good;
	R.Placement = 0x80;
	TestEqual(TEXT("unknown placement bit"), ValidateRequest(R, Prefixes), FString(TEXT("invalid_placement")));

	// GetPlacement keeps only the low byte, so a high bit beside a valid one would otherwise slip through as HomeScreen.
	R = Good;
	R.Placement = 0x101;
	TestEqual(TEXT("placement bit above the byte"), ValidateRequest(R, Prefixes), FString(TEXT("invalid_placement")));

	R = Good;
	R.Placement = -1;
	TestEqual(TEXT("negative placement"), ValidateRequest(R, Prefixes), FString(TEXT("invalid_placement")));

	TestEqual(TEXT("fail closed"), ValidateRequest(Good, TArray<FString>()), FString(TEXT("no_allowed_link_prefixes")));
	return true;
}

#endif
