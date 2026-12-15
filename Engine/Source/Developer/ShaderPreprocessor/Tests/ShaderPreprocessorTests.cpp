// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "rad_preprocessor/preprocessor.h"
#include "Templates/UniquePtr.h"
#include "TestHarness.h"
#include "Tests/CheckScope.h"

// init_preprocessor may only be called once per process (a second call asserts), but each set of tests needs its
// own callbacks. So forwarding callbacks are installed once, and each set of tests selects the callbacks they
// forward to; tests added to this file alongside the standalone suite can install their own the same way.
struct FRadTestCallbacks
{
	loadfile_callback_func Load = nullptr;
	freefile_callback_func Free = nullptr;
	resolveinclude_callback_func Resolve = nullptr;
	custommacro_begin_callback_func CustomMacroBegin = nullptr;
	custommacro_end_callback_func CustomMacroEnd = nullptr;
};

static FRadTestCallbacks GRadTestCallbacks;

static void SetRadTestCallbacks(const FRadTestCallbacks& Callbacks)
{
	static bool bInitialized = false;
	if (!bInitialized)
	{
		init_preprocessor(
			[](const char* Filename, void* Context, size_t* OutLength) { return GRadTestCallbacks.Load(Filename, Context, OutLength); },
			[](const char* Filename, const char* Contents, void* Context) { GRadTestCallbacks.Free(Filename, Contents, Context); },
			[](const char* Path, unsigned int PathLen, const char* Parent, void* Context) -> const char*
			{
				return GRadTestCallbacks.Resolve ? GRadTestCallbacks.Resolve(Path, PathLen, Parent, Context) : nullptr;
			},
			[](const char* OriginalText, void* Context) { return GRadTestCallbacks.CustomMacroBegin(OriginalText, Context); },
			[](const char* OriginalText, void* Context, const char* SubstitutionText) { GRadTestCallbacks.CustomMacroEnd(OriginalText, Context, SubstitutionText); });
		bInitialized = true;
	}
	GRadTestCallbacks = Callbacks;
}

// The standalone test suite (rad_preprocessor/extras/tests/pp_tests.c) compiles as part of this file. It detects the
// CHECK macro from TestHarness.h, reports through Catch2 instead of its own harness, and tests this module's build
// of the library, with RadConfig.h routing library asserts to checkf.
#include "rad_preprocessor/extras/tests/pp_tests.c"

// Library asserts the standalone suite expects are captured with an FCheckScope
static TUniquePtr<FCheckScope> GStandaloneExpectedAsserts;

void pp_tests_expect_asserts_begin(const char* Match)
{
	GStandaloneExpectedAsserts = MakeUnique<FCheckScope>(Match);
}

int pp_tests_expect_asserts_end()
{
	const int Count = GStandaloneExpectedAsserts->GetCount();
	GStandaloneExpectedAsserts.Reset();
	return Count;
}

TEST_CASE("Shaders::ShaderPreprocessor::Standalone", "[EditorContext][EngineFilter]")
{
	SetRadTestCallbacks({ &test_load, &test_free, &test_resolve, &test_custom_begin, &test_custom_end });
	for (const pp_test_entry& Test : pp_tests_list)
	{
		// don't run the known_issue tests for now
		if (Test.known_issue)
		{
			continue;
		}

		DYNAMIC_SECTION(Test.name)
		{
			pp_tests_run(&Test);
		}
	}

}

#endif
