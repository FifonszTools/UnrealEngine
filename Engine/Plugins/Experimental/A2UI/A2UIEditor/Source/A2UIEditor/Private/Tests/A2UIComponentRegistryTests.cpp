// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "A2UICatalog.h"
#include "A2UISurfaceProvider.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Framework/Application/SlateApplication.h"
#include "IA2UIEditorModule.h"
#include "Internationalization/Text.h"
#include "Misc/ScopeExit.h"
#include "SA2UISurface.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Templates/SharedPointer.h"
#include "Templates/ValueOrError.h"
#include "Textures/SlateIcon.h"
#include "UObject/NameTypes.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWidget.h"

namespace A2UIComponentRegistryTestsPrivate
{

using namespace UE::A2UI;

static const FName SurfaceId("a2ui_component_registry_test");
static const FName EveryType("A2UIRegistryTestEvery");
static const FName ProviderType("A2UIRegistryTestProvider");
static const FName SurfaceType("A2UIRegistryTestSurface");

/** A builder that leaves its name in Drawn, to tell which registration of a type a catalog kept. */
static FA2UIComponentBuilder MakeBuilder(const TSharedRef<FString>& Drawn, const TCHAR* Name)
{
	return [Drawn, Name = FString(Name)](const FA2UIBuildContext&) -> TSharedRef<SWidget>
	{
		*Drawn = Name;
		return SNullWidget::NullWidget;
	};
}

/** A provider that registers ProviderType, and EveryType over the one registered for every surface. */
class FRegistryTestProvider : public IA2UISurfaceProvider
{
public:
	explicit FRegistryTestProvider(const TSharedRef<FString>& InDrawn)
		: Drawn(InDrawn)
	{
	}

	virtual FName GetSurfaceId() const override { return SurfaceId; }
	virtual FString GetKeyField() const override { return TEXT("subject"); }
	virtual FText GetDisplayName() const override { return FText::GetEmpty(); }
	virtual FSlateIcon GetIcon() const override { return FSlateIcon(); }
	virtual FName GetMenuName() const override { return NAME_None; }
	virtual FName GetMenuSection() const override { return NAME_None; }
	virtual FString GetDefaultLayoutFilename() const override { return FString(); }
	virtual FString GetActionsDirectory() const override { return FString(); }
	virtual FString GetAuthoringGuideText() const override { return FString(); }
	virtual TValueOrError<TSharedRef<FJsonObject>, FString> BuildDataModel(const FString& Key, const TArray<FString>& ValuePaths) const override
	{
		return MakeValue(MakeShared<FJsonObject>());
	}
	virtual void ApplyNewFieldName(FJsonObject& DataModel, const FString& NewFieldName) const override {}
	virtual FString DescribeActionError(const FString& ErrorText) const override { return ErrorText; }
	virtual FString GetTextSummary(const FString& Key, const FJsonObject& DataModel) const override { return Key; }
	virtual void RegisterComponents(FA2UICatalog& Catalog) const override
	{
		Catalog.Register(ProviderType, MakeBuilder(Drawn, TEXT("provider")));
		Catalog.Register(EveryType, MakeBuilder(Drawn, TEXT("provider")));
	}
	virtual void RunInActionScope(const FString& Key, const FText& Description, TFunctionRef<bool()> Action) const override { Action(); }
	virtual bool FindKeyLayout(const FString& Key, FA2UIKeyLayout& OutLayout) const override { return false; }

private:
	TSharedRef<FString> Drawn;
};

/** Draws one component of the type with the catalog and answers the name its builder left, empty when none ran. */
static FString DrawType(const TSharedRef<FA2UICatalog>& Catalog, const TSharedRef<FString>& Drawn, FName ComponentType)
{
	Drawn->Reset();
	TArray<TSharedPtr<FJsonValue>> Components;
	const FString LayoutText = FString::Printf(TEXT(R"json([{"id":"root","component":"%s"}])json"), *ComponentType.ToString());
	if (FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(LayoutText), Components))
	{
		const TSharedRef<SA2UISurface> Surface = SNew(SA2UISurface).Catalog(Catalog);
		Surface->SetSurface(Components, MakeShared<FJsonObject>());
	}
	return *Drawn;
}

} // namespace A2UIComponentRegistryTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UIComponentRegistryTest, "System.A2UIEditor.Components.Registry", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UIComponentRegistryTest::RunTest(const FString& Parameters)
{
	using namespace A2UIComponentRegistryTestsPrivate;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the component registry test draws with a surface."));
		return true;
	}

	IA2UIEditorModule& Module = IA2UIEditorModule::Get();
	const TSharedRef<FString> Drawn = MakeShared<FString>();
	const FRegistryTestProvider Provider(Drawn);

	Module.RegisterComponent(EveryType, MakeBuilder(Drawn, TEXT("every")));
	Module.SetSurfaceComponents(SurfaceId, [Drawn](FA2UICatalog& Catalog)
	{
		Catalog.Register(SurfaceType, MakeBuilder(Drawn, TEXT("surface")));
		Catalog.Register(ProviderType, MakeBuilder(Drawn, TEXT("surface")));
	});
	ON_SCOPE_EXIT
	{
		Module.UnregisterComponent(EveryType);
		Module.SetSurfaceComponents(SurfaceId, nullptr);
	};

	const TSharedRef<FA2UICatalog> NoSurface = MakeShared<FA2UICatalog>();
	Module.BuildSurfaceCatalog(*NoSurface, nullptr);
	TestTrue(TEXT("Without a surface, the catalog has the basic components"), NoSurface->Contains(TEXT("Column")));
	TestTrue(TEXT("and the editor's"), NoSurface->Contains(TEXT("MeshViewport")));
	TestEqual(TEXT("and the type registered for every surface"), DrawType(NoSurface, Drawn, EveryType), FString(TEXT("every")));
	TestFalse(TEXT("but not a surface's own type"), NoSurface->Contains(SurfaceType));
	TestFalse(TEXT("nor its provider's"), NoSurface->Contains(ProviderType));

	const TSharedRef<FA2UICatalog> OfSurface = MakeShared<FA2UICatalog>();
	Module.BuildSurfaceCatalog(*OfSurface, &Provider);
	TestEqual(TEXT("The surface's catalog has the surface's own type"), DrawType(OfSurface, Drawn, SurfaceType), FString(TEXT("surface")));
	TestEqual(TEXT("The provider replaces a type registered for every surface"), DrawType(OfSurface, Drawn, EveryType), FString(TEXT("provider")));
	TestEqual(TEXT("The surface's own components replace the provider's"), DrawType(OfSurface, Drawn, ProviderType), FString(TEXT("surface")));

	Module.UnregisterComponent(EveryType);
	Module.SetSurfaceComponents(SurfaceId, nullptr);
	const TSharedRef<FA2UICatalog> Afterwards = MakeShared<FA2UICatalog>();
	Module.BuildSurfaceCatalog(*Afterwards, &Provider);
	TestFalse(TEXT("Taken away, the surface's own type is gone from a catalog filled afterwards"), Afterwards->Contains(SurfaceType));
	TestEqual(TEXT("and the provider's types are its own again"), DrawType(Afterwards, Drawn, ProviderType), FString(TEXT("provider")));
	TestTrue(TEXT("A catalog filled earlier keeps what it had"), OfSurface->Contains(SurfaceType));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
