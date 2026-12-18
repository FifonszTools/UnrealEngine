// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseCodeModelMemoryReport.h"

#include "Api/VerseCodeModelDebug.h"
#include "Containers/Array.h"
#include "Documents/VerseSourceDocumentSubsystem.h"
#include "Documents/VerseSourceWorkspace.h"
#include "Internationalization/Text.h"
#include "Styling/AppStyle.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

void SVerseCodeModelMemoryReport::Construct(const FArguments& InArgs)
{
	ChildSlot
	[
		SNew(SExpandableArea)
		.AreaTitle(LOCTEXT("MemoryReportTitle", "Code Model Memory"))
		.InitiallyCollapsed(true)
		.OnAreaExpansionChanged(this, &SVerseCodeModelMemoryReport::OnExpansionChanged)
		.ToolTipText(LOCTEXT("MemoryReportToolTip", "What the Verse code model allocates, in three groups: the reader's caches, the model's class and module instances, and the project its program was compiled from. Class instances count their object only, not the fields and values they own; the body trees their functions hold, and the initializers their fields hold as expressions, have a row each. The compiled Verse program itself is not measured."))
		.BodyContent()
		[
			SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Left)
			.Padding(0.0f, 0.0f, 0.0f, 4.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("MemoryReportRefresh", "Refresh"))
				.OnClicked(this, &SVerseCodeModelMemoryReport::OnRefreshClicked)
			]

			// The report spans the tab: left unconstrained, the tables would put their numbers a tab's width from
			// their labels.
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Left)
			[
				SAssignNew(ReportBox, SBox)
			]
		]
	];
}

void SVerseCodeModelMemoryReport::Refresh()
{
	if (bIsExpanded && ReportBox.IsValid())
	{
		ReportBox->SetContent(MakeReport());
	}
}

FReply SVerseCodeModelMemoryReport::OnRefreshClicked()
{
	Refresh();
	return FReply::Handled();
}

void SVerseCodeModelMemoryReport::OnExpansionChanged(bool bInIsExpanded)
{
	bIsExpanded = bInIsExpanded;
	Refresh();
}

TSharedRef<SWidget> SVerseCodeModelMemoryReport::MakeReport() const
{
	TSharedRef<SWidget> EditorTable = SNew(STextBlock).Text(LOCTEXT("MemoryReportNoCodeModel", "The Verse code model is not available."));
	if (const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get())
	{
		EditorTable = MakeCodeModelTable(CodeModelSubsystem->GetCodeModel(), EProjectSource::OfCompiler);
	}

	TArray<FText> TextEditorNotes;

	TSharedRef<SWidget> TextEditorTable = SNew(STextBlock).Text(LOCTEXT("MemoryReportNoTextEditor", "The Verse text editor is not available."));
	if (const UVerseSourceDocumentSubsystem* DocumentSubsystem = UVerseSourceDocumentSubsystem::Get())
	{
		const FVerseSourceWorkspace& Workspace = DocumentSubsystem->GetWorkspace();
		if (const FVerseCodeModel* CompiledCodeModel = Workspace.GetCompiledCodeModel())
		{
			// OfProgram: the compiler of the text editor was handed the editor's project source, which the editor's table lists.
			TextEditorTable = MakeCodeModelTable(*CompiledCodeModel, EProjectSource::OfProgram);
		}
		else
		{
			TextEditorTable = SNew(STextBlock).Text(LOCTEXT("MemoryReportNoCompiledText", "The text editor holds no compiled program."));
		}

		const FVerseSourceWorkspace::FTextMemory TextMemory = Workspace.GetTextMemory();
		TextEditorNotes.Add(FText::Format(LOCTEXT("MemoryReportDocuments", "Open documents: {0}, holding {1} of text"),
			FText::AsNumber(TextMemory.DocumentNum), FText::AsMemory(TextMemory.TextSize)));
	}

	auto MakeSection = [](const FText& Title, const FText& ToolTip, const TSharedRef<SWidget>& Table, const TArray<FText>& Notes)
	{
		TSharedRef<SVerticalBox> Section = SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 4.0f)
			[
				SNew(STextBlock)
				.Text(Title)
				.ToolTipText(ToolTip)
				.Font(FAppStyle::GetFontStyle("NormalFontBold"))
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 6.0f)
			[
				Table
			];

		for (const FText& Note : Notes)
		{
			Section->AddSlot()
			.AutoHeight()
			[
				SNew(STextBlock)
				.Text(Note)
			];
		}

		return SNew(SBox)
			.MinDesiredWidth(420.0f)
			[
				Section
			];
	};

	return SNew(SHorizontalBox)

		+ SHorizontalBox::Slot()
		.AutoWidth()
		.Padding(0.0f, 0.0f, 32.0f, 0.0f)
		[
			MakeSection(LOCTEXT("MemoryReportEditorSection", "Editor"),
				LOCTEXT("MemoryReportEditorSectionToolTip", "The editor's code model, over the program the editor's Verse builds compile."),
				EditorTable, TArray<FText>())
		]

		+ SHorizontalBox::Slot()
		.AutoWidth()
		[
			MakeSection(LOCTEXT("MemoryReportTextEditorSection", "Text editor (local compiler)"),
				LOCTEXT("MemoryReportTextEditorSectionToolTip", "The code model the Verse text editor keeps over the program its local compiler last compiled the open documents' unsaved text into. There is none before a text compiles, after a Verse build, and once every document is back to its file's text. That program is a second one beside the editor's and, like the editor's, is not counted. It is compiled from a copy of the project source, which the program keeps: the Project group gives its files and text."),
				TextEditorTable, TextEditorNotes)
		];
}

