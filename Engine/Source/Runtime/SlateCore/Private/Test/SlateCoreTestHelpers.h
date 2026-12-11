// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Animation/CurveSequence.h"
#include "Application/SlateApplicationBase.h"
#include "Async/Async.h"
#include "Brushes/SlateImageBrush.h"
#include "Containers/Ticker.h"
#include "Debugging/SlateDebugging.h"
#include "FastUpdate/SlateInvalidationWidgetList.h"
#include "Fonts/CompositeFont.h"
#include "Fonts/FontCache.h"
#include "Fonts/SlateFontInfo.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Input/DragAndDrop.h"
#include "Input/Events.h"
#include "Input/HittestGrid.h"
#include "InputCoreTypes.h"
#include "Layout/ArrangedChildren.h"
#include "Layout/Children.h"
#include "Layout/WidgetPath.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Rendering/DrawElements.h"
#include "Rendering/ElementBatcher.h"
#include "Rendering/RenderingPolicy.h"
#include "Rendering/ShaderResourceManager.h"
#include "Rendering/SlateRenderer.h"
#include "Rendering/SlateSVGRasterizer.h"
#include "Rendering/SlateVectorGraphicsCache.h"
#include "SlotBase.h"
#include "Styling/CoreStyle.h"
#include "Textures/SlateAtlasProvider.h"
#include "Textures/SlateShaderResource.h"
#include "Textures/SlateTextureData.h"
#include "Textures/TextureAtlas.h"
#include "Types/ISlateMetaData.h"
#include "Types/SlateAttribute.h"
#include "Types/SlateAttributeMetaData.h"
#include "Types/TrackedMetaData.h"
#include "Widgets/Accessibility/SlateWidgetAccessibleTypes.h"
#include "Widgets/Accessibility/SlateWidgetTracker.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWindow.h"

#include <atomic>
#include <new>

