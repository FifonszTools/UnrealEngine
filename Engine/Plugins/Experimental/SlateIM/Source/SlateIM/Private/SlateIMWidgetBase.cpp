// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#include "SlateIMWidgetBase.h"

#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/SDockingTabStack.h"
#include "Framework/Docking/TabManager.h"
#include "GenericPlatform/GenericPlatformInputPump.h"
#include "SlateIM.h"
#include "Misc/SlateIMLogging.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWindow.h"

namespace UE::SlateIM::Private
{
	/*
	  * Blocks gameplay input from the input pump while a SlateIM tool window is the active window in a game build.
	  * Slate already sends input to the focused tool window, but consumers such as PhysicsAsyncInput read the pump directly.
	  * All tools share one block. The developer console uses the same pump block.
	*/
	class FGameInputBlock
	{
	public:
		static FGameInputBlock& Get()
		{
			static FGameInputBlock Instance;
			return Instance;
		}

		// Call each frame. ToolName is unique for each live tool, because tab spawners use the same name.
		void Update(FName ToolName, const TSharedPtr<SWindow>& ToolWindow)
		{
#if ALLOW_CONSOLE // The pump has the gameplay block only in console builds.
			// Not in the editor: a docked tab shares the main window with the PIE viewport.
			const bool bToolWindowActive = !GIsEditor && ToolWindow.IsValid() && ToolWindow == FSlateApplication::Get().GetActiveTopLevelRegularWindow();

			if (bToolWindowActive)
			{
				Tools.Add(ToolName);
			}
			else
			{
				Tools.Remove(ToolName);
			}
			Apply();
#endif
		}

		void Release(FName ToolName)
		{
#if ALLOW_CONSOLE
			if (Tools.Remove(ToolName) > 0)
			{
				Apply();
			}
#endif
		}

#if ALLOW_CONSOLE
	private:
		void Apply()
		{
			// The first block also flushes the keys that the blocked consumers hold.
			if (!Tools.IsEmpty() && !bHoldsPumpBlock)
			{
				FGenericPlatformInputPump::Get().AddGameplayInputBlock();
				bHoldsPumpBlock = true;
			}
			else if (Tools.IsEmpty() && bHoldsPumpBlock)
			{
				FGenericPlatformInputPump::Get().RemoveGameplayInputBlock();
				bHoldsPumpBlock = false;
			}
		}

		TSet<FName> Tools;
		bool bHoldsPumpBlock = false;
#endif
	};
}

FSlateIMWidgetBase::FSlateIMWidgetBase(const FStringView& Name)
	: WidgetName(Name)
{
}

FSlateIMWidgetBase::~FSlateIMWidgetBase()
{
	if (FSlateApplication::IsInitialized())
	{
		DisableWidget();
	}
}

void FSlateIMWidgetBase::EnableWidget()
{
	if (!TickHandle.IsValid())
	{
		TickHandle = FSlateApplication::Get().OnPreTick().AddRaw(this, &FSlateIMWidgetBase::DrawWidget);
	}
}

void FSlateIMWidgetBase::DisableWidget()
{
	if (TickHandle.IsValid())
	{
		FSlateApplication::Get().OnPreTick().Remove(TickHandle);
		TickHandle.Reset();
	}

	// A tool that stops drawing cannot release the block in its draw.
	UE::SlateIM::Private::FGameInputBlock::Get().Release(GetWidgetName());
}

FSlateIMWidgetWithCommandBase::FSlateIMWidgetWithCommandBase(const TCHAR* Command, const TCHAR* CommandHelp)
	: FSlateIMWidgetBase(Command)
	, WidgetCommand(Command, CommandHelp, FConsoleCommandDelegate::CreateRaw(this, &FSlateIMWidgetWithCommandBase::ToggleWidget))
{}

FSlateIMWidgetWithCommandBase::FSlateIMWidgetWithCommandBase(const FStringView& WidgetName, const TCHAR* Command, const TCHAR* CommandHelp)
	: FSlateIMWidgetBase(WidgetName)
	, WidgetCommand(Command, CommandHelp, FConsoleCommandDelegate::CreateRaw(this, &FSlateIMWidgetWithCommandBase::ToggleWidget))
{}

