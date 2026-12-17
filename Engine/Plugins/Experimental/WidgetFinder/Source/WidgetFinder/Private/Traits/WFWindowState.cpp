// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Traits/WFWindowState.h"
#include "Containers/UnrealString.h"
#include "Framework/Application/SlateApplication.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Traits/WFWidgetWatcher.h"
#include "UObject/NameTypes.h"
#include "WFCoreRecord.h"
#include "Widgets/SWidget.h"
#include "Widgets/SWindow.h"

namespace UE::WidgetFinder::Private
{
	namespace WindowState
	{
		/** The desktop window a virtual window is shown in: a widget component parents its window to the game viewport. Null when it has none. */
		static TSharedPtr<SWindow> FindHostWindow(const SWindow& VirtualWindow)
		{
			TSharedPtr<SWidget> Top = VirtualWindow.GetParentWidget();
			while (Top.IsValid() && Top->GetParentWidget().IsValid())
			{
				Top = Top->GetParentWidget();
			}
			return Top.IsValid() && Top->Advanced_IsWindow() ? StaticCastSharedPtr<SWindow>(Top) : nullptr;
		}

		/**
		 * The regular desktop window the user is working in, or null.
		 * Slate's active window is whichever window holds the focused widget, so it can be a menu or a virtual window:
		 * a menu counts for the regular window it was opened from, as GetActiveTopLevelRegularWindow does,
		 * and a virtual window, drawn off screen for a widget shown in the world, for the desktop window showing it.
		 * Slate also keeps that pointer while no window is in front for the user: another application is in front, or the window was minimized.
		 */
		static TSharedPtr<SWindow> GetActiveWindow()
		{
			if (!FSlateApplication::IsInitialized() || !FSlateApplication::Get().IsActive())
			{
				return nullptr;
			}

			TSharedPtr<SWindow> Active = FSlateApplication::Get().GetActiveTopLevelWindow();
			while (Active.IsValid() && (Active->IsVirtualWindow() || !Active->IsRegularWindow()))
			{
				Active = Active->IsVirtualWindow() ? FindHostWindow(*Active) : Active->GetParentWindow();
			}
			return Active.IsValid() && !Active->IsWindowMinimized() ? Active : nullptr;
		}

		static const TCHAR* ToText(EWindowType Type)
		{
			switch (Type)
			{
			case EWindowType::Normal:
				return TEXT("Normal");
			case EWindowType::Menu:
				return TEXT("Menu");
			case EWindowType::ToolTip:
				return TEXT("ToolTip");
			case EWindowType::Notification:
				return TEXT("Notification");
			case EWindowType::CursorDecorator:
				return TEXT("CursorDecorator");
			default:
				return TEXT("Unknown");
			}
		}

		/**
		 * Watches which top-level window is active. Activating a window invalidates neither it nor the one left,
		 * so both would keep the `windowactive` value of their last extraction.
		 * The same goes for the application going to the background or the active window being minimized.
		 */
		class FWatcher final : public IWidgetWatcher
		{
		public:
			//~ Begin IWidgetWatcher
			virtual void BeginExtraction(const SWidget& Widget) override
			{
			}

			virtual void EndExtraction(const SWidget& Widget) override
			{
			}

			virtual void FindChanged(TFunctionRef<void(const SWidget&)> OnChanged) override
			{
				const TSharedPtr<SWindow> Active = GetActiveWindow();
				const TSharedPtr<SWindow> Previous = LastActive.Pin();
				if (Active == Previous)
				{
					return;
				}

				if (Previous.IsValid())
				{
					OnChanged(*Previous);
				}
				if (Active.IsValid())
				{
					OnChanged(*Active);
				}
				LastActive = Active;
			}

			virtual void RefreshUnpainted(const SWidget& Widget, FTraitOutput& InOutMeta) override
			{
				InOutMeta.RemoveAll([](const TPair<FName, FString>& Pair)
				{
					return Pair.Key == Meta::WindowActive || Pair.Key == Meta::WindowRegular || Pair.Key == Meta::WindowType;
				});
				EmitWindowStateMeta(Widget, InOutMeta);
			}

			virtual void Forget(const SWidget& Widget) override
			{
			}

			virtual void Reset() override
			{
				// The next flush then names the active window once, which costs one extraction.
				LastActive.Reset();
			}
			//~ End IWidgetWatcher

		private:
			/** The window the stored rows say is active. */
			TWeakPtr<SWindow> LastActive;
		};
	}

	const TCHAR* GetWindowTypeText(const SWindow& Window)
	{
		// SVirtualWindow::Construct never sets the type, so a virtual window has none to read.
		return Window.IsVirtualWindow() ? TEXT("") : WindowState::ToText(Window.GetType());
	}

	void EmitWindowStateMeta(const SWidget& Widget, FTraitOutput& Out)
	{
		using namespace WindowState;

		if (!Widget.Advanced_IsWindow())
		{
			return;
		}

		// A virtual window renders off screen, for a widget shown in the world: not a window on the desktop.
		const SWindow& Window = static_cast<const SWindow&>(Widget);
		if (Window.IsVirtualWindow())
		{
			return;
		}

		Out.Emplace(Meta::WindowActive, LexToString(GetActiveWindow().Get() == &Window));
		Out.Emplace(Meta::WindowRegular, LexToString(Window.IsRegularWindow()));
		Out.Emplace(Meta::WindowType, ToText(Window.GetType()));
	}

	IWidgetWatcher& GetWindowStateWatcher()
	{
		static WindowState::FWatcher Instance;
		return Instance;
	}
}
