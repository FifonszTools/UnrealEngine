// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Misc/DateTime.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"

class FQueryTraceModel;
class ITableRow;
class SBorder;
class SHorizontalBox;
class STableViewBase;
class STextBlock;

// A trace file on disk
struct FQueryTraceFile
{
	FString Path;
	FDateTime ModificationTime;
	int64 Size = 0;
};

// The content of the application window: on the left the trace files of the directories it knows, the newest
// first, and on the right a tab for each trace that is open.
//
// The directories are the one VerseTestIncremental writes its traces to, and that of every trace that was opened
// from somewhere else, in this run or an earlier one.
class SQueryTraceWindow : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SQueryTraceWindow) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	// Opens the trace in a new tab, or shows the tab it is open in
	void OpenTrace(const FString& Path);

private:
	struct FOpenTrace
	{
		FString Path;
		TSharedPtr<SWidget> Content;
	};

	void SelectTab(int32 Index);
	void CloseTab(int32 Index);
	void RebuildTabStrip();

	void LoadDirectories();
	void AddDirectory(const FString& Directory);

	// Lists the trace files of the directories again. True if the list changed.
	bool ScanTraceFiles();
	EActiveTimerReturnType OnScanTimer(double CurrentTime, float DeltaTime);

	TSharedRef<ITableRow> MakeTraceFileRow(TSharedPtr<FQueryTraceFile> File, const TSharedRef<STableViewBase>& OwnerTable);
	void OnTraceFileDoubleClicked(TSharedPtr<FQueryTraceFile> File);

	TArray<FOpenTrace> OpenTraces;
	int32 ActiveTab = INDEX_NONE;

	TSharedPtr<SHorizontalBox> TabStrip;
	TSharedPtr<SBorder> TabContent;
	TSharedPtr<STextBlock> StatusText;

	// Full paths, saved in the program's Saved directory
	TArray<FString> Directories;

	// The newest first
	TArray<TSharedPtr<FQueryTraceFile>> TraceFiles;
	TSharedPtr<SListView<TSharedPtr<FQueryTraceFile>>> TraceFileList;
};
