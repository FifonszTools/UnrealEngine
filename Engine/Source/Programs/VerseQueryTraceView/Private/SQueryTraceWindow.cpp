// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SQueryTraceWindow.h"

#include "QueryTraceAnalyzer.h"
#include "QueryTraceModel.h"
#include "SQueryTimeline.h"
#include "VerseQueryTraceView.h"

#include "GenericPlatform/GenericPlatformFile.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Styling/AppStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STableRow.h"

namespace
{
	const int32 MaxTraceFiles = 500;

	const FLinearColor ActiveTabColor(0.09f, 0.09f, 0.09f, 1.0f);
	const FLinearColor InactiveTabColor(0.03f, 0.03f, 0.03f, 1.0f);

	// Where VerseTestIncremental writes a trace that is given no file name
	FString GetDefaultTraceDirectory()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::EngineDir(), TEXT("Programs/VerseTestIncremental/Saved/Traces")));
	}

	FString GetDirectoriesFileName()
	{
		return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("TraceDirectories.txt"));
	}

	FString FormatFileSize(int64 Size)
	{
		if (Size < 1024 * 1024)
		{
			return FString::Printf(TEXT("%.0f KB"), static_cast<double>(Size) / 1024.0);
		}
		return FString::Printf(TEXT("%.1f MB"), static_cast<double>(Size) / (1024.0 * 1024.0));
	}
}

void SQueryTraceWindow::Construct(const FArguments& InArgs)
{
	LoadDirectories();
	ScanTraceFiles();

	ChildSlot
	[
		SNew(SSplitter)
		+ SSplitter::Slot()
		.Value(0.2f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(6.0f, 4.0f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Traces, newest first")))
				.ToolTipText(FText::FromString(TEXT("Double click a trace to open it")))
			]
			+ SVerticalBox::Slot()
			.FillHeight(1.0f)
			[
				SAssignNew(TraceFileList, SListView<TSharedPtr<FQueryTraceFile>>)
				.ListItemsSource(&TraceFiles)
				.SelectionMode(ESelectionMode::Single)
				.OnGenerateRow(this, &SQueryTraceWindow::MakeTraceFileRow)
				.OnMouseButtonDoubleClick(this, &SQueryTraceWindow::OnTraceFileDoubleClicked)
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(6.0f, 4.0f)
			[
				SAssignNew(StatusText, STextBlock)
				.AutoWrapText(true)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
		]
		+ SSplitter::Slot()
		.Value(0.8f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SAssignNew(TabStrip, SHorizontalBox)
			]
			+ SVerticalBox::Slot()
			.FillHeight(1.0f)
			[
				SAssignNew(TabContent, SBorder)
				.BorderImage(FAppStyle::Get().GetBrush("NoBorder"))
				.Padding(0.0f)
			]
		]
	];

	SelectTab(INDEX_NONE);
	RegisterActiveTimer(1.0f, FWidgetActiveTimerDelegate::CreateSP(this, &SQueryTraceWindow::OnScanTimer));
}

void SQueryTraceWindow::OpenTrace(const FString& InPath)
{
	const FString Path = FPaths::ConvertRelativePathToFull(InPath);

	const int32 OpenIndex = OpenTraces.IndexOfByPredicate([&Path](const FOpenTrace& Open) { return Open.Path.Equals(Path, ESearchCase::IgnoreCase); });
	if (OpenIndex != INDEX_NONE)
	{
		SelectTab(OpenIndex);
		return;
	}

	const TSharedRef<FQueryTraceModel> Model = MakeShared<FQueryTraceModel>();
	FString Error;
	if (!LoadQueryTraceFile(Path, *Model, Error))
	{
		UE_LOGF(LogVerseQueryTraceView, Warning, "%ls", *Error);
		StatusText->SetText(FText::FromString(Error));
		return;
	}
	StatusText->SetText(FText::GetEmpty());

	const FString Summary = FString::Printf(TEXT("%d executions of %d queries, %d rows, %.3f s    %s"),
		Model->Executions.Num(), Model->QueryNames.Num(), Model->Rows.Num(), Model->EndTime - Model->StartTime, *Path);
	UE_LOGF(LogVerseQueryTraceView, Display, "%ls", *Summary);

	FOpenTrace& Open = OpenTraces.AddDefaulted_GetRef();
	Open.Path = Path;
	Open.Content =
		SNew(SVerticalBox)
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(6.0f, 4.0f)
		[
			SNew(STextBlock)
			.Text(FText::FromString(Summary))
		]
		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SNew(SQueryTimeline)
			.Model(Model)
		];

	AddDirectory(FPaths::GetPath(Path));
	SelectTab(OpenTraces.Num() - 1);
}

void SQueryTraceWindow::SelectTab(int32 Index)
{
	ActiveTab = OpenTraces.IsValidIndex(Index) ? Index : INDEX_NONE;
	if (ActiveTab != INDEX_NONE)
	{
		TabContent->SetContent(OpenTraces[ActiveTab].Content.ToSharedRef());
	}
	else
	{
		TabContent->SetContent(
			SNew(SBox)
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Double click a trace on the left to open it.\nVerseTestIncremental writes one with -trace=VerseQuery.")))
				.Justification(ETextJustify::Center)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]);
	}
	RebuildTabStrip();
}

