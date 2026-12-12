// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/ToonProfile.h"
#include "HAL/IConsoleManager.h"
#include "Rendering/ToonProfileAtlas.h"
#include "Rendering/ToonProfileAtlasNotifications.h"
#include "RendererInterface.h"
#include "RenderingThread.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace UE::ToonProfileAtlasTests
{

struct FAtlasView
{
	int32 Slot = INDEX_NONE;
	float ProfileId = -1.0f;
	FString AssetName;
	int32 NumEntries = 0;
};

// Reads what the atlas holds for Profile on the render thread, which owns the atlas.
static FAtlasView ReadAtlas(const UToonProfile* Profile)
{
	FAtlasView View;
	ENQUEUE_RENDER_COMMAND(ReadToonProfileAtlas)(
		[Profile, &View](FRHICommandListImmediate&)
		{
			View.ProfileId = ToonProfile::GetToonProfileId(Profile);
			const ToonProfile::FToonProfileAtlasVisualizationData Data = ToonProfile::GetToonProfileAtlasVisualizationData();
			View.NumEntries = Data.ToonProfileEntries.Num();
			const int32 Slot = int32(View.ProfileId);
			if (Data.ToonProfileEntries.IsValidIndex(Slot))
			{
				View.Slot = Slot;
				View.AssetName = Data.ToonProfileEntries[Slot].AssetName;
			}
		});
	FlushRenderingCommands();
	return View;
}

} // namespace UE::ToonProfileAtlasTests

// A toon profile's class code reaches the atlas only through Engine's toon profile host, which calls ToonProfile::OnProfileChanged
// and OnProfileDestroyed. This checks that a profile the material host added keeps its slice when it changes, that a change to a
// profile the atlas doesn't hold allocates nothing, that the atlas and the editor share the shadow color support rule, and that
// destroying a profile frees its slice.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FToonProfileAtlasLifecycleTest, "System.Engine.Rendering.ToonProfileAtlas.Lifecycle",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FToonProfileAtlasLifecycleTest::RunTest(const FString& Parameters)
{
	using namespace UE::ToonProfileAtlasTests;

	UToonProfile* Profile = NewObject<UToonProfile>(GetTransientPackage(), NAME_None, RF_Transient);
	Profile->Guid = FGuid::NewGuid();
	UToonProfile* Unused = NewObject<UToonProfile>(GetTransientPackage(), NAME_None, RF_Transient);

	// The material host adds profiles on the render thread when a material's proxy is set up.
	const FToonProfileStruct Settings = Profile->Settings;
	const FGuid Guid = Profile->Guid;
	ENQUEUE_RENDER_COMMAND(AddToonProfile)(
		[Profile, Guid, Settings](FRHICommandListImmediate&)
		{
			ToonProfile::AddOrUpdateProfile(Profile, Guid, Settings);
		});

	const FAtlasView Added = ReadAtlas(Profile);
	if (!TestTrue(TEXT("The added profile has a slice other than the default one"), Added.Slot > 0))
	{
		return false;
	}
	TestEqual(TEXT("Added: slice name"), Added.AssetName, Profile->GetName());

	// An edit reaches the atlas through the profile's class code and Engine's toon profile host.
	Profile->Settings.DiffuseRampOffsetStrength = 0.5f;
#if WITH_EDITOR
	FPropertyChangedEvent ChangedEvent(nullptr);
	Profile->PostEditChangeProperty(ChangedEvent);
	Unused->PostEditChangeProperty(ChangedEvent);
#else
	ToonProfile::OnProfileChanged(*Profile);
	ToonProfile::OnProfileChanged(*Unused);
#endif
	const FAtlasView Changed = ReadAtlas(Profile);
	TestEqual(TEXT("Changed: same slice"), Changed.Slot, Added.Slot);
	TestEqual(TEXT("Changed: no slice for a profile the atlas doesn't hold"), Changed.NumEntries, Added.NumEntries);
	TestEqual(TEXT("Unused profile: default id"), ReadAtlas(Unused).ProfileId, 0.0f);

	// The shadow color defaults to black (a regular shadow). The atlas ignores it when the diffuse ramp includes the shadow, and the
	// editor greys it out by the same rule.
	TestEqual(TEXT("Shadow color: default black"), Unused->Settings.ShadowColor, FLinearColor::Black);
	const IConsoleVariable* UnifiedDiffuse = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Substrate.Experimental.ToonUnifiedDiffuse"));
	const bool bUnifiedDiffuse = UnifiedDiffuse && UnifiedDiffuse->GetInt() > 0;
	TestEqual(TEXT("Shadow color: supported by default unless unified diffuse is on"), Unused->Settings.IsShadowColorSupported(), !bUnifiedDiffuse);
	Unused->Settings.bDiffuseRampIncludeShadow = 1;
	TestFalse(TEXT("Shadow color: not supported when the diffuse ramp includes the shadow"), Unused->Settings.IsShadowColorSupported());
#if WITH_EDITOR
	const FProperty* ShadowColorProperty = FToonProfileStruct::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FToonProfileStruct, ShadowColor));
	if (TestNotNull(TEXT("Shadow color: property"), ShadowColorProperty))
	{
		TestFalse(TEXT("Shadow color: not editable when the diffuse ramp includes the shadow"), Unused->CanEditChange(ShadowColorProperty));
		Unused->Settings.bDiffuseRampIncludeShadow = 0;
		TestEqual(TEXT("Shadow color: editable by the support rule otherwise"), Unused->CanEditChange(ShadowColorProperty), !bUnifiedDiffuse);
	}
#endif

	// Only the garbage collector may call BeginDestroy, which frees the slice through OnProfileDestroyed, so the test calls that
	// directly. When the collector later runs BeginDestroy, the repeated removal finds no slice and does nothing.
	ToonProfile::OnProfileDestroyed(*Profile);
	Profile->MarkAsGarbage();
	FlushRenderingCommands();
	const FAtlasView Destroyed = ReadAtlas(Profile);
	TestEqual(TEXT("Destroyed: default id"), Destroyed.ProfileId, 0.0f);

	FAtlasView DestroyedSlice;
	ENQUEUE_RENDER_COMMAND(ReadFreedToonProfileSlice)(
		[Slot = Added.Slot, &DestroyedSlice](FRHICommandListImmediate&)
		{
			const ToonProfile::FToonProfileAtlasVisualizationData Data = ToonProfile::GetToonProfileAtlasVisualizationData();
			if (Data.ToonProfileEntries.IsValidIndex(Slot))
			{
				DestroyedSlice.AssetName = Data.ToonProfileEntries[Slot].AssetName;
			}
		});
	FlushRenderingCommands();
	TestEqual(TEXT("Destroyed: the slice is marked deleted"), DestroyedSlice.AssetName, FString(TEXT("Deleted")));

	Unused->MarkAsGarbage();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
