// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "A2UICatalog.h"
#include "A2UIClipboard.h"
#include "A2UIDataComponents.h"
#include "A2UIDataModel.h"
#include "A2UIPointerTestWindow.h"
#include "A2UIRowDrag.h"
#include "A2UISyntax.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Framework/Application/SlateApplication.h"
#include "Input/DragAndDrop.h"
#include "Internationalization/Text.h"
#include "SA2UISurface.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Templates/SharedPointer.h"
#include "Widgets/Input/SEditableText.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWidget.h"
#include "Widgets/Text/SMultiLineEditableText.h"

namespace UE::A2UI::Tests
{

static TSharedPtr<FJsonValue> ParseJson(const FString& Text)
{
	TSharedPtr<FJsonValue> Value;
	FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Value);
	return Value;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISlateBindingsTest, "System.A2UIEditor.Slate.Bindings", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISlateBindingsTest::RunTest(const FString& Parameters)
{
	const TSharedPtr<FJsonValue> Root = ParseJson(TEXT(R"json({"classPath":"/A/b","message":"","fields":[{"name":"Count","valueText":"3","elements":[{"name":"R"}]},{"name":"Speed","valueText":"2.5"}],"values":{"Front.Color":{"valueText":"color{}"}}})json"));
	if (!TestTrue(TEXT("The fixture parses"), Root.IsValid() && Root->Type == EJson::Object))
	{
		return false;
	}

	FA2UIDataModel Model(Root->AsObject().ToSharedRef());
	TestEqual(TEXT("An absolute path resolves"), Model.Resolve(TEXT("/classPath"))->AsString(), FString(TEXT("/A/b")));
	TestEqual(TEXT("An array index resolves"), Model.Resolve(TEXT("/fields/1/name"))->AsString(), FString(TEXT("Speed")));
	TestEqual(TEXT("A dotted key resolves"), Model.Resolve(TEXT("/values/Front.Color/valueText"))->AsString(), FString(TEXT("color{}")));
	TestFalse(TEXT("A missing path is null"), Model.Resolve(TEXT("/fields/7/name")).IsValid());
	TestEqual(TEXT("A relative path joins its scope"), FA2UIDataModel::JoinPath(TEXT("/fields/0"), TEXT("valueText")), FString(TEXT("/fields/0/valueText")));
	TestEqual(TEXT("An absolute path ignores its scope"), FA2UIDataModel::JoinPath(TEXT("/fields/0"), TEXT("/classPath")), FString(TEXT("/classPath")));
	TestEqual(TEXT("The root scope joins"), FA2UIDataModel::JoinPath(FString(), TEXT("message")), FString(TEXT("/message")));
	TestEqual(TEXT("Arrays count"), Model.CountArray(TEXT("/fields")), 2);
	TestEqual(TEXT("A nested array counts"), Model.CountArray(TEXT("/fields/0/elements")), 1);
	TestEqual(TEXT("A non-array does not count"), Model.CountArray(TEXT("/classPath")), INDEX_NONE);

	const TSharedPtr<FJsonValue> Binding = ParseJson(TEXT(R"json({"path":"valueText"})json"));
	FString BoundPath;
	TestTrue(TEXT("A path object is a binding"), FA2UIDataModel::IsBinding(Binding, BoundPath) && BoundPath == TEXT("valueText"));
	TestFalse(TEXT("A literal is not a binding"), FA2UIDataModel::IsBinding(MakeShared<FJsonValueString>(TEXT("x")), BoundPath));
	TestEqual(TEXT("A binding resolves in its scope"), Model.ResolveProperty(Binding, TEXT("/fields/0"))->AsString(), FString(TEXT("3")));
	TestEqual(TEXT("A literal resolves to itself"), Model.ResolveProperty(MakeShared<FJsonValueString>(TEXT("x")), TEXT("/fields/0"))->AsString(), FString(TEXT("x")));

	Model.Set(TEXT("/fields/0/bIsInherited"), MakeShared<FJsonValueBoolean>(true));
	const TSharedPtr<FJsonValue> NotInherited = ParseJson(TEXT(R"json({"call":"not","args":{"value":{"path":"bIsInherited"}}})json"));
	TestTrue(TEXT("A function call is dynamic"), FA2UIDataModel::IsDynamic(NotInherited) && FA2UIDataModel::IsDynamic(Binding));
	TestFalse(TEXT("A literal is not dynamic"), FA2UIDataModel::IsDynamic(MakeShared<FJsonValueBoolean>(true)));
	TArray<TPair<FString, TSharedPtr<FJsonValue>>> Reads;
	TestFalse(TEXT("not negates a bound value"), Model.ResolveProperty(NotInherited, TEXT("/fields/0"), &Reads)->AsBool());
	TestTrue(TEXT("A call reports the paths it read"), Reads.Num() == 1 && Reads[0].Key == TEXT("/fields/0/bIsInherited"));
	TestTrue(TEXT("not of a missing value is true"), Model.ResolveProperty(NotInherited, TEXT("/fields/1"))->AsBool());
	const TSharedPtr<FJsonValue> AndCall = ParseJson(TEXT(R"json({"call":"and","args":{"values":[true,{"call":"not","args":{"value":{"path":"bIsInherited"}}}]}})json"));
	const TSharedPtr<FJsonValue> OrCall = ParseJson(TEXT(R"json({"call":"or","args":{"values":[false,{"path":"bIsInherited"}]}})json"));
	TestFalse(TEXT("and is false when one value is false"), Model.ResolveProperty(AndCall, TEXT("/fields/0"))->AsBool());
	TestTrue(TEXT("and is true when every value is true"), Model.ResolveProperty(AndCall, TEXT("/fields/1"))->AsBool());
	TestTrue(TEXT("or is true when one value is true"), Model.ResolveProperty(OrCall, TEXT("/fields/0"))->AsBool());
	TestFalse(TEXT("An unknown function resolves to nothing"), Model.ResolveProperty(ParseJson(TEXT(R"json({"call":"dance"})json")), FString()).IsValid());
	const TSharedPtr<FJsonValue> EqualsCall = ParseJson(TEXT(R"json({"call":"equals","args":{"values":[{"path":"name"},"Count"]}})json"));
	TestTrue(TEXT("equals compares a bound value"), Model.ResolveProperty(EqualsCall, TEXT("/fields/0"))->AsBool());
	TestFalse(TEXT("equals is false for a different value"), Model.ResolveProperty(EqualsCall, TEXT("/fields/1"))->AsBool());
	TestFalse(TEXT("equals is false against a missing value"), Model.ResolveProperty(ParseJson(TEXT(R"json({"call":"equals","args":{"values":[{"path":"/nowhere"},""]}})json")), FString())->AsBool());
	const TSharedPtr<FJsonValue> IfCall = ParseJson(TEXT(R"json({"call":"if","args":{"condition":{"path":"bIsInherited"},"then":"Icons.Check","else":12}})json"));
	TestEqual(TEXT("if picks then"), Model.ResolveProperty(IfCall, TEXT("/fields/0"))->AsString(), FString(TEXT("Icons.Check")));
	TestEqual(TEXT("if picks else"), Model.ResolveProperty(IfCall, TEXT("/fields/1"))->AsNumber(), 12.0);
	TestTrue(TEXT("contains finds a substring"), Model.ResolveProperty(ParseJson(TEXT(R"json({"call":"contains","args":{"value":{"path":"name"},"search":"oun"}})json")), TEXT("/fields/0"))->AsBool());
	TestFalse(TEXT("contains misses a different text"), Model.ResolveProperty(ParseJson(TEXT(R"json({"call":"contains","args":{"value":{"path":"name"},"search":"xyz"}})json")), TEXT("/fields/0"))->AsBool());
	TestTrue(TEXT("contains is true for a missing search"), Model.ResolveProperty(ParseJson(TEXT(R"json({"call":"contains","args":{"value":{"path":"name"},"search":{"path":"/nowhere"}}})json")), TEXT("/fields/0"))->AsBool());
	const TSharedPtr<FJsonValue> LookupCall = ParseJson(TEXT(R"json({"call":"lookup","args":{"key":{"path":"name"},"table":{"Count":"#FF0000"},"default":"#000000"}})json"));
	TestEqual(TEXT("lookup finds the key"), Model.ResolveProperty(LookupCall, TEXT("/fields/0"))->AsString(), FString(TEXT("#FF0000")));
	TestEqual(TEXT("lookup falls back to default"), Model.ResolveProperty(LookupCall, TEXT("/fields/1"))->AsString(), FString(TEXT("#000000")));
	{
		FA2UIScopedTestClipboard TestClipboard;
		CopyToClipboard(TEXT("from the clipboard"));
		TestEqual(TEXT("clipboard reads the clipboard"), Model.ResolveProperty(ParseJson(TEXT(R"json({"call":"clipboard"})json")), FString())->AsString(), FString(TEXT("from the clipboard")));
	}
	TestEqual(TEXT("count measures an array"), Model.ResolveProperty(ParseJson(TEXT(R"json({"call":"count","args":{"value":{"path":"/fields"}}})json")), FString())->AsNumber(), 2.0);
	TestEqual(TEXT("count of a non-array is zero"), Model.ResolveProperty(ParseJson(TEXT(R"json({"call":"count","args":{"value":{"path":"/classPath"}}})json")), FString())->AsNumber(), 0.0);
	TestEqual(TEXT("concat joins text, skipping missing values"), Model.ResolveProperty(ParseJson(TEXT(R"json({"call":"concat","args":{"values":["var ",{"path":"name"},{"path":"/nowhere"},":int"]}})json")), TEXT("/fields/0"))->AsString(), FString(TEXT("var Count:int")));

	TestEqual(TEXT("A keyed segment finds the item by its key"), Model.Resolve(TEXT("/fields/#name=Speed/valueText"))->AsString(), FString(TEXT("2.5")));
	TestFalse(TEXT("A key no item has resolves to nothing"), Model.Resolve(TEXT("/fields/#name=Nope/valueText")).IsValid());
	TArray<FString> ItemScopes;
	Model.GetItemScopes(TEXT("/fields"), TEXT("name"), ItemScopes);
	TestTrue(TEXT("Keyed items get keyed scopes"), ItemScopes.Num() == 2 && ItemScopes[1] == TEXT("/fields/#name=Speed"));
	Model.GetItemScopes(TEXT("/fields"), FString(), ItemScopes);
	TestTrue(TEXT("Unkeyed items get index scopes"), ItemScopes.Num() == 2 && ItemScopes[1] == TEXT("/fields/1"));
	TestTrue(TEXT("Setting through a keyed segment works"), Model.Set(TEXT("/fields/#name=Speed/valueText"), MakeShared<FJsonValueString>(TEXT("3.5"))) && Model.Resolve(TEXT("/fields/1/valueText"))->AsString() == TEXT("3.5"));
	TestTrue(TEXT("Setting through an object works"), Model.Set(TEXT("/fields/0/valueText"), MakeShared<FJsonValueString>(TEXT("9"))));
	TestEqual(TEXT("The set value reads back"), Model.Resolve(TEXT("/fields/0/valueText"))->AsString(), FString(TEXT("9")));
	TestTrue(TEXT("Setting an array element works"), Model.Set(TEXT("/fields/1"), MakeShared<FJsonValueString>(TEXT("gone"))));
	TestEqual(TEXT("The element reads back"), Model.Resolve(TEXT("/fields/1"))->AsString(), FString(TEXT("gone")));
	TestTrue(TEXT("Setting under a missing object key creates it"), Model.Set(TEXT("/nowhere/x"), MakeShared<FJsonValueString>(TEXT("x"))) && Model.Resolve(TEXT("/nowhere/x"))->AsString() == TEXT("x"));
	TestFalse(TEXT("Setting under a missing array item fails"), Model.Set(TEXT("/fields/9/x"), MakeShared<FJsonValueString>(TEXT("x"))));
	TestEqual(TEXT("format rounds a number"), Model.ResolveProperty(ParseJson(TEXT(R"json({"call":"format","args":{"value":0.5,"decimals":3}})json")), FString())->AsString(), FString(TEXT("0.500")));
	TestEqual(TEXT("format passes text through"), Model.ResolveProperty(ParseJson(TEXT(R"json({"call":"format","args":{"value":{"path":"/classPath"},"decimals":1}})json")), FString())->AsString(), FString(TEXT("/A/b")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISlateSyntaxTest, "System.A2UIEditor.Slate.Syntax", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISlateSyntaxTest::RunTest(const FString& Parameters)
{
	const TSharedPtr<FJsonValue> Colors = ParseJson(TEXT(R"json({"Type":"#FF0000"})json"));
	const FVerseSyntaxHighlighterMarshaller::FSyntaxTextStyle Defaults = MakeVerseSyntaxTextStyle(nullptr);
	const FVerseSyntaxHighlighterMarshaller::FSyntaxTextStyle Recoloured = MakeVerseSyntaxTextStyle(Colors->AsObject().Get());
	TestEqual(TEXT("syntaxColors recolours the class it names"), Recoloured.TypeKeywordTextStyle.ColorAndOpacity.GetSpecifiedColor(), FLinearColor(FColor::FromHex(TEXT("#FF0000"))));
	TestEqual(TEXT("syntaxColors leaves the other classes alone"), Recoloured.StringTextStyle.ColorAndOpacity.GetSpecifiedColor(), Defaults.StringTextStyle.ColorAndOpacity.GetSpecifiedColor());

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the widget half of the syntax test needs an editor."));
		return true;
	}

	const TSharedPtr<FJsonValue> Layout = ParseJson(TEXT(R"json([
{"id":"root","component":"Column","children":["snippet","source","plain"]},
{"id":"snippet","component":"CodeText","syntax":"verse","syntaxColors":{"Type":"#FF0000"},"font":"regular","text":{"path":"/code"}},
{"id":"source","component":"TextField","variant":"longText","syntax":"verse","readOnly":true,"value":{"path":"/code"}},
{"id":"plain","component":"CodeText","syntax":"cobol","text":{"path":"/code"}}
])json"));
	const TSharedPtr<FJsonValue> Model = ParseJson(TEXT(R"json({"code":"Count<public>:int = 1 # a comment"})json"));
	const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
	if (!TestTrue(TEXT("The layout parses"), Layout.IsValid() && Layout->TryGetArray(Components) && Model.IsValid()) || Components == nullptr)
	{
		return false;
	}

	const TSharedRef<FA2UICatalog> Catalog = MakeShared<FA2UICatalog>();
	FA2UICatalog::RegisterBasicComponents(*Catalog);
	TestTrue(TEXT("The basic catalog knows CodeText"), Catalog->Contains(TEXT("CodeText")));
	const TSharedRef<SA2UISurface> Surface = SNew(SA2UISurface).Catalog(Catalog);
	Surface->SetSurface(*Components, Model->AsObject().ToSharedRef());

	for (const TCHAR* Id : { TEXT("snippet"), TEXT("plain") })
	{
		const TSharedPtr<SWidget> Widget = Surface->FindBuiltWidget(Id, FString());
		if (TestTrue(FString::Printf(TEXT("%s builds as a read-only text"), Id), Widget.IsValid() && Widget->GetType() == TEXT("SMultiLineEditableText")))
		{
			TestEqual(FString::Printf(TEXT("%s keeps its text"), Id), StaticCastSharedPtr<SMultiLineEditableText>(Widget)->GetText().ToString(), FString(TEXT("Count<public>:int = 1 # a comment")));
		}
	}
	TestTrue(TEXT("A highlighted long text builds"), Surface->FindBuiltWidget(TEXT("source"), FString()).IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISlateBarsTest, "System.A2UIEditor.Slate.Bars", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISlateBarsTest::RunTest(const FString& Parameters)
{
	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the bars test needs an editor."));
		return true;
	}

	const TSharedPtr<FJsonValue> Layout = ParseJson(TEXT(R"json([
{"id":"root","component":"Column","children":["bar","menubar"]},
{"id":"bar","component":"ToolBar","style":"AssetEditorToolbar","items":[{"icon":"AssetEditor.SaveAsset","label":"Save","enabled":{"path":"/canSave"},"action":{"event":{"name":"save","context":{"classPath":{"path":"/classPath"}}}}},{"separator":true},{"child":"title"}]},
{"id":"title","component":"Text","text":{"path":"/classPath"}},
{"id":"menubar","component":"MenuBar","menus":[{"label":"File","items":[{"label":"Save","action":{"event":{"name":"save","context":{"classPath":{"path":"/classPath"}}}}},{"separator":true},{"window":true}]}]}
])json"));
	const TSharedPtr<FJsonValue> Model = ParseJson(TEXT(R"json({"classPath":"/A/b","canSave":false})json"));
	const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
	if (!TestTrue(TEXT("The layout parses"), Layout.IsValid() && Layout->TryGetArray(Components) && Model.IsValid()) || Components == nullptr)
	{
		return false;
	}

	const TSharedRef<FA2UICatalog> Catalog = MakeShared<FA2UICatalog>();
	FA2UICatalog::RegisterBasicComponents(*Catalog);
	TestTrue(TEXT("The basic catalog knows ToolBar"), Catalog->Contains(TEXT("ToolBar")));
	TestTrue(TEXT("The basic catalog knows MenuBar"), Catalog->Contains(TEXT("MenuBar")));

	FString LastName;
	TSharedPtr<FJsonObject> LastContext;
	const TSharedRef<SA2UISurface> Surface = SNew(SA2UISurface)
		.Catalog(Catalog)
		.OnAction_Lambda([&LastName, &LastContext](const FString& Name, const TSharedRef<FJsonObject>& Context)
		{
			LastName = Name;
			LastContext = Context;
		});
	Surface->SetSurface(*Components, Model->AsObject().ToSharedRef());

	TestTrue(TEXT("The toolbar builds"), Surface->FindBuiltWidget(TEXT("bar"), FString()).IsValid());
	TestTrue(TEXT("The menu bar builds"), Surface->FindBuiltWidget(TEXT("menubar"), FString()).IsValid());
	TestTrue(TEXT("A toolbar child item builds its component"), Surface->FindBuiltWidget(TEXT("title"), FString()).IsValid());

	TestTrue(TEXT("A toolbar item's action dispatches by path"), Surface->TriggerAction(TEXT("bar"), FString(), TEXT("items/0/action")));
	TestEqual(TEXT("The toolbar action arrives"), LastName, FString(TEXT("save")));
	TestTrue(TEXT("The toolbar action's context resolves"), LastContext.IsValid() && LastContext->GetStringField(TEXT("classPath")) == TEXT("/A/b"));
	LastName.Reset();
	TestTrue(TEXT("A menu item's action dispatches by path"), Surface->TriggerAction(TEXT("menubar"), FString(), TEXT("menus/0/items/0/action")));
	TestEqual(TEXT("The menu action arrives"), LastName, FString(TEXT("save")));
	TestFalse(TEXT("A separator has no action"), Surface->TriggerAction(TEXT("bar"), FString(), TEXT("items/1/action")));
	TestFalse(TEXT("A path past the items fails"), Surface->TriggerAction(TEXT("bar"), FString(), TEXT("items/9/action")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISlateUnitsTest, "System.A2UIEditor.Slate.Units", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISlateUnitsTest::RunTest(const FString& Parameters)
{
	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the units test needs an editor."));
		return true;
	}

	const TSharedRef<FA2UICatalog> Catalog = MakeShared<FA2UICatalog>();
	FA2UICatalog::RegisterBasicComponents(*Catalog);
	const auto MakeSurface = [this, &Catalog](const TCHAR* LayoutText, const TCHAR* ModelText) -> TSharedPtr<SA2UISurface>
	{
		const TSharedPtr<FJsonValue> Layout = ParseJson(LayoutText);
		const TSharedPtr<FJsonValue> Model = ParseJson(ModelText);
		const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
		if (!TestTrue(TEXT("The layout parses"), Layout.IsValid() && Layout->TryGetArray(Components) && Model.IsValid()) || Components == nullptr)
		{
			return nullptr;
		}

		const TSharedRef<SA2UISurface> Surface = SNew(SA2UISurface).Catalog(Catalog);
		Surface->SetSurface(*Components, Model->AsObject().ToSharedRef());
		return Surface;
	};
	const auto TickSurface = [](const TSharedRef<SA2UISurface>& Surface)
	{
		Surface->Tick(FGeometry(), 0.0, 0.0f);
	};

	if (const TSharedPtr<SA2UISurface> Surface = MakeSurface(TEXT(R"json([
{"id":"root","component":"Column","children":["inner","row_list"]},
{"id":"inner","component":"Column","children":["root"]},
{"id":"row_list","component":"Column","children":{"path":"/items","componentId":"row"}},
{"id":"row","component":"Column","children":{"path":"/items","componentId":"row"}}
])json"), TEXT(R"json({"items":[{"name":"A"}]})json")))
	{
		TestTrue(TEXT("A component that contains itself still builds"), Surface->FindBuiltWidget(TEXT("inner"), FString()).IsValid());
		TestTrue(TEXT("A template whose absolute path brings it back to its own scope still builds"), Surface->FindBuiltWidget(TEXT("row"), TEXT("/items/0")).IsValid());
	}

	if (const TSharedPtr<SA2UISurface> Surface = MakeSurface(TEXT(R"json([
{"id":"root","component":"ChoicePicker","options":{"path":"/options"},"value":{"path":"/choice"}}
])json"), TEXT(R"json({"choice":"a","options":[{"label":"A","value":"a"}]})json")))
	{
		const TSharedPtr<SWidget> Before = Surface->FindBuiltWidget(TEXT("root"), FString());
		Surface->SetModelValue(TEXT("/options/0/label"), MakeShared<FJsonValueString>(TEXT("Renamed")));
		TickSurface(Surface.ToSharedRef());
		TestTrue(TEXT("Setting a value inside an array a component read rebuilds it"), Before.IsValid() && Surface->FindBuiltWidget(TEXT("root"), FString()) != Before);
	}

	if (const TSharedPtr<SA2UISurface> Surface = MakeSurface(TEXT(R"json([
{"id":"root","component":"ChoicePicker","options":{"path":"/options"},"value":{"path":"/choice"}}
])json"), TEXT(R"json({"choice":"a","options":[{"label":"A","value":"a"}]})json")))
	{
		const TSharedPtr<SWidget> Before = Surface->FindBuiltWidget(TEXT("root"), FString());
		Surface->BeginExternalEdit();
		TestTrue(TEXT("An external edit counts as editing"), Surface->IsEditing());
		Surface->SetModelValue(TEXT("/options/0/label"), MakeShared<FJsonValueString>(TEXT("Renamed")));
		TickSurface(Surface.ToSharedRef());
		TestTrue(TEXT("A write during an external edit keeps the widget"), Before.IsValid() && Surface->FindBuiltWidget(TEXT("root"), FString()) == Before);
		Surface->EndExternalEdit();
		TestFalse(TEXT("Ending the external edit stops editing"), Surface->IsEditing());
		TickSurface(Surface.ToSharedRef());
		TestTrue(TEXT("The rebuild held by the external edit runs on the next tick"), Surface->FindBuiltWidget(TEXT("root"), FString()) != Before);
	}

	if (const TSharedPtr<SA2UISurface> Surface = MakeSurface(TEXT(R"json([
{"id":"root","component":"Column","children":["keyed","unkeyed"]},
{"id":"keyed","component":"Column","children":{"path":"/items","componentId":"item","key":"name"}},
{"id":"unkeyed","component":"Column","children":{"path":"/items","componentId":"item"}},
{"id":"item","component":"Text","text":{"path":"name"}}
])json"), TEXT(R"json({"items":[{"name":"A"},{"name":"B"}]})json")))
	{
		const TSharedPtr<SWidget> Before = Surface->FindBuiltWidget(TEXT("root"), FString());
		Surface->SetModelValue(TEXT("/items"), ParseJson(TEXT(R"json([{"name":"B"},{"name":"A"}])json")));
		TickSurface(Surface.ToSharedRef());
		TestTrue(TEXT("Reordering an array shown by a keyed and an unkeyed template rebuilds their unit"), Before.IsValid() && Surface->FindBuiltWidget(TEXT("root"), FString()) != Before);
	}
	return true;
}

static bool RunTreeDragChecks(FAutomationTestBase& Test);

/** The first widget of Type under Widget, Widget included, depth first. */
static TSharedPtr<SWidget> FindWidgetOfType(const TSharedPtr<SWidget>& Widget, FName Type)
{
	if (!Widget.IsValid())
	{
		return nullptr;
	}
	if (Widget->GetType() == Type)
	{
		return Widget;
	}

	FChildren* Children = Widget->GetChildren();
	for (int32 Index = 0; Children != nullptr && Index < Children->Num(); ++Index)
	{
		if (const TSharedPtr<SWidget> Found = FindWidgetOfType(Children->GetChildAt(Index), Type))
		{
			return Found;
		}
	}
	return nullptr;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISlateTreeTest, "System.A2UIEditor.Slate.Tree", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISlateTreeTest::RunTest(const FString& Parameters)
{
	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the tree test needs an editor."));
		return true;
	}

	const TSharedPtr<FJsonValue> Layout = ParseJson(TEXT(R"json([
{"id":"root","component":"Column","children":["tree"]},
{"id":"tree","component":"Tree","children":{"path":"/states","componentId":"row","key":"key"},
	"selection":{"path":"/ui/selectedState"},"action":{"event":{"name":"picked","context":{"state":{"path":"id"}}}},
	"clickAction":{"event":{"name":"clicked","context":{"state":{"path":"id"}}}}},
{"id":"row","component":"Text","text":{"path":"name"}}
])json"));
	const auto MakeModel = [](const TCHAR* Extra)
	{
		return ParseJson(FString::Printf(TEXT(R"json({"states":[
{"key":"m","id":"/a/m","parentId":"","name":"machine"},
{"key":"s1","id":"/a/s1","parentId":"/a/m","name":"s1"},
{"key":"s2","id":"/a/s2","parentId":"/a/s1","name":"s2"},
{"key":"s3","id":"/a/s3","parentId":"/a/m","name":"s3"}%s]})json"), Extra));
	};
	const TSharedPtr<FJsonValue> Model = MakeModel(TEXT(""));
	const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
	if (!TestTrue(TEXT("The layout parses"), Layout.IsValid() && Layout->TryGetArray(Components) && Model.IsValid()) || Components == nullptr)
	{
		return false;
	}

	const TSharedRef<FA2UICatalog> Catalog = MakeShared<FA2UICatalog>();
	FA2UICatalog::RegisterBasicComponents(*Catalog);
	TestTrue(TEXT("The basic catalog knows Tree"), Catalog->Contains(TEXT("Tree")));

	FString LastName;
	TSharedPtr<FJsonObject> LastContext;
	const TSharedRef<SA2UISurface> Surface = SNew(SA2UISurface)
		.Catalog(Catalog)
		.OnAction_Lambda([&LastName, &LastContext](const FString& Name, const TSharedRef<FJsonObject>& Context)
		{
			LastName = Name;
			LastContext = Context;
		});
	Surface->SetSurface(*Components, Model->AsObject().ToSharedRef());

	const auto FindTree = [&Surface]() -> TSharedPtr<SA2UITree>
	{
		return StaticCastSharedPtr<SA2UITree>(FindWidgetOfType(Surface->FindBuiltWidget(TEXT("tree"), FString()), TEXT("SA2UITree")));
	};
	TSharedPtr<SA2UITree> Tree = FindTree();
	if (!TestTrue(TEXT("The tree builds"), Tree.IsValid()))
	{
		return false;
	}

	TestEqual(TEXT("Rows come in document order under their parents"), FString::Join(Tree->GetRowIds(), TEXT(",")), FString(TEXT("/a/m,/a/s1,/a/s2,/a/s3")));
	TestEqual(TEXT("The machine is at depth 0"), Tree->GetRowDepth(TEXT("/a/m")), 0);
	TestEqual(TEXT("A root state is at depth 1"), Tree->GetRowDepth(TEXT("/a/s1")), 1);
	TestEqual(TEXT("A child state is at depth 2"), Tree->GetRowDepth(TEXT("/a/s2")), 2);
	TestTrue(TEXT("Every row starts expanded"), Tree->IsRowExpanded(TEXT("/a/m")) && Tree->IsRowExpanded(TEXT("/a/s1")));
	TestTrue(TEXT("Each row builds its template in its own scope"), Surface->FindBuiltWidget(TEXT("row"), TEXT("/states/#key=s2")).IsValid());

	TestTrue(TEXT("A row is picked"), Tree->SelectRow(TEXT("/a/s2")));
	const TSharedPtr<FJsonValue> Selected = Surface->GetModel()->Resolve(TEXT("/ui/selectedState"));
	TestEqual(TEXT("The pick is written to the bound path"), Selected.IsValid() ? Selected->AsString() : FString(), FString(TEXT("/a/s2")));
	TestEqual(TEXT("The pick fires the action"), LastName, FString(TEXT("picked")));
	TestTrue(TEXT("The action resolves in the picked row's scope"), LastContext.IsValid() && LastContext->GetStringField(TEXT("state")) == TEXT("/a/s2"));

	TestTrue(TEXT("The row already picked is clicked"), Tree->ClickRow(TEXT("/a/s2")));
	TestEqual(TEXT("A click fires the click action, which a pick alone does not"), LastName, FString(TEXT("clicked")));
	TestTrue(TEXT("The click action resolves in the clicked row's scope"), LastContext.IsValid() && LastContext->GetStringField(TEXT("state")) == TEXT("/a/s2"));
	TestFalse(TEXT("An unknown row is not clicked"), Tree->ClickRow(TEXT("/a/none")));

	Tree->SetRowExpanded(TEXT("/a/s1"), false);
	Surface->SetDataModel(MakeModel(TEXT(R"json(,{"key":"s4","id":"/a/s4","parentId":"/a/s3","name":"s4"})json"))->AsObject().ToSharedRef());
	Surface->Tick(FGeometry(), 0.0, 0.0f);
	Tree = FindTree();
	if (!TestTrue(TEXT("The tree is there after a refresh"), Tree.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("The new row is in the tree"), Tree->GetRowDepth(TEXT("/a/s4")), 2);
	TestFalse(TEXT("A collapsed row stays collapsed across a refresh"), Tree->IsRowExpanded(TEXT("/a/s1")));
	TestTrue(TEXT("An expanded row stays expanded"), Tree->IsRowExpanded(TEXT("/a/m")));
	TestTrue(TEXT("A row new to the tree starts expanded"), Tree->IsRowExpanded(TEXT("/a/s3")));
	TestEqual(TEXT("The selection survives a refresh"), Tree->GetSelectedRowId(), FString(TEXT("/a/s2")));

	Surface->SetModelValue(TEXT("/ui/selectedState"), MakeShared<FJsonValueString>(TEXT("/a/s4")));
	Surface->Tick(FGeometry(), 0.0, 0.0f);
	Tree = FindTree();
	if (Tree.IsValid())
	{
		Tree->Tick(FGeometry(), 0.0, 0.0f);
		TestEqual(TEXT("The tree follows a selection the model sets"), Tree->GetSelectedRowId(), FString(TEXT("/a/s4")));
		Tree->SetRowExpanded(TEXT("/a/s1"), false);
		Surface->SetModelValue(TEXT("/ui/selectedState"), MakeShared<FJsonValueString>(TEXT("/a/s2")));
		Tree->Tick(FGeometry(), 0.0, 0.0f);
		TestTrue(TEXT("Following a selection under a collapsed row expands it"), Tree->GetSelectedRowId() == TEXT("/a/s2") && Tree->IsRowExpanded(TEXT("/a/s1")));
	}
	return RunTreeDragChecks(*this);
}

static int32 CountWidgetsOfType(const TSharedPtr<SWidget>& Widget, FName Type)
{
	if (!Widget.IsValid())
	{
		return 0;
	}

	int32 Count = Widget->GetType() == Type ? 1 : 0;
	FChildren* Children = Widget->GetChildren();
	for (int32 Index = 0; Children != nullptr && Index < Children->Num(); ++Index)
	{
		Count += CountWidgetsOfType(Children->GetChildAt(Index), Type);
	}
	return Count;
}

/** The row being dragged, when a drag that started on a list or a tree is on. */
static TSharedPtr<FA2UIRowDragDropOp> GetRowDrag()
{
	const TSharedPtr<FDragDropOperation> Operation = FSlateApplication::Get().GetDragDroppingContent();
	return Operation.IsValid() && Operation->IsOfType<FA2UIRowDragDropOp>() ? StaticCastSharedPtr<FA2UIRowDragDropOp>(Operation) : nullptr;
}

// -----------------------------------------------------------------------------------------------------
// A row of a Tree dragged onto or beside another: the parent and the index the move action gets, what
// the tree refuses by itself and what each flag turns off; then the same with the pointer.
// -----------------------------------------------------------------------------------------------------

static bool RunTreeDragChecks(FAutomationTestBase& Test)
{
	// The machine is not dragged and its children have no order; C takes no child; Other is a second root. Twin is a
	// second tree over the same rows that takes drops of its own, so only where a drag started keeps it out.
	const TSharedPtr<FJsonValue> Layout = ParseJson(TEXT(R"json([
{"id":"root","component":"Row","children":["trees","twin"]},
{"id":"trees","component":"Column","children":["tree","plain"]},
{"id":"tree","component":"Tree","children":{"path":"/rows","componentId":"row","key":"id"},
	"canDrag":{"path":"drag"},"canDropOnto":{"path":"onto"},"canReorderChildren":{"path":"ordered"},"canDropAtRoot":{"path":"/atRoot"},
	"dragLabel":{"path":"name"},
	"moveAction":{"event":{"name":"move","context":{"dragged":{"path":"name"}}}},
	"dropContext":{"parentName":{"path":"name"},"where":{"path":"/place"}}},
{"id":"row","component":"Text","text":{"path":"name"}},
{"id":"plain","component":"Tree","children":{"path":"/rows","componentId":"plain_row","key":"id"}},
{"id":"plain_row","component":"Text","text":{"path":"name"}},
{"id":"twin","component":"Tree","children":{"path":"/rows","componentId":"twin_row","key":"id"},
	"moveAction":{"event":{"name":"move","context":{"dragged":{"path":"name"}}}}},
{"id":"twin_row","component":"Text","text":{"path":"name"}}
])json"));
	const TCHAR* ModelText = TEXT(R"json({"atRoot":false,"place":"top","rows":[
{"id":"m","parentId":"","name":"Machine","drag":false,"ordered":false},
{"id":"a","parentId":"m","name":"A"},
{"id":"a1","parentId":"a","name":"A1"},
{"id":"a2","parentId":"a","name":"A2"},
{"id":"a3","parentId":"a","name":"A3"},
{"id":"b","parentId":"m","name":"B"},
{"id":"b1","parentId":"b","name":"B1"},
{"id":"c","parentId":"m","name":"C","onto":false},
{"id":"c1","parentId":"c","name":"C1"},
{"id":"other","parentId":"","name":"Other"}]})json");
	const TSharedPtr<FJsonValue> Model = ParseJson(ModelText);
	const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
	if (!Test.TestTrue(TEXT("The layout parses"), Layout.IsValid() && Layout->TryGetArray(Components) && Model.IsValid()) || Components == nullptr)
	{
		return false;
	}

	const TSharedRef<FA2UICatalog> Catalog = MakeShared<FA2UICatalog>();
	FA2UICatalog::RegisterBasicComponents(*Catalog);
	TArray<TSharedRef<FJsonObject>> Moves;
	const TSharedRef<SA2UISurface> Surface = SNew(SA2UISurface)
		.Catalog(Catalog)
		.OnAction_Lambda([&Moves](const FString& Name, const TSharedRef<FJsonObject>& Context)
		{
			if (Name == TEXT("move"))
			{
				Moves.Add(Context);
			}
		});
	Surface->SetSurface(*Components, Model->AsObject().ToSharedRef());
	const TSharedPtr<SA2UITree> Tree = StaticCastSharedPtr<SA2UITree>(FindWidgetOfType(Surface->FindBuiltWidget(TEXT("tree"), FString()), TEXT("SA2UITree")));
	const TSharedPtr<SA2UITree> Plain = StaticCastSharedPtr<SA2UITree>(FindWidgetOfType(Surface->FindBuiltWidget(TEXT("plain"), FString()), TEXT("SA2UITree")));
	if (!Test.TestTrue(TEXT("The trees build"), Tree.IsValid() && Plain.IsValid()))
	{
		return false;
	}

	// "dragged: id zone targetId -> parentId@index (parentName, where)" of the last move fired, then forgotten.
	const auto TakeMove = [&Moves]()
	{
		if (Moves.IsEmpty())
		{
			return FString(TEXT("none"));
		}
		if (Moves.Num() > 1)
		{
			Moves.Reset();
			return FString(TEXT("more than one move"));
		}
		const TSharedRef<FJsonObject> Move = Moves.Pop();
		Moves.Reset();
		const auto Field = [&Move](const TCHAR* Name)
		{
			FString Value = TEXT("<none>");
			Move->TryGetStringField(Name, Value);
			return Value;
		};
		return FString::Printf(TEXT("%s: %s %s %s -> %s@%d (%s, %s)"), *Field(TEXT("dragged")), *Field(TEXT("id")), *Field(TEXT("zone")), *Field(TEXT("targetId")),
			*Field(TEXT("parentId")), static_cast<int32>(Move->GetNumberField(TEXT("index"))), *Field(TEXT("parentName")), *Field(TEXT("where")));
	};
	const auto Drop = [&Tree, &TakeMove](const TCHAR* DraggedId, const TCHAR* TargetId, EItemDropZone Zone)
	{
		return Tree->CanDropRow(DraggedId, TargetId, Zone) == Tree->DropRow(DraggedId, TargetId, Zone) ? TakeMove() : FString(TEXT("CanDropRow and DropRow disagree"));
	};

	Tree->SetRowExpanded(TEXT("b"), false);
	Test.TestEqual(TEXT("Onto a row: its last child"), Drop(TEXT("a1"), TEXT("b"), EItemDropZone::OntoItem), FString(TEXT("A1: a1 onto b -> b@-1 (B, top)")));
	Test.TestTrue(TEXT("The new parent is expanded after the drop"), Tree->IsRowExpanded(TEXT("b")));
	Test.TestEqual(TEXT("Before a sibling: its place"), Drop(TEXT("a3"), TEXT("a1"), EItemDropZone::AboveItem), FString(TEXT("A3: a3 before a1 -> a@0 (A, top)")));
	Test.TestEqual(TEXT("After a sibling: counted with the dragged row taken out"), Drop(TEXT("a1"), TEXT("a2"), EItemDropZone::BelowItem), FString(TEXT("A1: a1 after a2 -> a@1 (A, top)")));
	Test.TestEqual(TEXT("After the last sibling"), Drop(TEXT("a1"), TEXT("a3"), EItemDropZone::BelowItem), FString(TEXT("A1: a1 after a3 -> a@2 (A, top)")));
	Test.TestEqual(TEXT("Before a row of another parent: that parent, at that place"), Drop(TEXT("a1"), TEXT("b1"), EItemDropZone::AboveItem), FString(TEXT("A1: a1 before b1 -> b@0 (B, top)")));
	Test.TestEqual(TEXT("After a row of another parent"), Drop(TEXT("a1"), TEXT("b1"), EItemDropZone::BelowItem), FString(TEXT("A1: a1 after b1 -> b@1 (B, top)")));
	Test.TestEqual(TEXT("Onto its own parent: last among its siblings, as a place"), Drop(TEXT("a1"), TEXT("a"), EItemDropZone::OntoItem), FString(TEXT("A1: a1 onto a -> a@2 (A, top)")));

	Test.TestEqual(TEXT("A row is not dropped onto itself"), Drop(TEXT("a"), TEXT("a"), EItemDropZone::OntoItem), FString(TEXT("none")));
	Test.TestEqual(TEXT("Nor onto a row of its subtree"), Drop(TEXT("a"), TEXT("a2"), EItemDropZone::OntoItem), FString(TEXT("none")));
	Test.TestEqual(TEXT("Nor beside a row of its subtree"), Drop(TEXT("a"), TEXT("a1"), EItemDropZone::AboveItem), FString(TEXT("none")));
	Test.TestEqual(TEXT("Before the next sibling changes nothing"), Drop(TEXT("a1"), TEXT("a2"), EItemDropZone::AboveItem), FString(TEXT("none")));
	Test.TestEqual(TEXT("After the previous sibling changes nothing"), Drop(TEXT("a2"), TEXT("a1"), EItemDropZone::BelowItem), FString(TEXT("none")));
	Test.TestEqual(TEXT("The last child onto its parent changes nothing"), Drop(TEXT("a3"), TEXT("a"), EItemDropZone::OntoItem), FString(TEXT("none")));

	Test.TestEqual(TEXT("canDrag false: the row is not dragged"), Drop(TEXT("m"), TEXT("other"), EItemDropZone::OntoItem), FString(TEXT("none")));
	Test.TestEqual(TEXT("canDropOnto false: the row takes no child"), Drop(TEXT("a1"), TEXT("c"), EItemDropZone::OntoItem), FString(TEXT("none")));
	Test.TestEqual(TEXT("canDropOnto false: nor beside the child it has"), Drop(TEXT("a1"), TEXT("c1"), EItemDropZone::AboveItem), FString(TEXT("none")));
	Test.TestEqual(TEXT("The only child onto its parent changes nothing"), Drop(TEXT("c1"), TEXT("c"), EItemDropZone::OntoItem), FString(TEXT("none")));
	Test.TestEqual(TEXT("canReorderChildren false: no reorder among the parent's children"), Drop(TEXT("a"), TEXT("b"), EItemDropZone::BelowItem), FString(TEXT("none")));
	Test.TestEqual(TEXT("canReorderChildren false: nor onto the parent they are under"), Drop(TEXT("a"), TEXT("m"), EItemDropZone::OntoItem), FString(TEXT("none")));
	Test.TestEqual(TEXT("canReorderChildren false: beside a child, from elsewhere, is onto the parent"), Drop(TEXT("a1"), TEXT("b"), EItemDropZone::AboveItem), FString(TEXT("A1: a1 before b -> m@-1 (Machine, top)")));
	Test.TestEqual(TEXT("canDropAtRoot false: not beside a root"), Drop(TEXT("a1"), TEXT("other"), EItemDropZone::BelowItem), FString(TEXT("none")));
	Test.TestEqual(TEXT("canDropAtRoot false: nor above the first root"), Drop(TEXT("a1"), TEXT("m"), EItemDropZone::AboveItem), FString(TEXT("none")));
	Surface->SetModelValue(TEXT("/atRoot"), MakeShared<FJsonValueBoolean>(true));
	Test.TestEqual(TEXT("canDropAtRoot true: a root, with dropContext resolved in the tree's scope"), Drop(TEXT("a1"), TEXT("other"), EItemDropZone::BelowItem), FString(TEXT("A1: a1 after other -> @2 (<none>, top)")));
	Test.TestEqual(TEXT("A root is reordered among the roots"), Drop(TEXT("other"), TEXT("m"), EItemDropZone::AboveItem), FString(TEXT("Other: other before m -> @0 (<none>, top)")));
	Surface->SetModelValue(TEXT("/atRoot"), MakeShared<FJsonValueBoolean>(false));
	Test.TestFalse(TEXT("A tree without a move action offers no drop"), Plain->CanDropRow(TEXT("a1"), TEXT("b"), EItemDropZone::OntoItem) || Plain->DropRow(TEXT("a1"), TEXT("b"), EItemDropZone::OntoItem));
	Test.TestEqual(TEXT("And fires nothing"), TakeMove(), FString(TEXT("none")));

	// The same through the pointer. A row's zones are its top quarter, its middle and its bottom quarter.
	FA2UIPointerTestWindow Window(Surface);
	const auto GetRowPoint = [&Surface](const TCHAR* Id, float Height)
	{
		TSharedPtr<SWidget> Row = Surface->FindBuiltWidget(TEXT("row"), FString::Printf(TEXT("/rows/#id=%s"), Id));
		while (Row.IsValid() && !Row->GetTypeAsString().StartsWith(TEXT("STableRow")))
		{
			Row = Row->GetParentWidget();
		}
		return Row.IsValid() ? FA2UIPointerTestWindow::GetPoint(Row.ToSharedRef(), FVector2f(0.5f, Height)) : FVector2f::ZeroVector;
	};
	if (Test.TestTrue(TEXT("A pull on a row starts a drag"), Window.PressAndPull(GetRowPoint(TEXT("a1"), 0.5f))))
	{
		const TSharedPtr<FA2UIRowDragDropOp> Drag = GetRowDrag();
		if (Test.TestTrue(TEXT("The drag carries the row"), Drag.IsValid() && Drag->GetRow().Id == TEXT("a1")))
		{
			Test.TestTrue(TEXT("The surface holds its rebuilds during the drag"), Surface->IsEditing());
			const auto Hover = [&Window, &Drag, &GetRowPoint](const TCHAR* Id, float Height)
			{
				Window.MoveTo(GetRowPoint(Id, Height));
				return FString::Printf(TEXT("%s [%s]"), *Drag->GetHoverText().ToString(), Drag->IsDropAllowed() ? TEXT("taken") : TEXT("refused"));
			};
			Test.TestEqual(TEXT("Over the middle of a row"), Hover(TEXT("b"), 0.5f), FString(TEXT("Move A1 under B [taken]")));
			Window.SaveScreenshot(TEXT("tree-drag-onto-row"));
			Test.TestEqual(TEXT("Over the top of a row"), Hover(TEXT("a3"), 0.1f), FString(TEXT("Move A1 before A3 [taken]")));
			Window.SaveScreenshot(TEXT("tree-drag-before-row"));
			Test.TestEqual(TEXT("Over the bottom of a row"), Hover(TEXT("a3"), 0.9f), FString(TEXT("Move A1 after A3 [taken]")));
			Window.SaveScreenshot(TEXT("tree-drag-after-row"));
			Test.TestEqual(TEXT("Over the row itself"), Hover(TEXT("a1"), 0.5f), FString(TEXT("A row cannot move under itself. [refused]")));
			Window.SaveScreenshot(TEXT("tree-drag-over-itself"));
			Test.TestEqual(TEXT("Over a row that takes no child"), Hover(TEXT("c"), 0.5f), FString(TEXT("A1 [refused]")));
			Test.TestEqual(TEXT("Beside a child of a parent without order"), Hover(TEXT("b"), 0.1f), FString(TEXT("Move A1 under Machine [taken]")));
			Test.TestEqual(TEXT("Beside a root"), Hover(TEXT("m"), 0.1f), FString(TEXT("A1 [refused]")));
			Window.MoveTo(GetRowPoint(TEXT("b"), 0.5f));
		}
		Window.Release();
		Test.TestEqual(TEXT("The drop fires the move"), TakeMove(), FString(TEXT("A1: a1 onto b -> b@-1 (B, top)")));
		Test.TestFalse(TEXT("The drag is over"), FSlateApplication::Get().IsDragDropping());
		Test.TestFalse(TEXT("The surface rebuilds again after the drop"), Surface->IsEditing());
	}

	Test.TestFalse(TEXT("A row with canDrag false is not pulled"), Window.PressAndPull(GetRowPoint(TEXT("m"), 0.5f)));
	Window.Release();
	if (Test.TestTrue(TEXT("A second drag starts"), Window.PressAndPull(GetRowPoint(TEXT("a2"), 0.5f))))
	{
		Window.MoveTo(GetRowPoint(TEXT("c"), 0.5f));
		Window.Release();
		Test.TestEqual(TEXT("A drop on a row that refuses it fires nothing"), TakeMove(), FString(TEXT("none")));
	}
	if (Test.TestTrue(TEXT("A third drag starts"), Window.PressAndPull(GetRowPoint(TEXT("a2"), 0.5f))))
	{
		Window.MoveTo(GetRowPoint(TEXT("b"), 0.5f));
		Window.PressEscape();
		Test.TestFalse(TEXT("Escape ends the drag"), FSlateApplication::Get().IsDragDropping());
		Test.TestFalse(TEXT("And the hold on rebuilds"), Surface->IsEditing());
		Window.Release();
		Test.TestEqual(TEXT("A cancelled drag fires nothing"), TakeMove(), FString(TEXT("none")));
	}

	// A drag does not cross to another tree.
	if (Test.TestTrue(TEXT("A fourth drag starts"), Window.PressAndPull(GetRowPoint(TEXT("a2"), 0.5f))))
	{
		const TSharedPtr<SWidget> TwinRow = Surface->FindBuiltWidget(TEXT("twin_row"), TEXT("/rows/#id=b"));
		if (Test.TestTrue(TEXT("The second tree draws the row"), TwinRow.IsValid() && Window.IsUnderPointer(TwinRow.ToSharedRef(), FA2UIPointerTestWindow::GetPoint(TwinRow.ToSharedRef()))))
		{
			Window.MoveTo(FA2UIPointerTestWindow::GetPoint(TwinRow.ToSharedRef()));
		}
		Test.TestEqual(TEXT("Over another tree the tooltip is the row's label"), GetRowDragTooltip(), FString(TEXT("A2")));
		Test.TestFalse(TEXT("And the drop is not offered"), IsRowDropOffered());
		Window.Release();
		Test.TestEqual(TEXT("A drop on another tree fires nothing"), TakeMove(), FString(TEXT("none")));
	}

	// The model changes during a drag: the rebuild waits, and the places under the cursor, which are those of the
	// rows as drawn, are not offered against it.
	if (Test.TestTrue(TEXT("A fifth drag starts"), Window.PressAndPull(GetRowPoint(TEXT("b1"), 0.5f))))
	{
		const TSharedPtr<FJsonValue> Changed = ParseJson(FString(ModelText).Replace(TEXT("{\"id\":\"a1\""), TEXT("{\"id\":\"a0\",\"parentId\":\"a\",\"name\":\"A0\"},\n{\"id\":\"a1\"")));
		Surface->SetDataModel(Changed->AsObject().ToSharedRef());
		Surface->Tick(FGeometry(), 0.0, 0.0f);
		Test.TestTrue(TEXT("The tree is not rebuilt under the cursor"), FindWidgetOfType(Surface->FindBuiltWidget(TEXT("tree"), FString()), TEXT("SA2UITree")) == Tree);
		Window.MoveTo(GetRowPoint(TEXT("a2"), 0.1f));
		Test.TestEqual(TEXT("The tooltip says the rows changed"), GetRowDragTooltip(), FString(TEXT("The rows changed during the drag.")));
		Test.TestFalse(TEXT("And the drop is not offered"), IsRowDropOffered() || Tree->CanDropRow(TEXT("b1"), TEXT("a2"), EItemDropZone::AboveItem));
		Window.Release();
		Test.TestEqual(TEXT("A drop on rows the model no longer has fires nothing"), TakeMove(), FString(TEXT("none")));
		Surface->Tick(FGeometry(), 0.0, 0.0f);
		const TSharedPtr<SA2UITree> Rebuilt = StaticCastSharedPtr<SA2UITree>(FindWidgetOfType(Surface->FindBuiltWidget(TEXT("tree"), FString()), TEXT("SA2UITree")));
		if (Test.TestTrue(TEXT("The held rebuild runs after the drop"), Rebuilt.IsValid() && Rebuilt != Tree))
		{
			Test.TestTrue(TEXT("The tree as redrawn offers the drop, at the place the model has now"), Rebuilt->DropRow(TEXT("b1"), TEXT("a2"), EItemDropZone::AboveItem));
			Test.TestEqual(TEXT("After the new first child and the second"), TakeMove(), FString(TEXT("B1: b1 before a2 -> a@2 (A, top)")));
		}
	}
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A row of a ReorderableList dragged to another place: what a drop offers and fires, by index as the
// Slate delegates ask, then with the pointer through a window.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISlateRowDragTest, "System.A2UIEditor.Slate.RowDrag", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISlateRowDragTest::RunTest(const FString& Parameters)
{
	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the row drag test needs an editor."));
		return true;
	}

	// D stands for a row the list's edit does not move, as a shape's opaque row: its neighbours do not pass it.
	const TSharedPtr<FJsonValue> Layout = ParseJson(TEXT(R"json([
{"id":"root","component":"Column","children":["list","locked","bare","unkeyed"]},
{"id":"list","component":"ReorderableList","children":{"path":"/items","componentId":"item","key":"id"},
	"canMoveUp":{"path":"up"},"canMoveDown":{"path":"down"},"dragLabel":{"path":"name"},
	"moveAction":{"event":{"name":"move","context":{"list":"list","id":{"path":"id"}}}}},
{"id":"item","component":"Row","children":["item_name","item_label"]},
{"id":"item_name","component":"TextField","weight":1,"value":{"path":"name"}},
{"id":"item_label","component":"Text","text":{"path":"id"}},
{"id":"locked","component":"ReorderableList","children":{"path":"/items","componentId":"locked_item","key":"id"},"reorderable":false,
	"moveAction":{"event":{"name":"move","context":{"list":"locked"}}}},
{"id":"locked_item","component":"Text","text":{"path":"id"}},
{"id":"bare","component":"ReorderableList","children":{"path":"/items","componentId":"bare_item","key":"id"},"moveButtons":false,
	"moveAction":{"event":{"name":"move","context":{"list":"bare"}}}},
{"id":"bare_item","component":"Text","text":{"path":"id"}},
{"id":"unkeyed","component":"ReorderableList","children":{"path":"/items","componentId":"unkeyed_item"},
	"moveAction":{"event":{"name":"move","context":{"list":"unkeyed"}}}},
{"id":"unkeyed_item","component":"Text","text":{"path":"id"}}
])json"));
	const TCHAR* ModelText = TEXT(R"json({"items":[
{"id":"a","name":"A","up":false,"down":true},
{"id":"b","name":"B","up":true,"down":true},
{"id":"c","name":"C","up":true,"down":false},
{"id":"d","name":"D","up":false,"down":false},
{"id":"e","name":"E","up":false,"down":false}]})json");
	const TSharedPtr<FJsonValue> Model = ParseJson(ModelText);
	const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
	if (!TestTrue(TEXT("The layout parses"), Layout.IsValid() && Layout->TryGetArray(Components) && Model.IsValid()) || Components == nullptr)
	{
		return false;
	}

	const TSharedRef<FA2UICatalog> Catalog = MakeShared<FA2UICatalog>();
	FA2UICatalog::RegisterBasicComponents(*Catalog);
	TArray<TSharedRef<FJsonObject>> Moves;
	const TSharedRef<SA2UISurface> Surface = SNew(SA2UISurface)
		.Catalog(Catalog)
		.OnAction_Lambda([&Moves](const FString& Name, const TSharedRef<FJsonObject>& Context)
		{
			if (Name == TEXT("move"))
			{
				Moves.Add(Context);
			}
		});
	Surface->SetSurface(*Components, Model->AsObject().ToSharedRef());

	const auto FindList = [&Surface](const TCHAR* Id) -> TSharedPtr<SA2UIRowList>
	{
		return StaticCastSharedPtr<SA2UIRowList>(FindWidgetOfType(Surface->FindBuiltWidget(Id, FString()), TEXT("SA2UIRowList")));
	};
	// "list:id:from>to" of the last move fired, then forgotten.
	const auto TakeMove = [&Moves]()
	{
		if (Moves.IsEmpty())
		{
			return FString(TEXT("none"));
		}
		if (Moves.Num() > 1)
		{
			Moves.Reset();
			return FString(TEXT("more than one move"));
		}
		const TSharedRef<FJsonObject> Move = Moves.Pop();
		FString Id;
		Move->TryGetStringField(TEXT("id"), Id);
		const FString Text = FString::Printf(TEXT("%s:%s:%d>%d"), *Move->GetStringField(TEXT("list")), *Id, static_cast<int32>(Move->GetNumberField(TEXT("from"))), static_cast<int32>(Move->GetNumberField(TEXT("to"))));
		Moves.Reset();
		return Text;
	};
	using EZone = SDragAndDropVerticalBox::EItemDropZone;

	const TSharedPtr<SA2UIRowList> List = FindList(TEXT("list"));
	const TSharedPtr<SA2UIRowList> Locked = FindList(TEXT("locked"));
	const TSharedPtr<SA2UIRowList> Bare = FindList(TEXT("bare"));
	if (!TestTrue(TEXT("The lists build"), List.IsValid() && Locked.IsValid() && Bare.IsValid()))
	{
		return false;
	}

	TestEqual(TEXT("One slot per row"), List->GetRowCount(), 5);
	TestTrue(TEXT("A row that can move is draggable"), List->CanDragRow(0) && List->CanDragRow(1) && List->CanDragRow(2));
	TestFalse(TEXT("A row that moves neither way is not draggable"), List->CanDragRow(3) || List->CanDragRow(4));

	TestTrue(TEXT("A drop two rows up is offered"), List->CanDropRow(2, 0, EZone::AboveItem) == TOptional<int32>(0));
	TestTrue(TEXT("And fires"), List->DropRow(2, 0, EZone::AboveItem));
	TestEqual(TEXT("A move up fires in the dragged row's scope with from and to"), TakeMove(), FString(TEXT("list:c:2>0")));
	TestTrue(TEXT("A drop two rows down fires"), List->DropRow(0, 2, EZone::BelowItem));
	TestEqual(TEXT("A move down counts to after the row is taken out"), TakeMove(), FString(TEXT("list:a:0>2")));
	TestTrue(TEXT("Above the row two below is one down"), List->CanDropRow(0, 2, EZone::AboveItem) == TOptional<int32>(1));
	TestTrue(TEXT("Below the row above is one up"), List->CanDropRow(2, 0, EZone::BelowItem) == TOptional<int32>(1));

	TestFalse(TEXT("A drop on the row itself is not offered"), List->CanDropRow(1, 1, EZone::AboveItem).IsSet() || List->CanDropRow(1, 1, EZone::BelowItem).IsSet());
	TestFalse(TEXT("A drop that leaves the row at its place is not offered"), List->CanDropRow(0, 1, EZone::AboveItem).IsSet() || List->CanDropRow(1, 0, EZone::BelowItem).IsSet());
	TestFalse(TEXT("A drop onto a row that is not passed is not offered"), List->CanDropRow(2, 3, EZone::AboveItem).IsSet() || List->CanDropRow(2, 3, EZone::BelowItem).IsSet());
	TestFalse(TEXT("A drop past a row that is not passed is not offered"), List->CanDropRow(0, 4, EZone::AboveItem).IsSet() || List->CanDropRow(0, 4, EZone::BelowItem).IsSet());
	TestFalse(TEXT("A row that is not draggable is dropped nowhere"), List->CanDropRow(3, 0, EZone::AboveItem).IsSet() || List->CanDropRow(4, 0, EZone::AboveItem).IsSet());
	TestFalse(TEXT("A drop outside the rows is not offered"), List->CanDropRow(0, 7, EZone::AboveItem).IsSet() || List->CanDropRow(-1, 0, EZone::AboveItem).IsSet());
	TestFalse(TEXT("A drop that is not offered does not fire"), List->DropRow(0, 4, EZone::BelowItem));
	TestEqual(TEXT("Nothing fired"), TakeMove(), FString(TEXT("none")));

	TestEqual(TEXT("A list has Up and Down per row"), CountWidgetsOfType(List, TEXT("SButton")), 10);
	TestFalse(TEXT("reorderable false makes no row draggable"), Locked->CanDragRow(0) || Locked->CanDragRow(1));
	TestFalse(TEXT("reorderable false offers no drop"), Locked->CanDropRow(1, 0, EZone::AboveItem).IsSet() || Locked->DropRow(1, 0, EZone::AboveItem));
	TestEqual(TEXT("reorderable false has no buttons and no grip"), CountWidgetsOfType(Locked, TEXT("SButton")) + CountWidgetsOfType(Locked, TEXT("SImage")), 0);
	TestEqual(TEXT("moveButtons false hides the buttons"), CountWidgetsOfType(Bare, TEXT("SButton")), 0);
	TestEqual(TEXT("moveButtons false keeps the grips"), CountWidgetsOfType(Bare, TEXT("SImage")), 5);
	TestTrue(TEXT("moveButtons false leaves the drag"), Bare->CanDragRow(0) && Bare->DropRow(4, 0, EZone::AboveItem));
	TestEqual(TEXT("Without flags the whole list is open"), TakeMove(), FString(TEXT("bare::4>0")));

	// The same through the pointer.
	FA2UIPointerTestWindow Window(Surface);
	const auto GetRowWidget = [&List](int32 Index)
	{
		return List->GetChildren()->GetChildAt(Index);
	};
	const auto GetGrip = [&GetRowWidget](int32 Index)
	{
		return FindWidgetOfType(GetRowWidget(Index), TEXT("SImage")).ToSharedRef();
	};
	if (!TestTrue(TEXT("The window hit tests a grip"), Window.IsUnderPointer(List.ToSharedRef(), FA2UIPointerTestWindow::GetPoint(GetGrip(2)))))
	{
		return false;
	}

	Window.SaveScreenshot(TEXT("list-at-rest"));
	const int32 BoxesOverFirstRow = Window.CountBoxesPaintedOver(GetRowWidget(0));
	const int32 BoxesOverFourthRow = Window.CountBoxesPaintedOver(GetRowWidget(3));
	if (TestTrue(TEXT("A pull on a grip starts a drag"), Window.PressAndPull(FA2UIPointerTestWindow::GetPoint(GetGrip(2)))))
	{
		const TSharedPtr<FA2UIRowDragDropOp> Drag = GetRowDrag();
		if (TestTrue(TEXT("The drag carries the row"), Drag.IsValid() && Drag->GetRow().Index == 2 && Drag->GetRow().ScopePath == TEXT("/items/#id=c")))
		{
			TestEqual(TEXT("The tooltip starts as the row's label"), Drag->GetHoverText().ToString(), FString(TEXT("C")));
			TestTrue(TEXT("The surface holds its rebuilds during the drag"), Surface->IsEditing());
			Window.MoveTo(FA2UIPointerTestWindow::GetPoint(GetGrip(0)));
			TestEqual(TEXT("Over a row above, the tooltip says where the row goes"), Drag->GetHoverText().ToString(), FString(TEXT("Move C before A")));
			TestTrue(TEXT("And that the drop is taken"), Drag->IsDropAllowed());
			TestEqual(TEXT("The drop indicator is painted over the row the drop is on"), Window.CountBoxesPaintedOver(GetRowWidget(0)), BoxesOverFirstRow + 1);
			Window.SaveScreenshot(TEXT("list-drag-third-row-over-first"));
			Window.MoveTo(FA2UIPointerTestWindow::GetPoint(GetGrip(3)));
			TestEqual(TEXT("No indicator is painted over a row that takes no drop"), Window.CountBoxesPaintedOver(GetRowWidget(3)), BoxesOverFourthRow);
			TestEqual(TEXT("And the first indicator is gone"), Window.CountBoxesPaintedOver(GetRowWidget(0)), BoxesOverFirstRow);
			TestEqual(TEXT("Over a row it cannot pass, the tooltip is the label again"), Drag->GetHoverText().ToString(), FString(TEXT("C")));
			TestFalse(TEXT("And the drop is not taken"), Drag->IsDropAllowed());
			Window.MoveTo(FA2UIPointerTestWindow::GetPoint(GetGrip(0)));
		}
		Window.Release();
		TestEqual(TEXT("The drop fires the move"), TakeMove(), FString(TEXT("list:c:2>0")));
		TestFalse(TEXT("The drag is over"), FSlateApplication::Get().IsDragDropping());
		TestFalse(TEXT("The surface rebuilds again after the drop"), Surface->IsEditing());
		TestTrue(TEXT("The rows stay as drawn until the model changes"), FindWidgetOfType(GetRowWidget(2), TEXT("SEditableText")) == FindWidgetOfType(Surface->FindBuiltWidget(TEXT("item_name"), TEXT("/items/#id=c")), TEXT("SEditableText")));
	}

	// A release anywhere from one row to the next drops: the space that separates two rows takes the drop as they do.
	{
		const FVector2f FirstGrip = FA2UIPointerTestWindow::GetPoint(GetGrip(0));
		const float SecondGripY = FA2UIPointerTestWindow::GetPoint(GetGrip(1)).Y;
		int32 LostDrops = 0;
		for (float Y = FirstGrip.Y; Y <= SecondGripY; Y += 0.5f)
		{
			if (Window.PressAndPull(FA2UIPointerTestWindow::GetPoint(GetGrip(2))))
			{
				Window.MoveTo(FVector2f(FirstGrip.X, Y));
			}
			Window.Release();
			LostDrops += TakeMove() == TEXT("none") ? 1 : 0;
		}
		TestEqual(TEXT("No release between the first two rows is lost"), LostDrops, 0);
	}

	if (TestTrue(TEXT("A pull on a row's text starts a drag too"), Window.PressAndPull(FA2UIPointerTestWindow::GetPoint(Surface->FindBuiltWidget(TEXT("item_label"), TEXT("/items/#id=a")).ToSharedRef()))))
	{
		Window.MoveTo(FA2UIPointerTestWindow::GetPoint(GetGrip(2)));
		const TSharedPtr<FA2UIRowDragDropOp> Drag = GetRowDrag();
		TestEqual(TEXT("Over a row below, the row goes after it"), Drag.IsValid() ? Drag->GetHoverText().ToString() : FString(), FString(TEXT("Move A after C")));
		Window.SaveScreenshot(TEXT("list-drag-first-row-over-third"));
		Window.MoveTo(FA2UIPointerTestWindow::GetPoint(GetGrip(4)));
		Window.Release();
		TestEqual(TEXT("A drop past a row that is not passed fires nothing"), TakeMove(), FString(TEXT("none")));
	}

	// The cursor leaves the row before the drag is detected: the row under the press is the one dragged.
	Window.Press(FA2UIPointerTestWindow::GetPoint(GetGrip(1)));
	Window.MoveTo(FA2UIPointerTestWindow::GetPoint(GetGrip(2)));
	TestTrue(TEXT("A fast pull drags the row that was pressed"), GetRowDrag().IsValid() && GetRowDrag()->GetRow().Index == 1);
	Window.PressEscape();
	TestFalse(TEXT("Escape ends the drag"), FSlateApplication::Get().IsDragDropping());
	TestFalse(TEXT("And the hold on rebuilds"), Surface->IsEditing());
	Window.Release();
	TestEqual(TEXT("A cancelled drag fires nothing"), TakeMove(), FString(TEXT("none")));

	TestFalse(TEXT("A row that is not draggable is not pulled"), Window.PressAndPull(FA2UIPointerTestWindow::GetPoint(Surface->FindBuiltWidget(TEXT("item_label"), TEXT("/items/#id=d")).ToSharedRef())));
	Window.Release();

	// A drag does not cross to another list.
	if (TestTrue(TEXT("A drag starts for another list"), Window.PressAndPull(FA2UIPointerTestWindow::GetPoint(GetGrip(1)))))
	{
		Window.MoveTo(FA2UIPointerTestWindow::GetPoint(Bare->GetChildren()->GetChildAt(3)));
		TestEqual(TEXT("Over another list the tooltip is the row's label"), GetRowDragTooltip(), FString(TEXT("B")));
		TestFalse(TEXT("And the drop is not offered"), IsRowDropOffered());
		Window.Release();
		TestEqual(TEXT("A drop on another list fires nothing"), TakeMove(), FString(TEXT("none")));
	}

	// The layout is set again during a drag: the list is another widget, with rows of its own, and takes no drop of
	// the drag that started on the one it replaces.
	if (TestTrue(TEXT("A drag starts before the layout is set again"), Window.PressAndPull(FA2UIPointerTestWindow::GetPoint(GetGrip(2)))))
	{
		Surface->SetSurface(*Components, ParseJson(ModelText)->AsObject().ToSharedRef());
		Window.Redraw();
		const TSharedPtr<SA2UIRowList> Replaced = FindList(TEXT("list"));
		if (TestTrue(TEXT("The list is replaced"), Replaced.IsValid() && Replaced != List))
		{
			Window.MoveTo(FA2UIPointerTestWindow::GetPoint(FindWidgetOfType(Replaced->GetChildren()->GetChildAt(0), TEXT("SImage")).ToSharedRef()));
			TestFalse(TEXT("The list that replaced it offers no drop"), IsRowDropOffered());
		}
		Window.Release();
		TestEqual(TEXT("A drop on the list that replaced it fires nothing"), TakeMove(), FString(TEXT("none")));
		TestFalse(TEXT("The hold on rebuilds ends all the same"), Surface->IsEditing());
	}
	Window.Redraw();
	const TSharedPtr<SA2UIRowList> Current = FindList(TEXT("list"));
	const TSharedPtr<SA2UIRowList> Unkeyed = FindList(TEXT("unkeyed"));
	if (!TestTrue(TEXT("The lists are drawn again"), Current.IsValid() && Unkeyed.IsValid()))
	{
		return false;
	}

	// The model changes during a drag: the rebuild waits, and the places under the cursor, which are those of the
	// rows as drawn, are not offered against it.
	if (TestTrue(TEXT("A drag starts before the model changes"), Window.PressAndPull(FA2UIPointerTestWindow::GetPoint(FindWidgetOfType(Current->GetChildren()->GetChildAt(2), TEXT("SImage")).ToSharedRef()))))
	{
		TestTrue(TEXT("A list without keys offers its drops while the model is the one drawn"), Unkeyed->CanDropRow(2, 0, EZone::AboveItem).IsSet());
		const TSharedPtr<FJsonValue> Changed = ParseJson(FString(ModelText).Replace(TEXT("{\"items\":["), TEXT("{\"items\":[\n{\"id\":\"x\",\"name\":\"X\",\"up\":false,\"down\":true},")));
		Surface->SetDataModel(Changed->AsObject().ToSharedRef());
		Surface->Tick(FGeometry(), 0.0, 0.0f);
		TestTrue(TEXT("The list is not rebuilt under the cursor"), FindList(TEXT("list")) == Current);
		Window.MoveTo(FA2UIPointerTestWindow::GetPoint(FindWidgetOfType(Current->GetChildren()->GetChildAt(0), TEXT("SImage")).ToSharedRef()));
		TestEqual(TEXT("The tooltip says the rows changed"), GetRowDragTooltip(), FString(TEXT("The rows changed during the drag.")));
		TestFalse(TEXT("And the drop is not offered"), IsRowDropOffered());
		TestFalse(TEXT("Nor by a list without keys, whose third row is now another"), Unkeyed->CanDropRow(2, 0, EZone::AboveItem).IsSet() || Unkeyed->DropRow(2, 0, EZone::AboveItem));
		Window.Release();
		TestEqual(TEXT("A drop on rows the model no longer has fires nothing"), TakeMove(), FString(TEXT("none")));
		Surface->Tick(FGeometry(), 0.0, 0.0f);
		const TSharedPtr<SA2UIRowList> Rebuilt = FindList(TEXT("list"));
		if (TestTrue(TEXT("The held rebuild runs after the drop"), Rebuilt.IsValid() && Rebuilt != Current))
		{
			TestTrue(TEXT("The list as redrawn offers the drop, from the place the row has now"), Rebuilt->DropRow(3, 1, EZone::AboveItem));
			TestEqual(TEXT("The row is the one that was pulled"), TakeMove(), FString(TEXT("list:c:3>1")));
		}
	}
	Window.Redraw();

	// A press on a field of a row is the field's, not the list's.
	const TSharedPtr<SWidget> NameBox = FindWidgetOfType(Surface->FindBuiltWidget(TEXT("item_name"), TEXT("/items/#id=b")), TEXT("SEditableText"));
	if (TestTrue(TEXT("A row's text field is drawn"), NameBox.IsValid()))
	{
		TestFalse(TEXT("A pull on a text field starts no drag"), Window.PressAndPull(FA2UIPointerTestWindow::GetPoint(NameBox.ToSharedRef())));
		Window.Release();
		TestTrue(TEXT("The press put the caret in the field"), FSlateApplication::Get().GetKeyboardFocusedWidget() == NameBox);
		Window.Type(TEXT('x'));
		Window.PressEnter();
		const TSharedPtr<FJsonValue> Name = Surface->GetModel()->Resolve(TEXT("/items/#id=b/name"));
		TestTrue(TEXT("Typing in a row's field still works"), Name.IsValid() && Name->AsString().Len() == 2 && Name->AsString().Contains(TEXT("x")));
		TestEqual(TEXT("And moved nothing"), TakeMove(), FString(TEXT("none")));
	}
	return true;
}

// A value written under /ui outlives a refresh of the data. One the model cannot hold is refused whole: it is not kept
// to be applied at a later refresh.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UISlateClientValuesTest, "System.A2UIEditor.Slate.ClientValues", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UISlateClientValuesTest::RunTest(const FString& Parameters)
{
	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the surface test needs an editor."));
		return true;
	}

	const TSharedPtr<FJsonValue> Layout = ParseJson(TEXT(R"json([{"id":"root","component":"Text","text":{"path":"/ui/rows/0/name"}}])json"));
	const auto MakeModel = [](const TCHAR* Rows)
	{
		return ParseJson(FString::Printf(TEXT(R"json({"ui":{"rows":[%s]}})json"), Rows));
	};
	const TSharedPtr<FJsonValue> Empty = MakeModel(TEXT(""));
	const TCHAR* SeededRows = TEXT(R"json({"name":"seeded"})json");
	const TSharedPtr<FJsonValue> Seeded = MakeModel(SeededRows);
	const TSharedPtr<FJsonValue> SeededAgain = MakeModel(SeededRows);
	const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
	if (!TestTrue(TEXT("The layout and the models parse"), Layout.IsValid() && Layout->TryGetArray(Components) && Empty.IsValid() && Seeded.IsValid() && SeededAgain.IsValid()) || Components == nullptr)
	{
		return false;
	}

	const TSharedRef<FA2UICatalog> Catalog = MakeShared<FA2UICatalog>();
	FA2UICatalog::RegisterBasicComponents(*Catalog);
	const TSharedRef<SA2UISurface> Surface = SNew(SA2UISurface).Catalog(Catalog);
	Surface->SetSurface(*Components, Empty->AsObject().ToSharedRef());

	const FString NamePath = TEXT("/ui/rows/0/name");
	const auto GetName = [&Surface, &NamePath]()
	{
		const TSharedPtr<FJsonValue> Name = Surface->GetModel()->Resolve(NamePath);
		return Name.IsValid() ? Name->AsString() : FString();
	};

	TestFalse(TEXT("A path into an array item the model lacks is refused"), Surface->SetModelValue(NamePath, MakeShared<FJsonValueString>(TEXT("refused"))));
	Surface->SetDataModel(Seeded->AsObject().ToSharedRef());
	Surface->Tick(FGeometry(), 0.0, 0.0f);
	TestEqual(TEXT("The refused value is not applied once the model has the item"), GetName(), FString(TEXT("seeded")));

	TestTrue(TEXT("The same path is written once the item exists"), Surface->SetModelValue(NamePath, MakeShared<FJsonValueString>(TEXT("typed"))));
	Surface->SetDataModel(SeededAgain->AsObject().ToSharedRef());
	Surface->Tick(FGeometry(), 0.0, 0.0f);
	TestEqual(TEXT("A written value outlives a refresh of the data"), GetName(), FString(TEXT("typed")));

	return true;
}

} // namespace UE::A2UI::Tests

#endif // WITH_AUTOMATION_TESTS
