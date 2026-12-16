// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ChaosVDTabsIDs.h"
#include "ChaosVDViewToolset.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Framework/Docking/TabManager.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Widgets/Docking/SDockTab.h"

namespace UE::ChaosVDToolset::Tests::View
{
	const TCHAR* ColorClass = TEXT("ChaosVDParticleVisualizationColorSettings");
	const TCHAR* DataDrawClass = TEXT("ChaosVDParticleVisualizationDebugDrawSettings");

	TSharedPtr<FJsonObject> Parse(const FString& Json)
	{
		TSharedPtr<FJsonObject> Object;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
		FJsonSerializer::Deserialize(Reader, Object);
		return Object;
	}

	TSharedPtr<FJsonObject> FindByName(const TSharedPtr<FJsonObject>& Parent, const TCHAR* ArrayField, const TCHAR* NameField, const FString& Name)
	{
		const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
		if (Parent.IsValid() && Parent->TryGetArrayField(ArrayField, Items))
		{
			for (const TSharedPtr<FJsonValue>& Item : *Items)
			{
				if (Item->AsObject()->GetStringField(NameField) == Name)
				{
					return Item->AsObject();
				}
			}
		}
		return nullptr;
	}

	TArray<FString> Strings(const TSharedPtr<FJsonObject>& Object, const TCHAR* Field)
	{
		TArray<FString> Result;
		if (Object.IsValid())
		{
			Object->TryGetStringArrayField(Field, Result);
		}
		return Result;
	}

	FString Value(const TCHAR* Class, const TCHAR* Property)
	{
		const TSharedPtr<FJsonObject> Listing = Parse(UChaosVDViewToolset::CvdListSettings(Class, Property));
		const TSharedPtr<FJsonObject> ClassEntry = FindByName(Listing, TEXT("Classes"), TEXT("Class"), Class);
		const TSharedPtr<FJsonObject> PropertyEntry = FindByName(ClassEntry, TEXT("Properties"), TEXT("Name"), Property);
		return PropertyEntry.IsValid() ? PropertyEntry->GetStringField(TEXT("Value")) : FString();
	}

	/** Restores a setting to the value it had when the scope began. */
	struct FScopedSettingRestore
	{
		FScopedSettingRestore(const TCHAR* InClass, const TCHAR* InProperty)
			: Class(InClass), Property(InProperty), Original(Value(InClass, InProperty))
		{
		}

		~FScopedSettingRestore()
		{
			UChaosVDViewToolset::CvdSetSetting(Class, Property, Original);
		}

		const TCHAR* Class;
		const TCHAR* Property;
		FString Original;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDViewListSettingsTest, "ChaosVDToolset.View.ListSettings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChaosVDViewListSettingsTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset::Tests::View;

	const TSharedPtr<FJsonObject> All = Parse(UChaosVDViewToolset::CvdListSettings(TEXT(""), TEXT("")));
	TestTrue(TEXT("unfiltered listing has the color settings"), FindByName(All, TEXT("Classes"), TEXT("Class"), ColorClass).IsValid());