TSharedRef<SWidget> SVerseCodeModelMemoryReport::MakeCodeModelTable(const FVerseCodeModel& CodeModel, EProjectSource ProjectSource) const
{
	const FVerseCodeModelMemoryReport Report = CodeModel.Debug().GetMemoryReport();

	TSharedRef<SGridPanel> Grid = SNew(SGridPanel).FillColumn(0, 1.0f);
	int32 Row = 0;
	auto AddRow = [&Grid, &Row](const FText& Label, const FText& Entries, const FText& Evictable, const FText& Size,
		const FText& EvictableToolTip = FText::GetEmpty(), const FText& LabelToolTip = FText::GetEmpty())
	{
		Grid->AddSlot(0, Row).Padding(0.0f, 1.0f, 8.0f, 1.0f)[SNew(STextBlock).Text(Label).ToolTipText(LabelToolTip)];
		Grid->AddSlot(1, Row).Padding(0.0f, 1.0f, 8.0f, 1.0f).HAlign(HAlign_Right)[SNew(STextBlock).Text(Entries)];
		Grid->AddSlot(2, Row).Padding(0.0f, 1.0f, 8.0f, 1.0f).HAlign(HAlign_Right)[SNew(STextBlock).Text(Evictable).ToolTipText(EvictableToolTip)];
		Grid->AddSlot(3, Row).Padding(0.0f, 1.0f).HAlign(HAlign_Right)[SNew(STextBlock).Text(Size)];
		++Row;
	};

	AddRow(LOCTEXT("MemoryReportCacheColumn", "Cache"), LOCTEXT("MemoryReportEntriesColumn", "Entries"),
		LOCTEXT("MemoryReportEvictableColumn", "Evictable"), LOCTEXT("MemoryReportSizeColumn", "Size"),
		LOCTEXT("MemoryReportEvictableToolTip", "Entries only the cache holds a shared reference to, with no unsaved edits and not added in the model: what the next Verse build evicts, unless vce.CodeModel.EnableCacheEvictionOnVerseRebuild is off. A client holding just a weak pointer to one is not counted, and sees it expire."));

	auto AddGroup = [&Grid, &Row](const FText& Label, const FText& ToolTip)
	{
		Grid->AddSlot(0, Row).ColumnSpan(4).Padding(0.0f, Row > 1 ? 10.0f : 4.0f, 0.0f, 1.0f)
		[
			SNew(STextBlock)
			.Text(Label)
			.ToolTipText(ToolTip)
			.Font(FAppStyle::GetFontStyle("NormalFontBold"))
		];
		++Row;
	};
	auto AddCacheRow = [&AddRow](const FVerseCodeModelCacheMemory& Cache)
	{
		AddRow(FText::FromName(Cache.Name), FText::AsNumber(Cache.Num),
			Cache.EvictableNum.IsSet() ? FText::AsNumber(*Cache.EvictableNum) : FText::GetEmpty(),
			FText::AsMemory(Cache.AllocatedSize));
	};
	auto IsReaderCache = [](const FVerseCodeModelCacheMemory& Cache)
	{
		return Cache.Name.ToString().StartsWith(TEXT("Reader."));
	};

	AddGroup(LOCTEXT("MemoryReportReaderGroup", "Reader"),
		LOCTEXT("MemoryReportReaderGroupToolTip", "The program reader and the maps it derives from the program by one sweep of it: every class, field and definition by its Verse path."));
	for (const FVerseCodeModelCacheMemory& Cache : Report.Caches)
	{
		if (IsReaderCache(Cache))
		{
			AddCacheRow(Cache);
		}
	}
	AddRow(LOCTEXT("MemoryReportReaderTotal", "Reader total"), FText::GetEmpty(), FText::GetEmpty(), FText::AsMemory(Report.ReaderSize));

	FText CacheBuildText = LOCTEXT("MemoryReportNoCacheBuild", "Caches not built yet");
	if (Report.LastCacheBuildTime.GetTicks() != 0)
	{
		FNumberFormattingOptions Milliseconds;
		Milliseconds.SetMinimumFractionalDigits(1).SetMaximumFractionalDigits(1);

		// AsTime takes UTC and shows it in local time.
		CacheBuildText = FText::Format(
			Report.bLastCacheBuildOffGameThread
				? LOCTEXT("MemoryReportCacheBuildOffGameThread", "Last cache build: {0} ms on the build thread, taken at {1}")
				: LOCTEXT("MemoryReportCacheBuild", "Last cache build: {0} ms at {1}"),
			FText::AsNumber(Report.LastCacheBuildSeconds * 1000.0, &Milliseconds),
			FText::AsTime(Report.LastCacheBuildTime));
	}

	Grid->AddSlot(0, Row).ColumnSpan(4).Padding(0.0f, 1.0f)[SNew(STextBlock).Text(CacheBuildText)];
	++Row;

	AddGroup(LOCTEXT("MemoryReportModelGroup", "Model"),
		LOCTEXT("MemoryReportModelGroupToolTip", "The class and module instances the model holds for the classes something asked for, with the expression trees they own."));
	for (const FVerseCodeModelCacheMemory& Cache : Report.Caches)
	{
		if (IsReaderCache(Cache))
		{
			continue;
		}

		AddCacheRow(Cache);
		if (Cache.Name != FName("Model.ClassInstances"))
		{
			continue;
		}

		const FText ReasonToolTip = LOCTEXT("MemoryReportReasonToolTip", "Why class instances are not evictable. Each reason is counted on its own, so one instance can count under several.");
		AddRow(LOCTEXT("MemoryReportShared", "  Held by another owner"), FText::AsNumber(Report.SharedInstanceNum), FText::GetEmpty(), FText::GetEmpty(),
			FText::GetEmpty(), LOCTEXT("MemoryReportSharedToolTip", "Instances something besides the cache holds a shared reference to: an undo record, which keeps it until the undo history is reset, or a client keeping it alive. Each reason is counted on its own, so one instance can count under several."));
		AddRow(LOCTEXT("MemoryReportModified", "  Unsaved edits"), FText::AsNumber(Report.ModifiedInstanceNum), FText::GetEmpty(), FText::GetEmpty(),
			FText::GetEmpty(), ReasonToolTip);
		AddRow(LOCTEXT("MemoryReportAdded", "  Added, not saved"), FText::AsNumber(Report.AddedInstanceNum), FText::GetEmpty(), FText::GetEmpty(),
			FText::GetEmpty(), ReasonToolTip);
	}

	AddRow(LOCTEXT("MemoryReportExtracted", "Extracted since last build"), FText::AsNumber(Report.ExtractedSinceModelChangeNum), FText::GetEmpty(), FText::GetEmpty(),
		FText::GetEmpty(), LOCTEXT("MemoryReportExtractedToolTip", "Classes extracted into the cache since the last model change. Right after a build, these are evicted classes something asked for again, such as a shown class and the supertypes it resolves."));

	AddRow(LOCTEXT("MemoryReportInstanceFields", "Instance fields (not sized)"), FText::AsNumber(Report.InstanceFieldNum), FText::GetEmpty(), FText::GetEmpty());
	AddRow(LOCTEXT("MemoryReportBodies", "Function bodies"), FText::AsNumber(Report.BodyNodeNum), FText::GetEmpty(), FText::AsMemory(Report.BodySize),
		FText::GetEmpty(), FText::Format(LOCTEXT("MemoryReportBodiesToolTip", "Expression nodes in the body trees the cached class instances hold, across {0} functions, and the bytes those trees allocate: each node's object, texts and child arrays. The values literals wrap are not counted."), FText::AsNumber(Report.BodyNum)));
	AddRow(LOCTEXT("MemoryReportInitializers", "Initializer expressions"), FText::AsNumber(Report.InitializerExpressionNodeNum), FText::GetEmpty(), FText::AsMemory(Report.InitializerExpressionSize),
		FText::GetEmpty(), FText::Format(LOCTEXT("MemoryReportInitializersToolTip", "Expression nodes in the {0} field initializers the cached class instances hold as an expression, such as a named constant, a call or arithmetic, and the bytes those trees allocate, counted as a function body's are."), FText::AsNumber(Report.InitializerExpressionNum)));
	AddRow(LOCTEXT("MemoryReportModelTotal", "Model total"), FText::GetEmpty(), FText::GetEmpty(), FText::AsMemory(Report.TotalSize - Report.ReaderSize));

	AddGroup(LOCTEXT("MemoryReportProjectGroup", "Project"),
		LOCTEXT("MemoryReportProjectGroupToolTip", "What the program this model reads was compiled from, and the program itself."));

	const FText NotAvailable = LOCTEXT("MemoryReportNotAvailable", "N/A");
	const FText ProjectSourceLabel = LOCTEXT("MemoryReportProjectSource", "Project source");
	const TOptional<FVerseCodeModelSourceProjectMemory>& SourceProject = ProjectSource == EProjectSource::OfCompiler ? Report.ProjectSource : Report.ProgramSourceProject;
	const FText SourceProjectToolTip = ProjectSource == EProjectSource::OfCompiler
		? LOCTEXT("MemoryReportCompilerProjectSourceToolTip", "The copy of the project's Verse packages the compiler keeps from one Verse build to the next, for the compiles of typed text.")
		: LOCTEXT("MemoryReportProgramProjectSourceToolTip", "The copy of the project source this model's program was compiled from, which lives as long as the program.");
	if (SourceProject.IsSet())
	{
		AddRow(ProjectSourceLabel, FText::AsNumber(SourceProject->FileNum), FText::GetEmpty(), FText::AsMemory(SourceProject->TextSize), FText::GetEmpty(),
			FText::Format(LOCTEXT("MemoryReportProjectSourceToolTip", "{0} Entries are its files and digests, across {1} packages; {2} of them keep their text in memory, and the size is that text alone."),
				SourceProjectToolTip, FText::AsNumber(SourceProject->PackageNum), FText::AsNumber(SourceProject->InMemoryFileNum)));
	}
	else
	{
		AddRow(ProjectSourceLabel, FText::GetEmpty(), FText::GetEmpty(), NotAvailable, FText::GetEmpty(),
			FText::Format(LOCTEXT("MemoryReportNoProjectSourceToolTip", "{0} There is none at the moment."), SourceProjectToolTip));
	}
	AddRow(LOCTEXT("MemoryReportSemanticProgram", "Semantic program"), FText::GetEmpty(), FText::GetEmpty(), NotAvailable, FText::GetEmpty(),
		LOCTEXT("MemoryReportSemanticProgramToolTip", "The compiled program the caches point into: its syntax trees, definitions and types. Not measured."));

	const SIZE_T ProjectSize = SourceProject.IsSet() ? SourceProject->TextSize : 0;
	const FText SemanticProgramNote = LOCTEXT("MemoryReportSemanticProgramNote", "The semantic program is not measured, so it is not in this figure.");
	AddRow(LOCTEXT("MemoryReportProjectTotal", "Project total"), FText::GetEmpty(), FText::GetEmpty(), SourceProject.IsSet() ? FText::AsMemory(ProjectSize) : NotAvailable,
		FText::GetEmpty(), SemanticProgramNote);

	Grid->AddSlot(0, Row).ColumnSpan(3).Padding(0.0f, 10.0f, 8.0f, 1.0f)
	[
		SNew(STextBlock)
		.Text(LOCTEXT("MemoryReportTotal", "Total"))
		.ToolTipText(FText::Format(LOCTEXT("MemoryReportTotalToolTip", "The reader total, the model total and the project total. {0}"), SemanticProgramNote))
		.Font(FAppStyle::GetFontStyle("NormalFontBold"))
	];
	Grid->AddSlot(3, Row).Padding(0.0f, 10.0f, 0.0f, 1.0f).HAlign(HAlign_Right)
	[
		SNew(STextBlock)
		.Text(FText::AsMemory(Report.TotalSize + ProjectSize))
		.Font(FAppStyle::GetFontStyle("NormalFontBold"))
	];

	return Grid;
}

#undef LOCTEXT_NAMESPACE
