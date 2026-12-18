// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "A2UICatalog.h"
#include "A2UIPointerTestWindow.h"
#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "A2UIVerseBindings.h"
#include "A2UIVerseLayout.h"
#include "A2UIVerseSurfaceProvider.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Layout/Children.h"
#include "Layout/Visibility.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Nodes/VerseCodeModelClass.h"
#include "SA2UISurface.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelToolsTarget.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"
#include "VerseValueHandle.h"
#include "Widgets/SWidget.h"

namespace A2UIVerseTestsPrivate
{

using namespace UE::A2UI;
using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

static const FName TestSurfaceId = TEXT("verse_layout_test");

/** The quest fixture in a test-scope model, with the real quest layout file served from memory beside it. */
struct FQuestFixture
{
	TUniquePtr<FTestScope> Scope;
	TSharedPtr<FVerseCodeModelTransactionContext> Transactions;
	TSharedPtr<FVerseLayoutMemoryFiles> Files;
	TSharedPtr<FVerseLayoutStore> Store;
	TSharedPtr<FVerseLayoutSurfaceProvider> Provider;
	TUniquePtr<FVerseSurfaceRelay> Relay;
	FString LayoutText;
	FString QuestKey;
	FString DragonKey;
	FString GuildKey;
	FString QuestBaseKey;

	bool Init(FAutomationTestBase& Test, const FString& ResourcesDirectory = FString())
	{
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("VerseContent"));
		UVerseCodeModelTransactionSubsystem* TransactionSubsystem = UVerseCodeModelTransactionSubsystem::Get();
		FString Source;
		if (!Plugin.IsValid() || TransactionSubsystem == nullptr || GEditor == nullptr)
		{
			Test.AddInfo(TEXT("The VerseContent plugin or the editor is not here, so the quest fixture is not drawn."));
			return false;
		}
		const FString Folder = Plugin->GetContentDir() / TEXT("QuestSample");
		if (!Test.TestTrue(TEXT("Reads the fixture"), FFileHelper::LoadFileToString(Source, *(Folder / TEXT("quest_sample.verse"))))
			|| !Test.TestTrue(TEXT("Reads the quest layout"), FFileHelper::LoadFileToString(LayoutText, *(Folder / TEXT("quest.a2ui.json")))))
		{
			return false;
		}

		Scope = MakeUnique<FTestScope>(Source);
		if (!Scope->ReportCompiled(Test))
		{
			return false;
		}
		GEditor->ResetTransaction(FText::FromString(TEXT("A2UI Verse test")));
		Transactions = FVerseCodeModelTransactionContext::Create(Scope->GetMutableCodeModel(), *TransactionSubsystem);
		Files = MakeShared<FVerseLayoutMemoryFiles>();
		Store = MakeShared<FVerseLayoutStore>(Files.ToSharedRef());
		const TSharedPtr<FVerseCodeModelTransactionContext> Captured = Transactions;
		Provider = MakeShared<FVerseLayoutSurfaceProvider>(TestSurfaceId, [Captured]() { return Captured; }, Store.ToSharedRef(), ResourcesDirectory);
		Relay = MakeUnique<FVerseSurfaceRelay>(Scope->GetMutableCodeModel(), Store);
		QuestKey = FTestScope::MakeTestVersePath(TEXT("quest_sample/quest")).ToString();
		DragonKey = FTestScope::MakeTestVersePath(TEXT("quest_sample/dragon_quest")).ToString();
		GuildKey = FTestScope::MakeTestVersePath(TEXT("quest_sample/guild")).ToString();
		QuestBaseKey = FTestScope::MakeTestVersePath(TEXT("quest_sample/quest_base")).ToString();
		WriteLayout(QuestKey, LayoutText);
		// Models cached by an earlier test under the same keys were built from another code model.
		NotifySurfaceDataChanged();
		return true;
	}

	~FQuestFixture()
	{
		Relay.Reset();
		Provider.Reset();
	}

	FVerseCodeModel& GetCodeModel() const
	{
		return Scope->GetMutableCodeModel();
	}

	FString GetLayoutFilename(const FString& Key) const
	{
		const TSharedPtr<FVerseCodeModelClass> Class = GetCodeModel().FindClass(MakeVersePath(Key)).Pin();
		return Class.IsValid() ? FVerseLayoutStore::GetLayoutFilename(*Class) : FString();
	}

	void WriteLayout(const FString& Key, const FString& Text) const
	{
		Files->Write(GetLayoutFilename(Key), Text);
	}

	TSharedPtr<FJsonObject> Build(const FString& Key) const
	{
		const TValueOrError<TSharedRef<FJsonObject>, FString> DataModel = BuildSurfaceDataModel(*Provider, Key, FString());
		return DataModel.HasValue() ? DataModel.GetValue().ToSharedPtr() : nullptr;
	}

	/** Runs an action as a surface does; answers the message. */
	FString Run(const FString& Key, const FString& Name, const TSharedRef<FJsonObject>& Context) const
	{
		Context->SetStringField(TEXT("classPath"), Key);
		FString Message;
		FString NewFieldName;
		RunSurfaceAction(*Provider, Name, *Context, Message, NewFieldName);
		return Message;
	}
};

static TSharedRef<FJsonObject> ParseObject(const FString& Text)
{
	TSharedPtr<FJsonObject> Object;
	FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Object);
	return Object.IsValid() ? Object.ToSharedRef() : MakeShared<FJsonObject>();
}