void FSlateIMWindowBase::DrawWidget(float DeltaTime)
{
	if (!SlateIM::CanUpdateSlateIM())
	{
		return;
	}
	
	const bool bIsDrawingWindow = SlateIM::BeginWindowRoot(
		GetWidgetName(),
		{
			.WindowTitle  = WindowTitle,
			.WindowSize   = WindowSize,
			.bAlwaysOnTop = bAlwaysOnTop
		}
	);

	if (bIsDrawingWindow)
	{
		DrawWindow(DeltaTime);
	}
	SlateIM::EndRoot();

	if (!bIsDrawingWindow)
	{
		DisableWidget();
	}
}

FSlateIMNomadTabBase::FSlateIMNomadTabBase(FStringView TabTitle, const TCHAR* Command, const TCHAR* CommandHelp, FSlateIcon TabIcon)
	: FSlateIMWidgetWithCommandBase(TabTitle, Command, CommandHelp)
{
	FGlobalTabmanager::Get()->RegisterNomadTabSpawner(GetWidgetName(), FOnSpawnTab::CreateLambda([this, TabTitleText = FText::FromStringView(TabTitle)](const FSpawnTabArgs&)
	{
		EnableWidget();

		return SNew(SDockTab)
			.Clipping(EWidgetClipping::ClipToBounds)
			.TabRole(ETabRole::NomadTab)
			.Label(TabTitleText)
			.OnTabClosed_Lambda([this](TSharedRef<SDockTab>)
				{
					FSlateIMWidgetWithCommandBase::DisableWidget();
					// Reset before the hook so that a DisableWidget() call from the hook does not close this tab again.
					RootTab.Reset();
					TabContent.Reset();
					OnTabClosed();
				});
	}))
		.SetIcon(TabIcon);
}

FSlateIMNomadTabBase::~FSlateIMNomadTabBase()
{
	if (TSharedPtr<SDockTab> RootTabPin = RootTab.Pin())
	{
		RootTabPin->SetOnTabActivated(SDockTab::FOnTabActivatedCallback());
		RootTabPin->SetOnTabClosed(SDockTab::FOnTabClosedCallback());
		RootTabPin->RequestCloseTab();
		RootTab.Reset();
		TabContent.Reset();
	}
	
	FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(GetWidgetName());
}

void FSlateIMNomadTabBase::DisableWidget()
{
	if (TSharedPtr<SDockTab> RootTabPin = RootTab.Pin())
	{
		RootTabPin->RequestCloseTab();
		RootTab.Reset();
	}
	
	FSlateIMWidgetWithCommandBase::DisableWidget();
}

void FSlateIMNomadTabBase::DrawWidget(float DeltaTime)
{
	if (!SlateIM::CanUpdateSlateIM())
	{
		return;
	}

	TSharedPtr<SDockTab> RootTabPin = RootTab.Pin();
	if (!RootTabPin.IsValid())
	{
		// This is the first time we call DrawWidget() since being enabled - invoke the tab
		RootTab = RootTabPin = FGlobalTabmanager::Get()->TryInvokeTab(GetWidgetName());
		if (!RootTabPin.IsValid())
		{
			UE_LOGF(LogSlateIM, Error, "Cannot invoke tab '%ls'; disabling widget", *GetWidgetName().ToString());
			DisableWidget();
			return;
		}
	}

	UE::SlateIM::Private::FGameInputBlock::Get().Update(GetWidgetName(), RootTabPin->GetParentWindow());

	TSharedPtr<SWidget> NewExposedWidget;
	if (SlateIM::BeginExposedRoot(GetWidgetName(), NewExposedWidget))
	{
		DrawContent(DeltaTime);
	}
	SlateIM::EndRoot();

	if (NewExposedWidget.IsValid())
	{
		if (NewExposedWidget != TabContent)
		{
			RootTabPin->SetContent(NewExposedWidget.ToSharedRef());
			TabContent = NewExposedWidget;
		}
	}
	else
	{
		RootTabPin->RequestCloseTab();
		TabContent.Reset();
		DisableWidget();
	}
}

TSharedRef<SWidget> FSlateIMExposedBase::GetExposedWidget() const
{
	return ExposedWidget.IsValid() ? ExposedWidget.ToSharedRef() : SNullWidget::NullWidget;
}

void FSlateIMExposedBase::DrawWidget(float DeltaTime)
{
	TSharedPtr<SWidget> NewExposedWidget;
	if (SlateIM::BeginExposedRoot(GetWidgetName(), NewExposedWidget))
	{
		DrawContent(DeltaTime);
	}
	SlateIM::EndRoot();

	if (NewExposedWidget != ExposedWidget)
	{
		ExposedWidget = NewExposedWidget;
		OnExposedWidgetChanged.Broadcast(GetExposedWidget());
	}
}