void SQueryTraceWindow::CloseTab(int32 Index)
{
	if (!OpenTraces.IsValidIndex(Index))
	{
		return;
	}

	OpenTraces.RemoveAt(Index);

	// The tab that takes the place of the active one, or the one before it
	int32 NewActive = ActiveTab;
	if (Index < ActiveTab || ActiveTab >= OpenTraces.Num())
	{
		--NewActive;
	}
	SelectTab(NewActive);
}

void SQueryTraceWindow::RebuildTabStrip()
{
	TabStrip->ClearChildren();
	for (int32 Index = 0; Index < OpenTraces.Num(); ++Index)
	{
		const bool bActive = Index == ActiveTab;
		TabStrip->AddSlot()
		.AutoWidth()
		.Padding(0.0f, 0.0f, 1.0f, 0.0f)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::Get().GetBrush("WhiteBrush"))
			.BorderBackgroundColor(bActive ? ActiveTabColor : InactiveTabColor)
			.Padding(2.0f)
			.ToolTipText(FText::FromString(OpenTraces[Index].Path))
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.Text(FText::FromString(FPaths::GetBaseFilename(OpenTraces[Index].Path)))
					.OnClicked_Lambda([this, Index]()
					{
						SelectTab(Index);
						return FReply::Handled();
					})
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.Text(FText::FromString(TEXT("x")))
					.ToolTipText(FText::FromString(TEXT("Close")))
					.OnClicked_Lambda([this, Index]()
					{
						CloseTab(Index);
						return FReply::Handled();
					})
				]
			]
		];
	}
}

void SQueryTraceWindow::LoadDirectories()
{
	Directories.Reset();
	Directories.Add(GetDefaultTraceDirectory());

	TArray<FString> Saved;
	FFileHelper::LoadFileToStringArray(Saved, *GetDirectoriesFileName());
	for (const FString& Directory : Saved)
	{
		if (!Directory.IsEmpty())
		{
			Directories.AddUnique(Directory);
		}
	}
}

void SQueryTraceWindow::AddDirectory(const FString& Directory)
{
	if (Directories.ContainsByPredicate([&Directory](const FString& Known) { return Known.Equals(Directory, ESearchCase::IgnoreCase); }))
	{
		return;
	}

	Directories.Add(Directory);
	FFileHelper::SaveStringArrayToFile(Directories, *GetDirectoriesFileName());

	if (ScanTraceFiles())
	{
		TraceFileList->RequestListRefresh();
	}
}

bool SQueryTraceWindow::ScanTraceFiles()
{
	TArray<FQueryTraceFile> Found;
	for (const FString& Directory : Directories)
	{
		IFileManager::Get().IterateDirectoryStat(*Directory, [&Found](const TCHAR* Path, const FFileStatData& Stat)
		{
			if (!Stat.bIsDirectory && FPaths::GetExtension(Path).Equals(TEXT("utrace"), ESearchCase::IgnoreCase))
			{
				Found.Add(FQueryTraceFile{FPaths::ConvertRelativePathToFull(Path), Stat.ModificationTime, Stat.FileSize});
			}
			return true;
		});
	}

	Found.Sort([](const FQueryTraceFile& A, const FQueryTraceFile& B) { return A.ModificationTime > B.ModificationTime; });
	if (Found.Num() > MaxTraceFiles)
	{
		Found.SetNum(MaxTraceFiles);
	}

	bool bSame = Found.Num() == TraceFiles.Num();
	for (int32 Index = 0; bSame && Index < Found.Num(); ++Index)
	{
		const FQueryTraceFile& Old = *TraceFiles[Index];
		const FQueryTraceFile& New = Found[Index];
		bSame = Old.Path == New.Path && Old.ModificationTime == New.ModificationTime && Old.Size == New.Size;
	}
	if (bSame)
	{
		return false;
	}

	TraceFiles.Reset();
	for (FQueryTraceFile& File : Found)
	{
		TraceFiles.Add(MakeShared<FQueryTraceFile>(MoveTemp(File)));
	}
	return true;
}

EActiveTimerReturnType SQueryTraceWindow::OnScanTimer(double CurrentTime, float DeltaTime)
{
	if (ScanTraceFiles())
	{
		TraceFileList->RequestListRefresh();
	}
	return EActiveTimerReturnType::Continue;
}

TSharedRef<ITableRow> SQueryTraceWindow::MakeTraceFileRow(TSharedPtr<FQueryTraceFile> File, const TSharedRef<STableViewBase>& OwnerTable)
{
	// File times are UTC
	const FDateTime LocalTime = File->ModificationTime + (FDateTime::Now() - FDateTime::UtcNow());

	return SNew(STableRow<TSharedPtr<FQueryTraceFile>>, OwnerTable)
		.Padding(FMargin(6.0f, 3.0f))
		.ToolTipText(FText::FromString(File->Path))
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(STextBlock)
				.Text(FText::FromString(FPaths::GetBaseFilename(File->Path)))
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(STextBlock)
				.Text(FText::FromString(FString::Printf(TEXT("%s    %s"), *LocalTime.ToString(TEXT("%Y-%m-%d %H:%M:%S")), *FormatFileSize(File->Size))))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
		];
}

void SQueryTraceWindow::OnTraceFileDoubleClicked(TSharedPtr<FQueryTraceFile> File)
{
	OpenTrace(File->Path);
}
