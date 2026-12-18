// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WidgetPreviewEditorSubsystem.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Blueprint/ScriptExceptionCapture.h"
#include "Blueprint/UserWidget.h"
#include "Components/TextBlock.h"
#include "Editor.h"
#include "IAssetTools.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/NamePermissionList.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Tests/TestAssetSandbox.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "WidgetBlueprint.h"
#include "WidgetBlueprintEditorSubsystem.h"
#include "WidgetPreview.h"
#include "WidgetPreviewCommands.h"
#include "WidgetPreviewToolkit.h"

namespace UE::UMGWidgetPreview::Tests
{
	constexpr EAutomationTestFlags Flags =
		EAutomationTestFlags::EditorContext |
		EAutomationTestFlags::ProductFilter |
		EAutomationTestFlags::CriticalPriority;

	const FName PermissionOwner = TEXT("WidgetPreviewEditorSubsystemTest");

	/** Denies a folder in a permission list while in scope, as UEFN projects do. */
	struct FScopedDeniedFolder
	{
		FScopedDeniedFolder(const TSharedRef<FPathPermissionList>& InPermissionList, const FString& Folder)
			: PermissionList(InPermissionList)
		{
			PermissionList->AddDenyListItem(PermissionOwner, FStringView(Folder));
		}

		~FScopedDeniedFolder()
		{
			PermissionList->UnregisterOwner(PermissionOwner);
		}

		TSharedRef<FPathPermissionList> PermissionList;
	};
}

BEGIN_DEFINE_SPEC(FWidgetPreviewEditorSubsystemSpec, "Editor.UMG.WidgetPreview.EditorSubsystem", UE::UMGWidgetPreview::Tests::Flags)

	TUniquePtr<FTestAssetSandbox> Sandbox;
	TUniquePtr<FScopedScriptExceptionCapture> ExceptionCapture;
	UWidgetPreviewEditorSubsystem* Subsystem = nullptr;
	UAssetEditorSubsystem* AssetEditorSubsystem = nullptr;
	// Previews are standalone, so AfterEach closes their editors and releases them.
	TArray<TWeakObjectPtr<UWidgetPreview>> Previews;

	UWidgetBlueprint* CreateBlueprint(const TCHAR* Prefix, bool bCanCallInitializedWithoutPlayerContext)
	{
		UWidgetBlueprintEditorSubsystem* BlueprintSubsystem = GEditor->GetEditorSubsystem<UWidgetBlueprintEditorSubsystem>();
		UWidgetBlueprint* WidgetBlueprint =
			BlueprintSubsystem->CreateWidgetBlueprint(Sandbox->Folder(), FTestAssetSandbox::UniqueName(Prefix), UUserWidget::StaticClass());
		if (WidgetBlueprint)
		{
			BlueprintSubsystem->CreateAndAddWidget(WidgetBlueprint, UTextBlock::StaticClass(), TEXT("Label"));
			WidgetBlueprint->bCanCallInitializedWithoutPlayerContext = bCanCallInitializedWithoutPlayerContext;
			FKismetEditorUtilities::CompileBlueprint(WidgetBlueprint);
		}
		return WidgetBlueprint;
	}

	UWidgetPreview* CreatePreview(UWidgetBlueprint* WidgetBlueprint)
	{
		UWidgetPreview* Preview = nullptr;
		FScopedScriptExceptionCapture::CallWithinScriptContext([this, WidgetBlueprint, &Preview]()
		{
			Preview = Subsystem->CreateWidgetPreview(WidgetBlueprint);
		});
		if (Preview)
		{
			Previews.AddUnique(Preview);
		}
		return Preview;
	}

	// Creates a preview and opens it in the Widget Preview editor, as the Content Browser's Preview entry does.
	UWidgetPreview* CreateOpenPreview(UWidgetBlueprint* WidgetBlueprint)
	{
		UWidgetPreview* Preview = CreatePreview(WidgetBlueprint);
		if (Preview)
		{
			AssetEditorSubsystem->OpenEditorForAsset(Preview);
		}
		return Preview;
	}

	UUserWidget* ResetPreview(UWidgetPreview* Preview)
	{
		UUserWidget* WidgetInstance = nullptr;
		FScopedScriptExceptionCapture::CallWithinScriptContext([this, Preview, &WidgetInstance]()
		{
			WidgetInstance = Subsystem->ResetWidgetPreview(Preview);
		});
		return WidgetInstance;
	}

	UE::UMGWidgetPreview::Private::FWidgetPreviewToolkit* FindToolkit(UWidgetPreview* Preview)
	{
		// The Widget Preview editor is the only primary editor a WidgetPreview opens in.
		constexpr bool bFocusIfOpen = false;
		return static_cast<UE::UMGWidgetPreview::Private::FWidgetPreviewToolkit*>(AssetEditorSubsystem->FindEditorForAsset(Preview, bFocusIfOpen));
	}

	void TestNoException()
	{
		TestEqual(TEXT("No exception was raised"), ExceptionCapture->GetCapturedMessage(), FString());
	}

	void TestExceptionContains(const FString& Expected)
	{
		const FString Exception = ExceptionCapture->GetCapturedMessage();
		TestTrue(FString::Printf(TEXT("Exception '%s' contains '%s'"), *Exception, *Expected), Exception.Contains(Expected));
	}