/** Helpers shared by the SlateCore automation tests (SlateCoreRenderingTest.cpp, SlateCoreWidgetTest.cpp, ...). */
namespace UE::Slate::Test::CoreHelpers
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter;

	/** Leaf widget with a fixed desired size that records the metadata passed to OnRemovedMetadata. */
	class STestLeafWidget : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(STestLeafWidget)
			: _DesiredSize(FVector2D(100.f, 50.f))
			{}
			SLATE_ARGUMENT(FVector2D, DesiredSize)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			DesiredSize = InArgs._DesiredSize;
		}

		virtual FVector2D ComputeDesiredSize(float) const override
		{
			return DesiredSize;
		}

		virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
		{
			return LayerId;
		}

		TArray<TSharedRef<ISlateMetaData>> RemovedMetaData;

		/** SWidget::TSlateManagedAttribute is protected; expose it to the tests. */
		using FTestManagedAttribute = TSlateManagedAttribute<int32, EInvalidateWidgetReason::Paint>;

	protected:
		virtual void OnRemovedMetadata(const TSharedRef<ISlateMetaData>& InRemovedMetaData) override
		{
			RemovedMetaData.Add(InRemovedMetaData);
		}

	private:
		FVector2D DesiredSize;
	};

	/** Leaf widget with a member TSlateAttribute, to exercise TSlateAttributeRef (SWidget::TSlateAttribute and TSlateAttributeRef are protected). */
	class STestMemberAttributeWidget : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(STestMemberAttributeWidget) {}
		SLATE_END_ARGS()

		using FTestAttributeRef = TSlateAttributeRef<int32, EInvalidateWidgetReason::Paint>;

		STestMemberAttributeWidget()
			: Value(*this, 0)
		{
		}

		void Construct(const FArguments& InArgs)
		{
		}

		virtual FVector2D ComputeDesiredSize(float) const override
		{
			return FVector2D(10.f, 10.f);
		}

		virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
		{
			return LayerId;
		}

		void BindValue(TFunction<int32()> Getter)
		{
			Value.Bind(*this, TAttribute<int32>::FGetter::CreateLambda(MoveTemp(Getter)));
		}

		FTestAttributeRef GetValueRef() const
		{
			return FTestAttributeRef(SharedThis(this), Value);
		}

	private:
		TSlateAttribute<int32, EInvalidateWidgetReason::Paint> Value;
	};

	/** Writes a small, valid SVG file to a unique location and deletes it on destruction. */
	struct FScopedTestSVGFile
	{
		FString Filename;

		FScopedTestSVGFile()
			: FScopedTestSVGFile(TEXT("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\" viewBox=\"0 0 16 16\"><rect x=\"0\" y=\"0\" width=\"16\" height=\"16\" fill=\"#ffffff\"/></svg>"))
		{
		}

		explicit FScopedTestSVGFile(const FString& Content)
		{
			Filename = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Automation") / FString::Printf(TEXT("SlateCoreTest_%s.svg"), *FGuid::NewGuid().ToString()));
			FFileHelper::SaveStringToFile(Content, *Filename);
		}

		~FScopedTestSVGFile()
		{
			IFileManager::Get().Delete(*Filename);
		}

		bool Exists() const
		{
			return IFileManager::Get().FileExists(*Filename);
		}
	};

	/** Vertical box that exposes the protected SWidget::FindChildGeometry. */
	class STestVerticalBox : public SVerticalBox
	{
	public:
		using SWidget::FindChildGeometry;
	};

	class FTestTextureAtlas : public FSlateTextureAtlas
	{
	public:
		using FSlateTextureAtlas::FSlateTextureAtlas;

		virtual void ConditionalUpdateTexture() override {}
		virtual void ReleaseResources() override {}
		virtual FSlateShaderResource* GetAtlasTexture() const override { return nullptr; }
	};

	class FTestTextureAtlasFactory : public ISlateTextureAtlasFactory
	{
	public:
		virtual TUniquePtr<FSlateTextureAtlas> CreateTextureAtlas(int32 AtlasSize, int32 AtlasStride, ESlateTextureAtlasPaddingStyle PaddingStyle, bool bUpdatesAfterInitialization) const override
		{
			++NumCreatedAtlases;
			return MakeUnique<FTestTextureAtlas>(AtlasSize, AtlasSize, AtlasStride, PaddingStyle, bUpdatesAfterInitialization);
		}

		virtual TUniquePtr<FSlateShaderResource> CreateNonAtlasedTexture(const uint32 InWidth, const uint32 InHeight, const TArray<uint8>& InRawData) const override
		{
			return TUniquePtr<FSlateShaderResource>();
		}

		virtual void ReleaseTextureAtlases(const TArray<TUniquePtr<FSlateTextureAtlas>>& InTextureAtlases, const TArray<TUniquePtr<FSlateShaderResource>>& InNonAtlasedTextures, const bool bWaitForRelease) const override
		{
		}

		mutable int32 NumCreatedAtlases = 0;
	};

	class FTestFlushableAtlasCache : public FSlateFlushableAtlasCache
	{
	public:
		using FSlateFlushableAtlasCache::FSlateFlushableAtlasCache;

		virtual void RequestFlushCache(const FString& Reason) override
		{
			++NumFlushRequests;
		}

		int32 NumFlushRequests = 0;
	};


	class STestFixedSizeLeafWidget : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(STestFixedSizeLeafWidget) {}
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs) {}
		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D{ 100, 100 }; }
		virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
		{
			return LayerId;
		}
	};

	/** Slot that calls back when it is destroyed. */
	class FTestProbeSlot : public TSlotBase<FTestProbeSlot>
	{
	public:
		virtual ~FTestProbeSlot() override
		{
			if (OnDestroyed)
			{
				OnDestroyed();
			}
		}
		TFunction<void()> OnDestroyed;
	};

	/** Ignore the log lines of an ensure (ensures report themselves with several error lines, including empty ones). */
	inline void AddExpectedEnsure(FAutomationTestBase& Test)
	{
		Test.AddExpectedError(TEXT("Handled ensure"), EAutomationExpectedErrorFlags::Contains, -1);
		Test.AddExpectedError(TEXT("Ensure condition failed"), EAutomationExpectedErrorFlags::Contains, -1);
		Test.AddExpectedError(TEXT("Stack:"), EAutomationExpectedErrorFlags::Contains, -1);
		Test.AddExpectedError(TEXT("[Callstack]"), EAutomationExpectedErrorFlags::Contains, -1, /*IsRegex*/false);
		Test.AddExpectedError(TEXT("^\\s*$"), EAutomationExpectedErrorFlags::Contains, -1);
	}

	inline bool ExecuteConsoleCommand(FAutomationTestBase& Test, const TCHAR* CommandName, const TArray<FString>& Args)
	{
		IConsoleObject* ConsoleObject = IConsoleManager::Get().FindConsoleObject(CommandName);
		IConsoleCommand* Command = ConsoleObject ? ConsoleObject->AsCommand() : nullptr;
		if (!Command)
		{
			Test.AddError(FString::Printf(TEXT("The console command '%s' does not exist."), CommandName));
			return false;
		}
		return Command->Execute(Args, nullptr, *GLog);
	}

	/** Gives access to the protected cached display metrics of the Slate application (pointer to member named through a derived class). */
	struct FSlateApplicationBaseAccessor : public FSlateApplicationBase
	{
		static FDisplayMetrics& AccessDisplayMetrics(FSlateApplicationBase& Application)
		{
			FDisplayMetrics FSlateApplicationBase::* Member = &FSlateApplicationBaseAccessor::CachedDisplayMetrics;
			return Application.*Member;
		}

		static void CallGetSafeZoneRatio(FSlateApplicationBase& Application, FMargin& OutSafeZoneRatio)
		{
			void (FSlateApplicationBase::* Function)(FMargin&) = &FSlateApplicationBaseAccessor::GetSafeZoneRatio;
			(Application.*Function)(OutSafeZoneRatio);
		}
	};

	/** Minimal rendering policy, enough to batch lines and text with FSlateElementBatcher. */
	class FTestShaderResourceManager : public FSlateShaderResourceManager
	{
	public:
		virtual FSlateShaderResourceProxy* GetShaderResource(const FSlateBrush& Brush, FVector2f LocalSize, float DrawScale) override { return nullptr; }
		virtual ISlateAtlasProvider* GetTextureAtlasProvider() override { return nullptr; }
	};

	class FTestRenderingPolicy : public FSlateRenderingPolicy
	{
	public:
		FTestRenderingPolicy(const TSharedRef<FSlateFontServices>& InFontServices)
			: FSlateRenderingPolicy(InFontServices, 0.f)
			, ResourceManager(MakeShared<FTestShaderResourceManager>())
		{
		}
		virtual TSharedRef<FSlateShaderResourceManager> GetResourceManager() const override { return ResourceManager; }
		virtual bool IsVertexColorInLinearSpace() const override { return false; }

	private:
		TSharedRef<FTestShaderResourceManager> ResourceManager;
	};

	inline TSharedPtr<FSlateRenderingPolicy> MakeRenderingPolicy(FAutomationTestBase& Test)
	{
		FSlateRenderer* Renderer = FSlateApplicationBase::IsInitialized() ? FSlateApplicationBase::Get().GetRenderer() : nullptr;
		if (!Renderer)
		{
			Test.AddWarning(TEXT("No Slate renderer, the element batcher cannot be tested."));
			return nullptr;
		}
		return MakeShared<FTestRenderingPolicy>(Renderer->GetFontServices());
	}

	inline void BatchElements(const TSharedPtr<FSlateRenderingPolicy>& RenderingPolicy, FSlateWindowElementList& ElementList)
	{
		FSlateElementBatcher Batcher(RenderingPolicy.ToSharedRef());
		Batcher.AddElements(ElementList);
		ElementList.ResetElementList();
	}


	/** Sets an int console variable by code for the lifetime of the scope and restores the previous value afterwards. */
	struct FScopedIntConsoleVariable
	{
		FScopedIntConsoleVariable(const TCHAR* InName, int32 InValue)
			: Variable(IConsoleManager::Get().FindConsoleVariable(InName))
		{
			if (Variable)
			{
				PreviousValue = Variable->GetInt();
				Variable->Set(InValue, ECVF_SetByCode);
			}
		}

		~FScopedIntConsoleVariable()
		{
			if (Variable)
			{
				Variable->Set(PreviousValue, ECVF_SetByCode);
			}
		}

		void Set(int32 InValue)
		{
			if (Variable)
			{
				Variable->Set(InValue, ECVF_SetByCode);
			}
		}

		IConsoleVariable* Variable = nullptr;
		int32 PreviousValue = 0;
	};
}