	const TSharedPtr<FJsonObject> Colors = Parse(UChaosVDViewToolset::CvdListSettings(TEXT("VisualizationColor"), TEXT("")));
	const TSharedPtr<FJsonObject> ColorEntry = FindByName(Colors, TEXT("Classes"), TEXT("Class"), ColorClass);
	const TSharedPtr<FJsonObject> Mode = FindByName(ColorEntry, TEXT("Properties"), TEXT("Name"), TEXT("ParticleColorMode"));
	if (!TestTrue(TEXT("ParticleColorMode listed"), Mode.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("enum options include ClientServer"), Strings(Mode, TEXT("Options")).Contains(TEXT("ClientServer")));
	TestFalse(TEXT("class filter excludes other classes"), FindByName(Colors, TEXT("Classes"), TEXT("Class"), DataDrawClass).IsValid());

	const TSharedPtr<FJsonObject> Flags = Parse(UChaosVDViewToolset::CvdListSettings(DataDrawClass, TEXT("VisualizationFlags")));
	const TSharedPtr<FJsonObject> FlagsEntry = FindByName(FindByName(Flags, TEXT("Classes"), TEXT("Class"), DataDrawClass), TEXT("Properties"), TEXT("Name"), TEXT("ParticleDataVisualizationFlags"));
	if (!TestTrue(TEXT("private bitmask listed"), FlagsEntry.IsValid()))
	{
		return false;
	}
	const TArray<FString> FlagNames = Strings(FlagsEntry, TEXT("Flags"));
	TestTrue(TEXT("bitmask names include Velocity and EnableDraw"), FlagNames.Contains(TEXT("Velocity")) && FlagNames.Contains(TEXT("EnableDraw")));
	TestFalse(TEXT("hidden None flag is not listed"), FlagNames.Contains(TEXT("None")));
	TestFalse(TEXT("property filter excludes others"), FindByName(FindByName(Flags, TEXT("Classes"), TEXT("Class"), DataDrawClass), TEXT("Properties"), TEXT("Name"), TEXT("bShowDebugText")).IsValid());

	const TCHAR* GenericClass = TEXT("ChaosVDGenericDebugDrawSettings");
	const TSharedPtr<FJsonObject> Generic = Parse(UChaosVDViewToolset::CvdListSettings(GenericClass, TEXT("DebugDrawFlags")));
	const TSharedPtr<FJsonObject> GenericEntry = FindByName(FindByName(Generic, TEXT("Classes"), TEXT("Class"), GenericClass), TEXT("Properties"), TEXT("Name"), TEXT("DebugDrawFlags"));
	TestTrue(TEXT("enum declared in another module is still decoded"), Strings(GenericEntry, TEXT("Flags")).Contains(TEXT("DrawLines")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDViewSetEnumTest, "ChaosVDToolset.View.SetEnum",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChaosVDViewSetEnumTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset::Tests::View;
	FScopedSettingRestore Restore(ColorClass, TEXT("ParticleColorMode"));

	const TSharedPtr<FJsonObject> First = Parse(UChaosVDViewToolset::CvdSetSetting(ColorClass, TEXT("ParticleColorMode"), TEXT("State")));
	TestEqual(TEXT("set to State"), First->GetStringField(TEXT("Value")), TEXT("State"));
	const TSharedPtr<FJsonObject> Second = Parse(UChaosVDViewToolset::CvdSetSetting(ColorClass, TEXT("ParticleColorMode"), TEXT("ClientServer")));
	TestEqual(TEXT("old value reported"), Second->GetStringField(TEXT("OldValue")), TEXT("State"));
	TestEqual(TEXT("read back"), Value(ColorClass, TEXT("ParticleColorMode")), TEXT("ClientServer"));

	const TSharedPtr<FJsonObject> Bad = Parse(UChaosVDViewToolset::CvdSetSetting(ColorClass, TEXT("ParticleColorMode"), TEXT("Purple")));
	TestTrue(TEXT("bad enum value lists options"), Bad->GetStringField(TEXT("Error")).Contains(TEXT("ClientServer")));
	TestEqual(TEXT("bad value leaves setting unchanged"), Value(ColorClass, TEXT("ParticleColorMode")), TEXT("ClientServer"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDViewSetBitmaskTest, "ChaosVDToolset.View.SetBitmask",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChaosVDViewSetBitmaskTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset::Tests::View;
	const TCHAR* Property = TEXT("ParticleDataVisualizationFlags");
	FScopedSettingRestore Restore(DataDrawClass, Property);

	UChaosVDViewToolset::CvdSetSetting(DataDrawClass, Property, TEXT("Velocity|EnableDraw"));
	TestEqual(TEXT("absolute set"), Value(DataDrawClass, Property), TEXT("Velocity|EnableDraw"));

	UChaosVDViewToolset::CvdSetSetting(DataDrawClass, Property, TEXT("+Acceleration -Velocity"));
	TestEqual(TEXT("relative add and remove"), Value(DataDrawClass, Property), TEXT("Acceleration|EnableDraw"));

	UChaosVDViewToolset::CvdSetSetting(DataDrawClass, Property, TEXT("None"));
	TestEqual(TEXT("cleared"), Value(DataDrawClass, Property), TEXT("None"));

	const TSharedPtr<FJsonObject> Bad = Parse(UChaosVDViewToolset::CvdSetSetting(DataDrawClass, Property, TEXT("Velocity|Bogus")));
	TestTrue(TEXT("unknown flag lists flags"), Bad->GetStringField(TEXT("Error")).Contains(TEXT("AngularVelocity")));
	TestEqual(TEXT("unknown flag leaves setting unchanged"), Value(DataDrawClass, Property), TEXT("None"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDViewSetNestedTest, "ChaosVDToolset.View.SetNested",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChaosVDViewSetNestedTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset::Tests::View;
	FScopedSettingRestore RestoreBool(DataDrawClass, TEXT("bShowDebugText"));
	FScopedSettingRestore RestoreStruct(DataDrawClass, TEXT("ColorSettings"));

	UChaosVDViewToolset::CvdSetSetting(DataDrawClass, TEXT("bShowDebugText"), TEXT("true"));
	TestEqual(TEXT("bool set"), Value(DataDrawClass, TEXT("bShowDebugText")), TEXT("True"));

	const TSharedPtr<FJsonObject> Nested = Parse(UChaosVDViewToolset::CvdSetSetting(DataDrawClass, TEXT("ColorSettings.VelocityColor"), TEXT("(R=1,G=0,B=0,A=1)")));
	TestFalse(TEXT("nested member set without error"), Nested->HasField(TEXT("Error")));
	TestTrue(TEXT("nested value reads back"), Nested->GetStringField(TEXT("Value")).StartsWith(TEXT("(R=1.0")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDViewErrorsTest, "ChaosVDToolset.View.Errors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChaosVDViewErrorsTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset::Tests::View;

	const FString UnknownClass = Parse(UChaosVDViewToolset::CvdSetSetting(TEXT("ParticleVisualizationColor"), TEXT("ParticleColorMode"), TEXT("State")))->GetStringField(TEXT("Error"));
	TestTrue(TEXT("partial class name suggests the full name"), UnknownClass.Contains(ColorClass));

	const FString UnknownProperty = Parse(UChaosVDViewToolset::CvdSetSetting(ColorClass, TEXT("ColorMode"), TEXT("State")))->GetStringField(TEXT("Error"));
	TestTrue(TEXT("unknown property lists properties"), UnknownProperty.Contains(TEXT("ParticleColorMode")));

	const TSharedPtr<FJsonObject> Empty = Parse(UChaosVDViewToolset::CvdListSettings(TEXT("NoSuchSettingsClass"), TEXT("")));
	TestTrue(TEXT("unmatched class filter is an error"), Empty->HasField(TEXT("Error")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDViewWindowToolsTest, "ChaosVDToolset.View.WindowTools",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChaosVDViewWindowToolsTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset::Tests::View;

	const TSharedPtr<FJsonObject> State = Parse(UChaosVDViewToolset::CvdGetViewState(TEXT("Grid")));
	if (!TestTrue(TEXT("view state parses"), State.IsValid()))
	{
		return false;
	}
	const bool bWindowOpen = FGlobalTabmanager::Get()->FindExistingLiveTab(FChaosVDTabID::ChaosVisualDebuggerTab).IsValid();
	TestEqual(TEXT("bWindowOpen matches the tab manager"), State->GetBoolField(TEXT("bWindowOpen")), bWindowOpen);
	TestTrue(TEXT("show flag names are listed without a window"), FindByName(State, TEXT("ShowFlags"), TEXT("Name"), TEXT("Grid")).IsValid());

	// With a window open these calls would change its state, so the no-window errors are only checked without one.
	if (!bWindowOpen)
	{
		TestTrue(TEXT("data channel error names the window"), Parse(UChaosVDViewToolset::CvdSetDataChannel(TEXT("Default"), /* bEnabled = */ true))->GetStringField(TEXT("Error")).Contains(TEXT("CVD window")));
		TestTrue(TEXT("solver track error names the window"), Parse(UChaosVDViewToolset::CvdSetSolverTrackVisible(1, /* bVisible = */ false))->GetStringField(TEXT("Error")).Contains(TEXT("CVD window")));
	}
	TestTrue(TEXT("unknown show flag"), Parse(UChaosVDViewToolset::CvdSetShowFlag(TEXT("NoSuchFlag"), /* bEnabled = */ true))->GetStringField(TEXT("Error")).Contains(TEXT("NoSuchFlag")));
	TestTrue(TEXT("unknown viewport option lists options"), Parse(UChaosVDViewToolset::CvdSetViewportOption(TEXT("Zoom"), TEXT("1")))->GetStringField(TEXT("Error")).Contains(TEXT("FollowSelected")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDViewEmptyBitmaskTest, "ChaosVDToolset.View.EmptyBitmaskRefused",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FChaosVDViewEmptyBitmaskTest::RunTest(const FString& Parameters)
{
	using namespace UE::ChaosVDToolset::Tests::View;
	const TCHAR* Property = TEXT("ParticleDataVisualizationFlags");
	FScopedSettingRestore Restore(DataDrawClass, Property);

	UChaosVDViewToolset::CvdSetSetting(DataDrawClass, Property, TEXT("Velocity|EnableDraw"));
	const TSharedPtr<FJsonObject> Empty = Parse(UChaosVDViewToolset::CvdSetSetting(DataDrawClass, Property, TEXT("  ")));
	TestTrue(TEXT("An empty flag value is an error that names None"), Empty.IsValid() && Empty->GetStringField(TEXT("Error")).Contains(TEXT("None")));
	TestEqual(TEXT("An empty value leaves the flags unchanged"), Value(DataDrawClass, Property), TEXT("Velocity|EnableDraw"));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