END_DEFINE_SPEC(FWidgetPreviewEditorSubsystemSpec)

void FWidgetPreviewEditorSubsystemSpec::Define()
{
	BeforeEach([this]()
	{
		Sandbox = MakeUnique<FTestAssetSandbox>(TEXT("WidgetPreviewEditorSubsystemTest"));
		ExceptionCapture = MakeUnique<FScopedScriptExceptionCapture>();
		Subsystem = GEditor->GetEditorSubsystem<UWidgetPreviewEditorSubsystem>();
		AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	});

	AfterEach([this]()
	{
		for (const TWeakObjectPtr<UWidgetPreview>& WeakPreview : Previews)
		{
			if (UWidgetPreview* Preview = WeakPreview.Get())
			{
				AssetEditorSubsystem->CloseAllEditorsForAsset(Preview);
				// Releases the blueprint class so the sandbox can delete the blueprint.
				Preview->SetWidgetType(FPreviewableWidgetVariant());
				Preview->ClearFlags(RF_Standalone);
			}
		}
		Previews.Reset();
		ExceptionCapture.Reset();
		Sandbox.Reset();
	});

	Describe(TEXT("CreateWidgetPreview"), [this]()
	{
		It(TEXT("creates an unsaved preview of the blueprint without opening it"), [this]()
		{
			UWidgetBlueprint* WidgetBlueprint = CreateBlueprint(TEXT("WBP_Closed"), true);
			UWidgetPreview* Preview = CreatePreview(WidgetBlueprint);
			TestNoException();
			if (!TestNotNull(TEXT("Preview"), Preview))
			{
				return;
			}
			TestTrue(TEXT("The preview is in the transient package"), Preview->GetOuter() == GetTransientPackage());
			TestEqual(TEXT("Name"), Preview->GetName(), WidgetBlueprint->GetName() + TEXT("_Preview"));
			TestTrue(TEXT("Public and standalone, as the Content Browser makes it"), Preview->HasAllFlags(RF_Public | RF_Standalone));
			TestTrue(TEXT("The widget type is the generated class"),
				Preview->GetWidgetType().ObjectPath == FSoftObjectPath(WidgetBlueprint->GeneratedClass.Get()));
			TestTrue(TEXT("The preview shows the generated class"), Preview->GetWidgetCDO() == WidgetBlueprint->GeneratedClass->GetDefaultObject());
			TestNull(TEXT("Widget Preview editor"), FindToolkit(Preview));
		});

		It(TEXT("creates a preview the Widget Preview editor opens and builds, as after the Content Browser's Preview entry"), [this]()
		{
			UWidgetBlueprint* WidgetBlueprint = CreateBlueprint(TEXT("WBP_Open"), true);
			UWidgetPreview* Preview = CreateOpenPreview(WidgetBlueprint);
			TestNoException();
			if (!TestNotNull(TEXT("Preview"), Preview))
			{
				return;
			}
			TestNotNull(TEXT("Widget Preview editor"), FindToolkit(Preview));
			const UUserWidget* WidgetInstance = Preview->GetWidgetInstance();
			TestTrue(TEXT("The editor builds the widget"), WidgetInstance && WidgetInstance->IsA(WidgetBlueprint->GeneratedClass));
		});

		It(TEXT("reuses the <Blueprint>_Preview object for a second preview of the same blueprint"), [this]()
		{
			UWidgetBlueprint* WidgetBlueprint = CreateBlueprint(TEXT("WBP_Twice"), true);
			UWidgetPreview* First = CreatePreview(WidgetBlueprint);
			UWidgetPreview* Second = CreatePreview(WidgetBlueprint);
			TestNoException();
			TestNotNull(TEXT("First preview"), First);
			TestTrue(TEXT("The second preview is the first one"), Second == First);
		});

		It(TEXT("raises for a null blueprint"), [this]()
		{
			TestNull(TEXT("Preview"), CreatePreview(nullptr));
			TestExceptionContains(TEXT("CreateWidgetPreview: WidgetBlueprint is required."));
		});

		It(TEXT("raises for a blueprint without a generated class and creates nothing"), [this]()
		{
			UWidgetBlueprint* WidgetBlueprint = CreateBlueprint(TEXT("WBP_NoClass"), true);
			if (!TestNotNull(TEXT("Blueprint"), WidgetBlueprint))
			{
				return;
			}
			UClass* GeneratedClass = WidgetBlueprint->GeneratedClass;
			WidgetBlueprint->GeneratedClass = nullptr;
			UWidgetPreview* Preview = CreatePreview(WidgetBlueprint);
			WidgetBlueprint->GeneratedClass = GeneratedClass;
			TestNull(TEXT("Preview"), Preview);
			TestExceptionContains(TEXT("has no generated class"));
			TestNull(TEXT("Preview object"), FindObject<UWidgetPreview>(GetTransientPackage(), *(WidgetBlueprint->GetName() + TEXT("_Preview"))));
		});

		It(TEXT("raises for a read-only blueprint, for which the Content Browser disables Preview"), [this]()
		{
			UWidgetBlueprint* WidgetBlueprint = CreateBlueprint(TEXT("WBP_ReadOnly"), true);
			const UE::UMGWidgetPreview::Tests::FScopedDeniedFolder ReadOnlyFolder(
				IAssetTools::Get().GetWritableFolderPermissionList(), Sandbox->Folder());
			TestNull(TEXT("Preview"), CreatePreview(WidgetBlueprint));
			TestExceptionContains(TEXT("is read-only"));
		});

		It(TEXT("raises for a hidden blueprint as for one that does not exist"), [this]()
		{
			UWidgetBlueprint* WidgetBlueprint = CreateBlueprint(TEXT("WBP_Hidden"), true);
			const UE::UMGWidgetPreview::Tests::FScopedDeniedFolder HiddenFolder(IAssetTools::Get().GetFolderPermissionList(), Sandbox->Folder());
			TestNull(TEXT("Preview"), CreatePreview(WidgetBlueprint));
			TestExceptionContains(TEXT("No widget blueprint"));
		});
	});

	Describe(TEXT("ResetWidgetPreview"), [this]()
	{
		It(TEXT("rebuilds the widget in the open Widget Preview editor"), [this]()
		{
			UWidgetBlueprint* WidgetBlueprint = CreateBlueprint(TEXT("WBP_Reset"), true);
			UWidgetPreview* Preview = CreateOpenPreview(WidgetBlueprint);
			if (!TestNotNull(TEXT("Preview"), Preview))
			{
				return;
			}
			// The reset collects the old instance at once.
			const TWeakObjectPtr<UUserWidget> OldInstance = Preview->GetWidgetInstance();
			TestTrue(TEXT("The editor built a widget"), OldInstance.IsValid());

			UUserWidget* NewInstance = ResetPreview(Preview);
			TestNoException();
			TestFalse(TEXT("The old widget is destroyed"), OldInstance.IsValid());
			TestTrue(TEXT("The new widget is the blueprint's class"),
				NewInstance && NewInstance->GetClass() == WidgetBlueprint->GeneratedClass.Get());
			TestTrue(TEXT("The preview shows the new widget"), Preview->GetWidgetInstance() == NewInstance);
		});

		It(TEXT("runs for the Widget Preview editor's Reset command"), [this]()
		{
			UWidgetPreview* Preview = CreateOpenPreview(CreateBlueprint(TEXT("WBP_Command"), false));
			UE::UMGWidgetPreview::Private::FWidgetPreviewToolkit* Toolkit = Preview ? FindToolkit(Preview) : nullptr;
			if (!TestNotNull(TEXT("Widget Preview editor"), Toolkit))
			{
				return;
			}
			// Only ResetWidgetPreview raises for a widget the editor cannot build.
			FScopedScriptExceptionCapture::CallWithinScriptContext([Toolkit]()
			{
				Toolkit->GetToolkitCommands()->ExecuteAction(UE::UMGWidgetPreview::Private::FWidgetPreviewCommands::Get().ResetPreview.ToSharedRef());
			});
			TestExceptionContains(TEXT("ResetWidgetPreview: The Widget Preview editor cannot build these widgets"));
		});

		It(TEXT("raises for a null preview"), [this]()
		{
			TestNull(TEXT("Widget instance"), ResetPreview(nullptr));
			TestExceptionContains(TEXT("ResetWidgetPreview: WidgetPreview is required."));
		});

		It(TEXT("raises for a preview that is not open in the Widget Preview editor"), [this]()
		{
			UWidgetPreview* Preview = CreatePreview(CreateBlueprint(TEXT("WBP_NotOpen"), true));
			TestNull(TEXT("Widget instance"), ResetPreview(Preview));
			TestExceptionContains(TEXT("in the Widget Preview editor first"));
		});

		It(TEXT("raises for a preview with no widget"), [this]()
		{
			UWidgetPreview* Preview = NewObject<UWidgetPreview>(GetTransientPackage());
			Previews.Add(Preview);
			AssetEditorSubsystem->OpenEditorForAsset(Preview);
			TestNull(TEXT("Widget instance"), ResetPreview(Preview));
			TestExceptionContains(TEXT("has no widget to show"));
		});

		It(TEXT("raises for a widget without Can Call Initialized Without Player Context, naming its blueprint"), [this]()
		{
			UWidgetBlueprint* WidgetBlueprint = CreateBlueprint(TEXT("WBP_NoContext"), false);
			if (!TestNotNull(TEXT("Blueprint"), WidgetBlueprint))
			{
				return;
			}
			UWidgetPreview* Preview = CreateOpenPreview(WidgetBlueprint);
			TestNull(TEXT("Widget instance"), ResetPreview(Preview));
			TestExceptionContains(TEXT("\"Can Call Initialized Without Player Context\" is off"));
			TestExceptionContains(WidgetBlueprint->GetName());
		});

		It(TEXT("raises for a saved preview in a hidden folder as for one that does not exist"), [this]()
		{
			const FString PreviewName = FTestAssetSandbox::UniqueName(TEXT("WP_Hidden"));
			UPackage* Package = CreatePackage(*(Sandbox->Folder() / PreviewName));
			UWidgetPreview* Preview = NewObject<UWidgetPreview>(Package, *PreviewName, RF_Public | RF_Standalone);
			Previews.Add(Preview);
			const UE::UMGWidgetPreview::Tests::FScopedDeniedFolder HiddenFolder(IAssetTools::Get().GetFolderPermissionList(), Sandbox->Folder());
			TestNull(TEXT("Widget instance"), ResetPreview(Preview));
			TestExceptionContains(TEXT("No widget preview"));
		});
	});

	Describe(TEXT("Tool surface"), [this]()
	{
		It(TEXT("dispatches to the editor subsystem"), [this]()
		{
			const UWidgetPreviewEditorSubsystem* DefaultSubsystem = GetDefault<UWidgetPreviewEditorSubsystem>();
			TestTrue(TEXT("Uses instance dispatch"), DefaultSubsystem->UsesInstanceDispatch());
			TestTrue(TEXT("Dispatches to the editor subsystem"), DefaultSubsystem->ResolveToolDispatchTarget() == Subsystem);
		});

		It(TEXT("tags every function for Python and MCP and none for Blueprints"), [this]()
		{
			int32 NumFunctions = 0;
			for (TFieldIterator<UFunction> FunctionIt(UWidgetPreviewEditorSubsystem::StaticClass(), EFieldIteratorFlags::ExcludeSuper);
				FunctionIt;
				++FunctionIt)
			{
				const UFunction* Function = *FunctionIt;
				const FString FunctionName = Function->GetName();
				++NumFunctions;
				TestTrue(FString::Printf(TEXT("%s is PythonCallable"), *FunctionName), Function->HasMetaData(TEXT("PythonCallable")));
				TestTrue(FString::Printf(TEXT("%s is AICallable"), *FunctionName), Function->HasMetaData(TEXT("AICallable")));
				TestEqual(FString::Printf(TEXT("%s access mode"), *FunctionName),
					Function->GetMetaData(TEXT("AIAccessMode")), FString(TEXT("Write")));
				TestFalse(FString::Printf(TEXT("%s is not BlueprintCallable"), *FunctionName), Function->HasAnyFunctionFlags(FUNC_BlueprintCallable));
			}
			TestEqual(TEXT("Functions"), NumFunctions, 2);
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