/** The value at a slash path of a data model, as text; numbers without a fraction are spelled as ints. */
static FString Read(const TSharedPtr<FJsonObject>& DataModel, const FString& Path)
{
	if (!DataModel.IsValid())
	{
		return TEXT("<no model>");
	}
	TArray<FString> Steps;
	Path.ParseIntoArray(Steps, TEXT("/"));
	TSharedPtr<FJsonValue> Value = MakeShared<FJsonValueObject>(DataModel);
	for (const FString& Step : Steps)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
		if (Value.IsValid() && Value->TryGetObject(Object))
		{
			Value = (*Object)->TryGetField(Step);
		}
		else if (Value.IsValid() && Value->TryGetArray(Array) && Step.IsNumeric() && Array->IsValidIndex(FCString::Atoi(*Step)))
		{
			Value = (*Array)[FCString::Atoi(*Step)];
		}
		else
		{
			return TEXT("<missing>");
		}
	}
	double Number = 0.0;
	if (Value.IsValid() && Value->Type == EJson::Number && Value->TryGetNumber(Number) && Number == FMath::RoundToDouble(Number))
	{
		return LexToString(static_cast<int64>(Number));
	}
	return Value.IsValid() ? Value->AsString() : TEXT("<missing>");
}

static int32 Count(const TSharedPtr<FJsonObject>& DataModel, const FString& Path)
{
	TArray<FString> Steps;
	Path.ParseIntoArray(Steps, TEXT("/"));
	const FString Last = Steps.Pop();
	TSharedPtr<FJsonObject> Object = DataModel;
	for (const FString& Step : Steps)
	{
		const TSharedPtr<FJsonObject>* Next = nullptr;
		if (!Object.IsValid() || !Object->TryGetObjectField(Step, Next))
		{
			return INDEX_NONE;
		}
		Object = *Next;
	}
	const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
	return Object.IsValid() && Object->TryGetArrayField(Last, Array) ? Array->Num() : INDEX_NONE;
}

/** Each shape row as `event->destination`, or `code` for an opaque one, joined by `|`. */
static FString HandlerSummary(const TSharedPtr<FJsonObject>& DataModel)
{
	TArray<FString> Rows;
	for (int32 Index = 0; Index < Count(DataModel, TEXT("bindings/handlers/rows")); ++Index)
	{
		const FString Row = FString::Printf(TEXT("bindings/handlers/rows/%d/"), Index);
		Rows.Add(Read(DataModel, Row + TEXT("opaque")) == TEXT("true") ? FString(TEXT("code")) : Read(DataModel, Row + TEXT("cells/EventType/text")) + TEXT("->") + Read(DataModel, Row + TEXT("cells/Factory/text")));
	}
	return FString::Join(Rows, TEXT("|"));
}

static FString StepNames(const TSharedPtr<FJsonObject>& DataModel)
{
	TArray<FString> Names;
	for (int32 Index = 0; Index < Count(DataModel, TEXT("bindings/steps/elements")); ++Index)
	{
		Names.Add(Read(DataModel, FString::Printf(TEXT("bindings/steps/elements/%d/fields/name/value"), Index)));
	}
	return FString::Join(Names, TEXT(","));
}

/** Counts OnModelEdited per class leaf while alive. */
struct FAnnouncements
{
	FVerseCodeModel& CodeModel;
	TMap<FString, int32> Counts;
	FDelegateHandle Handle;

	explicit FAnnouncements(FVerseCodeModel& InCodeModel)
		: CodeModel(InCodeModel)
	{
		Handle = CodeModel.Event().OnModelEdited().AddLambda([this](const UE::Core::FVersePath& VersePath)
		{
			++Counts.FindOrAdd(GetVersePathLeaf(VersePath));
		});
	}

	~FAnnouncements()
	{
		CodeModel.Event().OnModelEdited().Remove(Handle);
	}

	int32 Total() const
	{
		int32 Sum = 0;
		for (const TPair<FString, int32>& Pair : Counts)
		{
			Sum += Pair.Value;
		}
		return Sum;
	}
};

/** A provider that only counts its builds: what per-key invalidation is measured with, apart from Verse. */
class FCountingProvider : public IA2UISurfaceProvider
{
public:
	TMap<FString, TArray<FString>> DependenciesByKey;

	virtual FName GetSurfaceId() const override { return TEXT("a2ui_counting_test"); }
	virtual FString GetKeyField() const override { return TEXT("key"); }
	virtual FText GetDisplayName() const override { return FText::GetEmpty(); }
	virtual FSlateIcon GetIcon() const override { return FSlateIcon(); }
	virtual FName GetMenuName() const override { return NAME_None; }
	virtual FName GetMenuSection() const override { return NAME_None; }
	virtual FString GetDefaultLayoutFilename() const override { return FString(); }
	virtual FString GetActionsDirectory() const override { return FString(); }
	virtual FString GetAuthoringGuideText() const override { return FString(); }
	virtual TValueOrError<TSharedRef<FJsonObject>, FString> BuildDataModel(const FString& Key, const TArray<FString>& ValuePaths) const override
	{
		const TSharedRef<FJsonObject> Model = MakeShared<FJsonObject>();
		TArray<TSharedPtr<FJsonValue>> DependsOn;
		for (const FString& Dependency : DependenciesByKey.FindRef(Key))
		{
			DependsOn.Add(MakeShared<FJsonValueString>(Dependency));
		}
		Model->SetArrayField(TEXT("dependsOn"), DependsOn);
		return MakeValue(Model);
	}
	virtual void ApplyNewFieldName(FJsonObject& DataModel, const FString& NewFieldName) const override {}
	virtual FString DescribeActionError(const FString& ErrorText) const override { return ErrorText; }
	virtual FString GetTextSummary(const FString& Key, const FJsonObject& DataModel) const override { return Key; }
	virtual void RegisterComponents(FA2UICatalog& Catalog) const override {}
	virtual void RunInActionScope(const FString& Key, const FText& Description, TFunctionRef<bool()> Action) const override { Action(); }
};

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

} // namespace A2UIVerseTestsPrivate

// -----------------------------------------------------------------------------------------------------
// The quest layout's bindings over the fixture: values, the steps array with its
// element sub-bindings, the handler shape's rows with opaque rows and choices; and the refresh after an
// edit made elsewhere, through the per-class relay.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UIVerseBindingsTest, "System.A2UIEditor.Verse.Bindings", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UIVerseBindingsTest::RunTest(const FString& Parameters)
{
	using namespace A2UIVerseTestsPrivate;

	FQuestFixture Fixture;
	if (!Fixture.Init(*this))
	{
		return !HasAnyErrors();
	}

	const TSharedPtr<FJsonObject> Model = Fixture.Build(Fixture.QuestKey);
	TestEqual(TEXT("The layout is the quest's own"), Read(Model, TEXT("layout/inherited")), FString(TEXT("false")));
	TestEqual(TEXT("No layout errors"), Read(Model, TEXT("layoutErrorText")), FString());
	TestEqual(TEXT("Title"), Read(Model, TEXT("bindings/title/value")), FString(TEXT("Untitled quest")));
	TestEqual(TEXT("Title is a string"), Read(Model, TEXT("bindings/title/kind")), FString(TEXT("String")));
	TestEqual(TEXT("Reward"), Read(Model, TEXT("bindings/reward/value")), FString(TEXT("100")));
	TestEqual(TEXT("The quest declares its Reward, so it has no other default"), Read(Model, TEXT("bindings/reward/differsFromDefault")), FString(TEXT("false")));
	TestEqual(TEXT("Steps"), StepNames(Model), FString(TEXT("Find key,Open door")));
	TestEqual(TEXT("The first step's count"), Read(Model, TEXT("bindings/steps/elements/0/fields/count/value")), FString(TEXT("3")));
	TestEqual(TEXT("Steps may be reordered"), Read(Model, TEXT("bindings/steps/canReorder")), FString(TEXT("true")));
	TestEqual(TEXT("The last step cannot move down"), Read(Model, TEXT("bindings/steps/elements/1/canMoveDown")), FString(TEXT("false")));
	TestEqual(TEXT("Three handlers and the deferral, shown as code"), HandlerSummary(Model),
		FString(TEXT("kill_event->Make_dragon_quest|talk_event->Make_elder_quest|kill_event->Guild.Make_guild_quest|code")));
	TestEqual(TEXT("A handler's guards"), Read(Model, TEXT("bindings/handlers/rows/0/cells/Guards/text")), FString(TEXT("E.Count > 3")));
	TestEqual(TEXT("The deferral keeps its text"), Read(Model, TEXT("bindings/handlers/rows/3/text")), FString(TEXT("(super:)OnEvent(Event)")));
	TestEqual(TEXT("The deferral cannot be removed"), Read(Model, TEXT("bindings/handlers/rows/3/canRemove")), FString(TEXT("false")));
	TestEqual(TEXT("The last handler cannot move below the deferral"), Read(Model, TEXT("bindings/handlers/rows/2/canMoveDown")), FString(TEXT("false")));
	TestEqual(TEXT("Events from $EventType's constraint"), Count(Model, TEXT("bindings/handlers/choices/EventType")), 2);
	TestEqual(TEXT("The first event"), Read(Model, TEXT("bindings/handlers/choices/EventType/0/value")), FString(TEXT("kill_event")));
	TestTrue(TEXT("Destinations include the guild's factory"), Count(Model, TEXT("bindings/handlers/choices/Factory")) >= 4);
	TestTrue(TEXT("The model depends on the quest and its supertype"), Read(Model, TEXT("dependsOn/0")) == Fixture.QuestKey && Read(Model, TEXT("dependsOn/1")) == Fixture.QuestBaseKey);

	// An edit through the model, not the surface: the relay stales the quest's model and the next build reads it.
	const FVerseValueHandle Title = FVerseValueHandle::MakeField(Fixture.Transactions.ToSharedRef(), MakeVersePath(Fixture.QuestKey), TEXT("Title"));
	TestEqual(TEXT("Sets Title elsewhere"), Title.SetValue(TEXT("Dragon hunt")), EVerseHandleResult::Ok);
	TestEqual(TEXT("The surface reads the new Title"), Read(Fixture.Build(Fixture.QuestKey), TEXT("bindings/title/value")), FString(TEXT("Dragon hunt")));
	TestTrue(TEXT("Undoes it"), GEditor->UndoTransaction());
	TestEqual(TEXT("And the old one after undo"), Read(Fixture.Build(Fixture.QuestKey), TEXT("bindings/title/value")), FString(TEXT("Untitled quest")));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// Each stock action through RunSurfaceAction, as a layout fires it: one undo entry and one announcement
// each, and a refusal in the error slot of what was edited, with the class left as it was.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UIVerseStockActionsTest, "System.A2UIEditor.Verse.StockActions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UIVerseStockActionsTest::RunTest(const FString& Parameters)
{
	using namespace A2UIVerseTestsPrivate;

	FQuestFixture Fixture;
	if (!Fixture.Init(*this))
	{
		return !HasAnyErrors();
	}

	const FString& Quest = Fixture.QuestKey;
	FAnnouncements Announcements(Fixture.GetCodeModel());
	const auto Edit = [&](const TCHAR* What, const TCHAR* Name, const TCHAR* ContextJson)
	{
		const int32 Before = Announcements.Total();
		const FString Message = Fixture.Run(Quest, Name, ParseObject(ContextJson));
		TestEqual(*FString::Printf(TEXT("%s: taken"), What), Message, FString());
		TestEqual(*FString::Printf(TEXT("%s: one announcement"), What), Announcements.Total() - Before, 1);
	};

	Edit(TEXT("verse.set Title"), TEXT("verse.set"), TEXT(R"({"binding":"title","value":"The lost key"})"));
	Edit(TEXT("verse.set Reward"), TEXT("verse.set"), TEXT(R"({"binding":"reward","value":250})"));
	Edit(TEXT("verse.insert step"), TEXT("verse.insert"), TEXT(R"({"binding":"steps"})"));
	Edit(TEXT("verse.set step name"), TEXT("verse.set"), TEXT(R"({"binding":"steps","index":2,"field":"name","value":"Return the key"})"));
	Edit(TEXT("verse.move step"), TEXT("verse.move"), TEXT(R"({"binding":"steps","from":2,"to":0})"));
	Edit(TEXT("verse.remove step"), TEXT("verse.remove"), TEXT(R"({"binding":"steps","index":2})"));
	TSharedPtr<FJsonObject> Model = Fixture.Build(Quest);
	TestEqual(TEXT("Title after the edits"), Read(Model, TEXT("bindings/title/value")), FString(TEXT("The lost key")));
	TestEqual(TEXT("Reward after the edits"), Read(Model, TEXT("bindings/reward/value")), FString(TEXT("250")));
	TestEqual(TEXT("Steps after the edits"), StepNames(Model), FString(TEXT("Return the key,Find key")));

	Edit(TEXT("verse.shape.set destination"), TEXT("verse.shape.set"), TEXT(R"({"binding":"handlers","row":1,"hole":"Factory","value":"Make_reward_quest"})"));
	Edit(TEXT("verse.shape.add"), TEXT("verse.shape.add"), TEXT(R"({"binding":"handlers","values":{"EventType":"talk_event","Factory":"Make_dragon_quest"}})"));
	Edit(TEXT("verse.shape.move"), TEXT("verse.shape.move"), TEXT(R"({"binding":"handlers","from":3,"to":0})"));
	Edit(TEXT("verse.shape.remove"), TEXT("verse.shape.remove"), TEXT(R"({"binding":"handlers","row":1})"));
	Model = Fixture.Build(Quest);
	TestEqual(TEXT("Handlers after the edits"), HandlerSummary(Model),
		FString(TEXT("talk_event->Make_dragon_quest|talk_event->Make_reward_quest|kill_event->Guild.Make_guild_quest|code")));
	TestEqual(TEXT("Every announcement was the quest's"), Announcements.Counts.FindRef(TEXT("quest")), Announcements.Total());

	// Refusals: nothing changes, nothing is announced, the reason is in the slot the layout shows next to the value.
	const int32 BeforeRefusals = Announcements.Total();
	FString Message = Fixture.Run(Quest, TEXT("verse.set"), ParseObject(TEXT(R"({"binding":"reward","value":"plenty"})")));
	TestTrue(TEXT("A Reward that is not a number is refused"), Message.Contains(TEXT("not a number")));
	Model = Fixture.Build(Quest);
	TestEqual(TEXT("The refusal is in Reward's slot"), Read(Model, TEXT("bindings/reward/error")), Message);
	TestEqual(TEXT("Reward unchanged"), Read(Model, TEXT("bindings/reward/value")), FString(TEXT("250")));
	Message = Fixture.Run(Quest, TEXT("verse.shape.set"), ParseObject(TEXT(R"({"binding":"handlers","row":0,"hole":"Factory","value":"Make_no_such_quest"})")));
	Model = Fixture.Build(Quest);
	TestTrue(TEXT("A destination outside $Factory's constraint is refused"), Message.Contains(TEXT("subtype_of")));
	TestEqual(TEXT("In the cell's slot"), Read(Model, TEXT("bindings/handlers/rows/0/cells/Factory/error")), Message);
	TestEqual(TEXT("The reward slot was cleared by the next action"), Read(Model, TEXT("bindings/reward/error")), FString());
	Message = Fixture.Run(Quest, TEXT("verse.shape.remove"), ParseObject(TEXT(R"({"binding":"handlers","row":3})")));
	TestFalse(TEXT("The opaque deferral is not removed"), Message.IsEmpty());
	TestEqual(TEXT("In its row's slot"), Read(Fixture.Build(Quest), TEXT("bindings/handlers/rows/3/error")), Message);
	Message = Fixture.Run(Quest, TEXT("verse.shape.set"), ParseObject(TEXT(R"({"binding":"handlers","row":1,"rowKey":"kill_event|Make_dragon_quest","hole":"Guards","value":"E.Count > 1"})")));
	TestTrue(TEXT("A row whose key changed since it was drawn is not edited"), Message.Contains(TEXT("changed since it was drawn")));
	TestEqual(TEXT("Its guards are as they were"), Read(Fixture.Build(Quest), TEXT("bindings/handlers/rows/1/cells/Guards/text")), FString());
	Message = Fixture.Run(Quest, TEXT("verse.move"), ParseObject(TEXT(R"({"binding":"steps","from":0,"to":7})")));
	TestFalse(TEXT("A move past the end is refused"), Message.IsEmpty());
	TestEqual(TEXT("Shown on the element"), Read(Fixture.Build(Quest), TEXT("bindings/steps/elements/0/error")), Message);
	Message = Fixture.Run(Quest, TEXT("verse.set"), ParseObject(TEXT(R"({"binding":"nothing","value":1})")));
	TestFalse(TEXT("An unknown binding is refused"), Message.IsEmpty());
	TestEqual(TEXT("No refusal announced anything"), Announcements.Total(), BeforeRefusals);
	TestEqual(TEXT("The handlers are as they were"), HandlerSummary(Fixture.Build(Quest)),
		FString(TEXT("talk_event->Make_dragon_quest|talk_event->Make_reward_quest|kill_event->Guild.Make_guild_quest|code")));

	// Reset on the dragon quest, whose layout is the quest's: its Reward override is cleared.
	const FString& Dragon = Fixture.DragonKey;
	TestEqual(TEXT("The dragon quest's Reward differs from the quest's"), Read(Fixture.Build(Dragon), TEXT("bindings/reward/differsFromDefault")), FString(TEXT("true")));
	TestEqual(TEXT("verse.reset is taken"), Fixture.Run(Dragon, TEXT("verse.reset"), ParseObject(TEXT(R"({"binding":"reward"})"))), FString());
	Model = Fixture.Build(Dragon);
	TestEqual(TEXT("The dragon quest takes the quest's Reward now"), Read(Model, TEXT("bindings/reward/value")), FString(TEXT("250")));
	TestEqual(TEXT("And no longer differs"), Read(Model, TEXT("bindings/reward/differsFromDefault")), FString(TEXT("false")));

	// Undo walks back one action at a time: the reset, the four handler edits, the six value edits.
	for (int32 Step = 0; Step < 11; ++Step)
	{
		TestTrue(*FString::Printf(TEXT("Undo %d"), Step), GEditor->UndoTransaction());
	}
	Model = Fixture.Build(Quest);
	TestEqual(TEXT("Title back"), Read(Model, TEXT("bindings/title/value")), FString(TEXT("Untitled quest")));
	TestEqual(TEXT("Reward back"), Read(Model, TEXT("bindings/reward/value")), FString(TEXT("100")));
	TestEqual(TEXT("Steps back"), StepNames(Model), FString(TEXT("Find key,Open door")));
	TestEqual(TEXT("Handlers back"), HandlerSummary(Model), FString(TEXT("kill_event->Make_dragon_quest|talk_event->Make_elder_quest|kill_event->Guild.Make_guild_quest|code")));
	TestEqual(TEXT("The dragon quest's override is back"), Read(Fixture.Build(Dragon), TEXT("bindings/reward/value")), FString(TEXT("500")));
	TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());
	TestTrue(TEXT("Redo works too"), GEditor->RedoTransaction());
	TestEqual(TEXT("Title redone"), Read(Fixture.Build(Quest), TEXT("bindings/title/value")), FString(TEXT("The lost key")));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// Per-class invalidation: an edit of one class re-evaluates only the surfaces built for it or for a
// subclass; the others get their cached model back without their provider running.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UIVersePerClassInvalidationTest, "System.A2UIEditor.Verse.PerClassInvalidation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UIVersePerClassInvalidationTest::RunTest(const FString& Parameters)
{
	using namespace A2UIVerseTestsPrivate;

	{
		FCountingProvider Counting;
		Counting.DependenciesByKey.Add(TEXT("/a"), { TEXT("/base") });
		NotifySurfaceDataChanged();
		const auto Builds = [&Counting](const TCHAR* Key)
		{
			BuildSurfaceDataModel(Counting, Key, FString());
			return GetDataModelBuildCount(Counting.GetSurfaceId(), Key);
		};
		const int32 A = Builds(TEXT("/a"));
		const int32 B = Builds(TEXT("/b"));
		TestEqual(TEXT("A cached model is not built again"), Builds(TEXT("/a")), A);
		NotifyKeysChanged({ TEXT("/b") });
		TestEqual(TEXT("B's change leaves A cached"), Builds(TEXT("/a")), A);
		TestEqual(TEXT("B is built again"), Builds(TEXT("/b")), B + 1);
		NotifyKeysChanged({ TEXT("/BASE") });
		TestEqual(TEXT("A change of what A depends on stales A, keys compared without case"), Builds(TEXT("/a")), A + 1);
		TestEqual(TEXT("And not B"), Builds(TEXT("/b")), B + 1);
	}

	FQuestFixture Fixture;
	if (!Fixture.Init(*this))
	{
		return !HasAnyErrors();
	}
	Fixture.WriteLayout(Fixture.GuildKey, TEXT(R"({"components":[{"id":"root","component":"Text","text":{"path":"/className"}}]})"));
	const auto Builds = [&Fixture](const FString& Key)
	{
		Fixture.Build(Key);
		return GetDataModelBuildCount(TestSurfaceId, Key);
	};
	const int32 Quest = Builds(Fixture.QuestKey);
	const int32 Dragon = Builds(Fixture.DragonKey);
	const int32 Guild = Builds(Fixture.GuildKey);

	const FVerseValueHandle Title = FVerseValueHandle::MakeField(Fixture.Transactions.ToSharedRef(), MakeVersePath(Fixture.QuestKey), TEXT("Title"));
	TestEqual(TEXT("Edits the quest"), Title.SetValue(TEXT("Edited")), EVerseHandleResult::Ok);
	TestEqual(TEXT("The quest's surface is re-evaluated"), Builds(Fixture.QuestKey), Quest + 1);
	TestEqual(TEXT("So is the dragon quest's: it inherits Title"), Builds(Fixture.DragonKey), Dragon + 1);
	TestEqual(TEXT("The guild's surface is not"), Builds(Fixture.GuildKey), Guild);

	const int32 QuestAfter = GetDataModelBuildCount(TestSurfaceId, Fixture.QuestKey);
	const FVerseValueHandle DragonReward = FVerseValueHandle::MakeField(Fixture.Transactions.ToSharedRef(), MakeVersePath(Fixture.DragonKey), TEXT("Reward"));
	TestEqual(TEXT("Edits the dragon quest"), DragonReward.SetValue(int64(600)), EVerseHandleResult::Ok);
	TestEqual(TEXT("A subclass's edit does not re-evaluate its supertype's surface"), Builds(Fixture.QuestKey), QuestAfter);
	TestEqual(TEXT("The dragon quest's is"), Builds(Fixture.DragonKey), Dragon + 2);
	return true;
}

// -----------------------------------------------------------------------------------------------------
// Layout files: found for the class or the nearest supertype, a subclass's own file winning; binding
// paths checked against the model (problems shown, the rest still drawn); a class rename moves the file.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UIVerseLayoutFilesTest, "System.A2UIEditor.Verse.LayoutFiles", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UIVerseLayoutFilesTest::RunTest(const FString& Parameters)
{
	using namespace A2UIVerseTestsPrivate;

	FQuestFixture Fixture;
	if (!Fixture.Init(*this))
	{
		return !HasAnyErrors();
	}

	TSharedPtr<FJsonObject> Model = Fixture.Build(Fixture.DragonKey);
	TestEqual(TEXT("The dragon quest is drawn with the quest's layout"), Read(Model, TEXT("layout/className")), FString(TEXT("quest")));
	TestEqual(TEXT("Inherited"), Read(Model, TEXT("layout/inherited")), FString(TEXT("true")));
	TestEqual(TEXT("Its own Reward"), Read(Model, TEXT("bindings/reward/value")), FString(TEXT("500")));
	FA2UIKeyLayout KeyLayout;
	TestTrue(TEXT("The provider gives the layout's components for the dragon quest"), Fixture.Provider->FindKeyLayout(Fixture.DragonKey, KeyLayout) && KeyLayout.Components.Num() > 10);
	TArray<TSharedPtr<FJsonValue>> Components;
	GetSurfaceComponents(*Fixture.Provider, Fixture.DragonKey, Components);
	TestEqual(TEXT("And the editor draws them"), Components.Num(), KeyLayout.Components.Num());
	const FString FirstUri = GetSurfaceTemplateUri(*Fixture.Provider, Fixture.DragonKey);

	Fixture.WriteLayout(Fixture.DragonKey, TEXT(R"({"bindings":{"reward":{"value":"Reward"},"prize":{"value":"Prize"},"odd":{"shape":"no_such_shape"}},"components":[{"id":"root","component":"Text","text":{"path":"/bindings/reward/value"}}]})"));
	Fixture.Store->Reset();
	NotifySurfaceDataChanged();
	Model = Fixture.Build(Fixture.DragonKey);
	TestEqual(TEXT("A subclass's own file wins"), Read(Model, TEXT("layout/className")), FString(TEXT("dragon_quest")));
	TestNotEqual(TEXT("The template uri moved, so an open surface redraws"), GetSurfaceTemplateUri(*Fixture.Provider, Fixture.DragonKey), FirstUri);
	TestEqual(TEXT("Two binding problems"), Count(Model, TEXT("layoutErrors")), 2);
	TestTrue(TEXT("A path naming nothing is reported"), Read(Model, TEXT("layoutErrorText")).Contains(TEXT("'Prize' names no value of dragon_quest")));
	TestTrue(TEXT("An unknown shape is reported"), Read(Model, TEXT("layoutErrorText")).Contains(TEXT("no_such_shape")));
	TestEqual(TEXT("The good binding is still drawn"), Read(Model, TEXT("bindings/reward/value")), FString(TEXT("500")));
	TestEqual(TEXT("The quest keeps its own file"), Read(Fixture.Build(Fixture.QuestKey), TEXT("layout/className")), FString(TEXT("quest")));

	const TSharedRef<const FVerseLayoutFile> Broken = FVerseLayoutFile::Parse(TEXT("broken.a2ui.json"), TEXT(R"({"bindings":{"x":{}},"components":[{"id":"top","component":"Text"}]})"));
	TestTrue(TEXT("A file without a root is reported, not fatal"), Broken->Problems.ContainsByPredicate([](const FString& Problem) { return Problem.Contains(TEXT("root")); }));
	TestTrue(TEXT("A binding naming nothing is reported"), Broken->Problems.ContainsByPredicate([](const FString& Problem) { return Problem.Contains(TEXT("'x'")); }));

	// A class rename: the model renames the quest, the relay moves its layout file, and the check runs again.
	const FString OldFilename = Fixture.GetLayoutFilename(Fixture.QuestKey);
	const UE::Core::FVersePath Renamed = Fixture.GetCodeModel().RenameClass(MakeVersePath(Fixture.QuestKey), TEXT("journal_quest"));
	if (TestTrue(TEXT("Renames the quest"), Renamed.IsValid()))
	{
		const FString NewKey = Renamed.ToString();
		TestFalse(TEXT("The old file is gone"), Fixture.Files->Exists(OldFilename));
		TestTrue(TEXT("The file is named for the new class"), Fixture.Files->Exists(Fixture.GetLayoutFilename(NewKey)));
		Model = Fixture.Build(NewKey);
		TestEqual(TEXT("The renamed class keeps its layout"), Read(Model, TEXT("layout/className")), FString(TEXT("journal_quest")));
		TestEqual(TEXT("Its bindings still check"), Read(Model, TEXT("layoutErrorText")), FString());
		TestEqual(TEXT("And still read"), Read(Model, TEXT("bindings/title/value")), FString(TEXT("Untitled quest")));
	}
	return true;
}

// -----------------------------------------------------------------------------------------------------
// The quest layout drawn by the renderer, headless: the new widgets are built from the file, and their
// actions, dispatched as clicks would, edit the class through the stock actions. Then a step and a
// handler are dragged with the pointer, through a window.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UIVerseQuestSurfaceTest, "System.A2UIEditor.Verse.QuestSurface", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UIVerseQuestSurfaceTest::RunTest(const FString& Parameters)
{
	using namespace A2UIVerseTestsPrivate;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not running; the surface is not drawn."));
		return true;
	}
	FQuestFixture Fixture;
	if (!Fixture.Init(*this))
	{
		return !HasAnyErrors();
	}

	const TSharedRef<FA2UICatalog> Catalog = MakeShared<FA2UICatalog>();
	FA2UICatalog::RegisterBasicComponents(*Catalog);
	TArray<TPair<FString, TSharedRef<FJsonObject>>> Fired;
	const TSharedRef<SA2UISurface> Surface = SNew(SA2UISurface)
		.Catalog(Catalog)
		.OnAction_Lambda([&Fired](const FString& Name, const TSharedRef<FJsonObject>& Context) { Fired.Emplace(Name, Context); });
	TArray<TSharedPtr<FJsonValue>> Components;
	GetSurfaceComponents(*Fixture.Provider, Fixture.QuestKey, Components);
	Surface->SetSurface(Components, Fixture.Build(Fixture.QuestKey).ToSharedRef());
	const auto RunFired = [&]()
	{
		for (const TPair<FString, TSharedRef<FJsonObject>>& Action : Fired)
		{
			Fixture.Run(Fixture.QuestKey, Action.Key, Action.Value);
		}
		Fired.Reset();
		Surface->SetDataModel(Fixture.Build(Fixture.QuestKey).ToSharedRef());
		Surface->Tick(FGeometry(), 0.0, 0.0f);
	};

	TMap<FString, int32> Types;
	for (const SA2UISurface::FBuiltComponent& Built : Surface->GetBuiltComponents())
	{
		++Types.FindOrAdd(Built.Type);
	}
	TestEqual(TEXT("Reward is a NumberField, and each step's count"), Types.FindRef(TEXT("NumberField")), 3);
	TestEqual(TEXT("One Table"), Types.FindRef(TEXT("Table")), 1);
	TestEqual(TEXT("One ReorderableList"), Types.FindRef(TEXT("ReorderableList")), 1);
	TestTrue(TEXT("Error slots are drawn"), Types.FindRef(TEXT("ErrorText")) > 5);
	TestEqual(TEXT("The deferral is a code row"), Types.FindRef(TEXT("CodeText")), 1);
	TestEqual(TEXT("Two pickers per handler"), Types.FindRef(TEXT("ChoicePicker")), 6);

	TestTrue(TEXT("Add step fires"), Surface->TriggerAction(TEXT("steps_add"), FString()));
	TestTrue(TEXT("Add handler fires"), Surface->TriggerAction(TEXT("handlers_add"), FString()));
	RunFired();
	TSharedPtr<FJsonObject> Model = Fixture.Build(Fixture.QuestKey);
	TestEqual(TEXT("A step was added"), Count(Model, TEXT("bindings/steps/elements")), 3);
	TestEqual(TEXT("A handler with the first choices was added before the deferral"), HandlerSummary(Model),
		FString(TEXT("kill_event->Make_dragon_quest|talk_event->Make_elder_quest|kill_event->Guild.Make_guild_quest|kill_event->Make_dragon_quest|code")));

	// The list adds where the move starts and ends to the layout's context, as its Up button does.
	const TSharedPtr<FJsonObject> List = Surface->FindComponent(TEXT("steps_list"));
	Surface->DispatchAction(List->TryGetField(TEXT("moveAction")), TEXT("/bindings/steps/elements/0"), { { TEXT("from"), MakeShared<FJsonValueNumber>(1) }, { TEXT("to"), MakeShared<FJsonValueNumber>(0) } });
	const TSharedPtr<FJsonObject> Table = Surface->FindComponent(TEXT("handlers_table"));
	Surface->DispatchAction(Table->TryGetField(TEXT("removeAction")), TEXT("/bindings/handlers/rows/3"), { { TEXT("index"), MakeShared<FJsonValueNumber>(3) } });
	RunFired();
	Model = Fixture.Build(Fixture.QuestKey);
	TestEqual(TEXT("The steps moved"), StepNames(Model), FString(TEXT("Open door,Find key,")));
	TestEqual(TEXT("The added handler is removed"), HandlerSummary(Model), FString(TEXT("kill_event->Make_dragon_quest|talk_event->Make_elder_quest|kill_event->Guild.Make_guild_quest|code")));

	// A Reward that is not a number comes back as a refusal under the field.
	Surface->SetModelValue(TEXT("/bindings/reward/value"), MakeShared<FJsonValueString>(TEXT("plenty")));
	Surface->TriggerAction(TEXT("reward_field"), FString());
	RunFired();
	TestFalse(TEXT("The refusal is drawn under Reward"), Read(Fixture.Build(Fixture.QuestKey), TEXT("bindings/reward/error")).IsEmpty());

	FA2UIPointerTestWindow Window(Surface);
	Window.SaveScreenshot(TEXT("quest-at-rest"));
	// The grip of a row of a list or a table: the first image of its slot.
	const auto GetGrip = [&Surface](const TCHAR* ListId, int32 Row) -> TSharedPtr<SWidget>
	{
		const TSharedPtr<SWidget> Rows = FindWidgetOfType(Surface->FindBuiltWidget(ListId, FString()), TEXT("SA2UIRowList"));
		FChildren* Slots = Rows.IsValid() ? Rows->GetChildren() : nullptr;
		return Slots != nullptr && Row < Slots->Num() ? FindWidgetOfType(Slots->GetChildAt(Row), TEXT("SImage")) : nullptr;
	};
	const auto Drag = [&Window, &GetGrip, &Fired, &RunFired](const TCHAR* ListId, int32 From, int32 To)
	{
		Window.Redraw();
		const TSharedPtr<SWidget> FromGrip = GetGrip(ListId, From);
		const TSharedPtr<SWidget> ToGrip = GetGrip(ListId, To);
		bool bDragged = false;
		if (FromGrip.IsValid() && ToGrip.IsValid())
		{
			bDragged = Window.PressAndPull(FA2UIPointerTestWindow::GetPoint(FromGrip.ToSharedRef()));
			Window.MoveTo(FA2UIPointerTestWindow::GetPoint(ToGrip.ToSharedRef()));
			Window.SaveScreenshot(FString::Printf(TEXT("quest-%s-drag-row-%d-over-row-%d"), ListId, From, To));
			Window.Release();
		}
		const int32 FiredCount = Fired.Num();
		RunFired();
		return bDragged ? FiredCount : INDEX_NONE;
	};

	TestEqual(TEXT("A handler dragged two rows up fires one action"), Drag(TEXT("handlers_table"), 2, 0), 1);
	TestEqual(TEXT("And reads in the new order"), HandlerSummary(Fixture.Build(Fixture.QuestKey)), FString(TEXT("kill_event->Guild.Make_guild_quest|kill_event->Make_dragon_quest|talk_event->Make_elder_quest|code")));
	TestTrue(TEXT("One undo"), GEditor->UndoTransaction());
	TestEqual(TEXT("Puts the handler back"), HandlerSummary(Fixture.Build(Fixture.QuestKey)), FString(TEXT("kill_event->Make_dragon_quest|talk_event->Make_elder_quest|kill_event->Guild.Make_guild_quest|code")));
	Surface->SetDataModel(Fixture.Build(Fixture.QuestKey).ToSharedRef());
	Surface->Tick(FGeometry(), 0.0, 0.0f);

	const TSharedPtr<SWidget> DeferralGrip = GetGrip(TEXT("handlers_table"), 3);
	TestTrue(TEXT("The deferral shows no grip"), DeferralGrip.IsValid() && DeferralGrip->GetVisibility() == EVisibility::Hidden);
	TestEqual(TEXT("The deferral is not dragged"), Drag(TEXT("handlers_table"), 3, 0), static_cast<int32>(INDEX_NONE));
	TestEqual(TEXT("A handler dropped on the deferral fires nothing"), Drag(TEXT("handlers_table"), 0, 3), 0);
	TestEqual(TEXT("The handlers are as they were"), HandlerSummary(Fixture.Build(Fixture.QuestKey)), FString(TEXT("kill_event->Make_dragon_quest|talk_event->Make_elder_quest|kill_event->Guild.Make_guild_quest|code")));

	TestEqual(TEXT("A step dragged to the end fires one action"), Drag(TEXT("steps_list"), 0, 2), 1);
	TestEqual(TEXT("And the steps read in the new order"), StepNames(Fixture.Build(Fixture.QuestKey)), FString(TEXT("Find key,,Open door")));

	// A press on a step's name box is the box's: it takes the caret, and what is typed is committed.
	Window.Redraw();
	const TSharedPtr<SWidget> NameBox = FindWidgetOfType(Surface->FindBuiltWidget(TEXT("step_name"), TEXT("/bindings/steps/elements/1")), TEXT("SEditableText"));
	if (TestTrue(TEXT("The second step's name box is drawn"), NameBox.IsValid()))
	{
		TestFalse(TEXT("A pull on the name box starts no drag"), Window.PressAndPull(FA2UIPointerTestWindow::GetPoint(NameBox.ToSharedRef())));
		Window.Release();
		Window.Type(TEXT('x'));
		Window.PressEnter();
		RunFired();
		TestEqual(TEXT("Typing in a step's name box still works"), StepNames(Fixture.Build(Fixture.QuestKey)), FString(TEXT("Find key,x,Open door")));
	}
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A script action that raises: its edits are put back, nothing is recorded, and the traceback is kept
// for the surface. Skipped when the editor runs without Python.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FA2UIVersePythonErrorTest, "System.A2UIEditor.Verse.PythonErrorCancels", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FA2UIVersePythonErrorTest::RunTest(const FString& Parameters)
{
	using namespace A2UIVerseTestsPrivate;

	const FString Resources = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / TEXT("A2UIVerse"));
	FFileHelper::SaveStringToFile(FString(TEXT(
		"import unreal\n"
		"unreal.VerseCodeModelTools.set_value(context['classPath'], 'Title', '\"Half done\"')\n"
		"raise RuntimeError('the second half failed')\n")), *(Resources / TEXT("Actions/raise_after_edit.py")));
	FFileHelper::SaveStringToFile(FString(TEXT(
		"import unreal\n"
		"try:\n"
		"    unreal.VerseCodeModelTools.set_value(context['classPath'], 'Reward', '\"not a number\"')\n"
		"except Exception:\n"
		"    pass\n"
		"unreal.VerseCodeModelTools.set_value(context['classPath'], 'Title', '\"Kept\"')\n")), *(Resources / TEXT("Actions/catch_and_continue.py")));

	FQuestFixture Fixture;
	if (!Fixture.Init(*this, Resources))
	{
		return !HasAnyErrors();
	}

	const FScopedVerseCodeModelToolsTarget ToolsTarget(Fixture.Transactions.ToSharedRef());
	const TSharedRef<FJsonObject> Context = ParseObject(TEXT(R"({"script":"raise_after_edit.py"})"));
	const FString Message = Fixture.Run(Fixture.QuestKey, TEXT("run_python"), Context);
	if (Message == TEXT("Python is not available in this editor."))
	{
		AddInfo(TEXT("Python is not available in this editor: the script actions are not run."));
		TestEqual(TEXT("Without Python, a script action says so"), Message, FString(TEXT("Python is not available in this editor.")));
		TestEqual(TEXT("And edits nothing"), Read(Fixture.Build(Fixture.QuestKey), TEXT("bindings/title/value")), FString(TEXT("Untitled quest")));
		return true;
	}

	TestTrue(TEXT("The message is the error"), Message.Contains(TEXT("the second half failed")));
	TestEqual(TEXT("The first half was put back"), Read(Fixture.Build(Fixture.QuestKey), TEXT("bindings/title/value")), FString(TEXT("Untitled quest")));
	TestFalse(TEXT("Nothing was recorded"), GEditor->Trans->CanUndo());
	const FString Traceback = GetLastActionTraceback(TestSurfaceId, Fixture.QuestKey);
	TestTrue(TEXT("The traceback is kept"), Traceback.Contains(TEXT("Traceback")) && Traceback.Contains(TEXT("raise_after_edit.py")));
	TestEqual(TEXT("And given to the surface"), Read(Fixture.Build(Fixture.QuestKey), TEXT("traceback")), Traceback);

	// A refused tool call the script catches is refused alone: what the script does next stands, as one undo step.
	const FString CaughtMessage = Fixture.Run(Fixture.QuestKey, TEXT("run_python"), ParseObject(TEXT(R"({"script":"catch_and_continue.py"})")));
	TestEqual(TEXT("The script went through"), CaughtMessage, FString());
	TSharedPtr<FJsonObject> Model = Fixture.Build(Fixture.QuestKey);
	TestEqual(TEXT("Its edit stands"), Read(Model, TEXT("bindings/title/value")), FString(TEXT("Kept")));
	TestEqual(TEXT("The refused one changed nothing"), Read(Model, TEXT("bindings/reward/value")), FString(TEXT("100")));
	TestEqual(TEXT("The traceback is gone after an action that did not raise"), Read(Model, TEXT("traceback")), FString());
	TestTrue(TEXT("One undo step"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undone"), Read(Fixture.Build(Fixture.QuestKey), TEXT("bindings/title/value")), FString(TEXT("Untitled quest")));
	TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());
	IFileManager::Get().DeleteDirectory(*Resources, false, true);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
