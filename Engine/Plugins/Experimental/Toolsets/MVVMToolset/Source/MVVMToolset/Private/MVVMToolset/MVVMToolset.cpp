// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MVVMToolset/MVVMToolset.h"

#include "AssetRegistry/AssetRegistryHelpers.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "BlueprintEditorLibrary.h"
#include "BlueprintEditorLibrary/BlueprintReferences.h"
#include "Bindings/MVVMBindingHelper.h"
#include "Bindings/MVVMConversionFunctionHelper.h"
#include "Bindings/MVVMFieldPathHelper.h"
#include "Blueprint/BlueprintSupport.h"
#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetBlueprintGeneratedClass.h"
#include "Blueprint/WidgetTree.h"
#include "Components/ListViewBase.h"
#include "Components/PanelSlot.h"
#include "Components/PanelWidget.h"
#include "Components/Widget.h"
#include "Editor/EditorEngine.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Extensions/MVVMViewBlueprintListViewBaseExtension.h"
#include "Extensions/MVVMViewBlueprintPanelWidgetExtension.h"
#include "Extensions/UIComponent.h"
#include "Extensions/WidgetBlueprintGeneratedClassExtension.h"
#include "Factories/BlueprintFactory.h"
#include "Framework/Application/SlateApplication.h"
#include "INotifyFieldValueChanged.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetNameValidators.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/Optional.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Templates/ValueOrError.h"
#include "ScopedTransaction.h"
#include "MVVMBlueprintFunctionReference.h"
#include "MVVMBlueprintPin.h"
#include "MVVMBlueprintViewEvent.h"
#include "MVVMBlueprintViewCondition.h"
#include "MVVMBlueprintViewConversionFunction.h"
#include "MVVMBlueprintViewEvent.h"
#include "MVVMBlueprintViewModelContext.h"
#include "MVVMDeveloperProjectSettings.h"
#include "MVVMEditorSubsystem.h"
#include "MVVMPropertyPath.h"
#include "MVVMSubsystem.h"
#include "MVVMViewModelBase.h"
#include "MVVMWidgetBlueprintExtension_View.h"
#include "Types/MVVMAvailableBinding.h"
#include "Types/MVVMConditionOperation.h"
#include "Types/MVVMFieldVariant.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectGlobals.h"

#include "ToolsetRegistry/ToolsetLibrary.h"
#include "ToolsetRegistry/ToolsetPermissionProvider.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MVVMToolset)

DEFINE_LOG_CATEGORY_STATIC(LogMVVMToolset, Log, All);

extern UNREALED_API UEditorEngine* GEditor;

namespace
{
	// Recompiles Blueprint when an edit left it out of date. A failed compile keeps the edit; the caller reads the errors with
	// CompileMVVMBlueprint.
	void CompileAfterEdit(UBlueprint* Blueprint, const TCHAR* ToolName)
	{
		if (IsValid(Blueprint) && !Blueprint->IsUpToDate())
		{
			FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
			if (Blueprint->Status == BS_Error)
			{
				UE_LOGF(LogMVVMToolset, Warning, "%ls edited blueprint '%ls', but it failed to compile. Use CompileMVVMBlueprint to read the errors.", ToolName, *Blueprint->GetPathName());
			}
		}
	}

	UMVVMBlueprintView* GetWidgetView(UWidgetBlueprint* WidgetBlueprint)
	{
		if (!IsValid(WidgetBlueprint))
		{
			UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to get MVVM view for invalid widget blueprint."));
			return nullptr;
		}

		UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
		if (!IsValid(MVVMEditorSubsystem))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to get MVVM View for widget %s. UMVVMEditorSubsystem not loaded."), *WidgetBlueprint->GetName()));
			return nullptr;

		}

		UMVVMBlueprintView* View = MVVMEditorSubsystem->RequestView(WidgetBlueprint);
		if (!IsValid(View))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to get MVVM view for widget blueprint '%s'. UMVVMWidgetBlueprintExtension_View missing Blueprint View instance"), *WidgetBlueprint->GetName()));
			return nullptr;
		}

		return View;
	}

	// The pin type of a variable holding Type: the enum, struct or object reference type, or an error saying why Type cannot be one.
	TOptional<FEdGraphPinType> PinTypeForTypeObject(UObject* Type, FString& OutError)
	{
		if (const UBlueprint* Blueprint = Cast<UBlueprint>(Type))
		{
			Type = Blueprint->GeneratedClass;
		}
		else if (UClass* Class = Cast<UClass>(Type))
		{
			// FindFirstObject can return the SKEL_ or REINST_ class of a Blueprint, which a variable must not reference.
			if (const UBlueprint* OwningBlueprint = UBlueprint::GetBlueprintFromClass(Class))
			{
				Type = OwningBlueprint->GeneratedClass;
			}
		}

		bool bAllowed = false;
		FEdGraphPinType PinType;
		if (const UEnum* Enum = Cast<UEnum>(Type))
		{
			bAllowed = UEdGraphSchema_K2::IsAllowableBlueprintVariableType(Enum);
			PinType.PinCategory = UEdGraphSchema_K2::PC_Byte;
		}
		else if (const UScriptStruct* Struct = Cast<UScriptStruct>(Type))
		{
			bAllowed = UEdGraphSchema_K2::IsAllowableBlueprintVariableType(Struct);
			PinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		}
		else if (const UClass* Class = Cast<UClass>(Type))
		{
			bAllowed = UEdGraphSchema_K2::IsAllowableBlueprintVariableType(Class);
			// An interface class gives an interface reference, as the editor's type picker makes one.
			PinType.PinCategory = Class->HasAnyClassFlags(CLASS_Interface) ? UEdGraphSchema_K2::PC_Interface : UEdGraphSchema_K2::PC_Object;
		}
		else
		{
			OutError = FString::Printf(TEXT("'%s' is a %s, not an enum, struct or class."), *GetPathNameSafe(Type), Type ? *Type->GetClass()->GetName() : TEXT("null"));
			return {};
		}

		if (!bAllowed)
		{
			OutError = FString::Printf(TEXT("'%s' cannot be the type of a Blueprint variable; it is not marked BlueprintType."), *Type->GetPathName());
			return {};
		}
		PinType.PinSubCategoryObject = Type;
		return PinType;
	}

	// Resolves the type text AddViewModelProperty takes: a basic type name ("int", "float", "string", ...), the name or object path of an
	// enum, struct or class (a class gives an object reference), or a type worded as the Blueprint editor words it ("EMyEnum Enum",
	// "Actor Object Reference", "Array of Integer"). Fills OutError and returns nothing when the text names no type a variable can have.
	TOptional<FEdGraphPinType> ResolveViewModelPropertyType(const FString& TypeText, FString& OutError)
	{
		const FString Trimmed = TypeText.TrimStartAndEnd();
		if (Trimmed.IsEmpty())
		{
			OutError = TEXT("Pass a type such as 'int', 'float', 'string', an enum, struct or class name or object path, or 'Array of Integer'.");
			return {};
		}
		// Building a name longer than NAME_SIZE is a fatal error, and no type has one.
		if (Trimmed.Len() >= NAME_SIZE)
		{
			OutError = FString::Printf(TEXT("A type name can hold at most %d characters."), NAME_SIZE - 1);
			return {};
		}

		// FName comparison ignores case, so "Float" and "float" both name the basic type.
		const FName TypeName(*Trimmed);
		static const FName BasicTypes[] = {
			UEdGraphSchema_K2::PC_Boolean,
			UEdGraphSchema_K2::PC_Byte,
			UEdGraphSchema_K2::PC_Int,
			UEdGraphSchema_K2::PC_Int64,
			UEdGraphSchema_K2::PC_Name,
			UEdGraphSchema_K2::PC_String,
			UEdGraphSchema_K2::PC_Text,
		};
		for (const FName& BasicType : BasicTypes)
		{
			if (TypeName == BasicType)
			{
				FEdGraphPinType PinType;
				PinType.PinCategory = BasicType;
				return PinType;
			}
		}
		// PC_Real is the pin category of floating-point values, and float or double the subcategory.
		if (TypeName == UEdGraphSchema_K2::PC_Float || TypeName == UEdGraphSchema_K2::PC_Double || TypeName == UEdGraphSchema_K2::PC_Real)
		{
			FEdGraphPinType PinType;
			PinType.PinCategory = UEdGraphSchema_K2::PC_Real;
			PinType.PinSubCategory = TypeName == UEdGraphSchema_K2::PC_Float ? UEdGraphSchema_K2::PC_Float : UEdGraphSchema_K2::PC_Double;
			return PinType;
		}

		// An object path of a native or asset type, such as "/Script/Engine.ECollisionChannel" or "/Game/UI/E_Team.E_Team".
		if (Trimmed.StartsWith(TEXT("/")))
		{
			if (UObject* Loaded = StaticLoadObject(UObject::StaticClass(), nullptr, Trimmed, {}, LOAD_NoWarn | LOAD_Quiet))
			{
				return PinTypeForTypeObject(Loaded, OutError);
			}
		}
		// A bare type name, such as "ESlateVisibility", "Vector", "Actor" or a loaded user-defined enum or struct.
		else if (FName::IsValidXName(Trimmed, INVALID_OBJECTNAME_CHARACTERS))
		{
			if (UEnum* Enum = FindFirstObject<UEnum>(*Trimmed, EFindFirstObjectOptions::NativeFirst))
			{
				return PinTypeForTypeObject(Enum, OutError);
			}
			if (UScriptStruct* Struct = FindFirstObject<UScriptStruct>(*Trimmed, EFindFirstObjectOptions::NativeFirst))
			{
				return PinTypeForTypeObject(Struct, OutError);
			}
			if (UClass* Class = FindFirstObject<UClass>(*Trimmed, EFindFirstObjectOptions::NativeFirst))
			{
				return PinTypeForTypeObject(Class, OutError);
			}

			// A user-defined enum or struct that is not loaded yet.
			IAssetRegistry& AssetRegistry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
			for (const TCHAR* AssetClassName : { TEXT("UserDefinedEnum"), TEXT("UserDefinedStruct") })
			{
				TArray<FAssetData> Assets;
				AssetRegistry.GetAssetsByClass(FTopLevelAssetPath(TEXT("/Script/Engine"), AssetClassName), Assets);
				for (const FAssetData& Asset : Assets)
				{
					if (Asset.AssetName == TypeName)
					{
						if (UObject* Loaded = Asset.GetAsset())
						{
							return PinTypeForTypeObject(Loaded, OutError);
						}
					}
				}
			}
		}

		FEdGraphPinType PinType;
		FString WordingError;
		if (UE::BlueprintReferences::PinTypeFromText(Trimmed, PinType, WordingError))
		{
			if (PinType.bIsReference)
			{
				OutError = TEXT("A ViewModel property cannot be a reference; spell the type without ' (by ref)'.");
				return {};
			}
			return PinType;
		}

		OutError = FString::Printf(TEXT("Pass a basic type (bool, byte, int, int64, float, double, name, string, text), the name or object path of a "
			"BlueprintType enum, struct or class (a class gives an object reference), or a type as the Blueprint editor words it, such as "
			"'EMyEnum Enum', 'Actor Object Reference', 'Actor Class Reference' or 'Array of Integer'. Reading it as type words: %s"), *WordingError);
		return {};
	}

	// A ViewModel inherited from a parent Widget Blueprint is only found through the view, which a child without a
	// binding yet doesn't have. Creates the view for that case only, so other failing calls don't modify the Blueprint.
	bool EnsureViewForViewModelContexts(UWidgetBlueprint* WidgetBlueprint, const UObject* FirstContext, const UObject* SecondContext)
	{
		const UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
		if (MVVMEditorSubsystem->GetView(WidgetBlueprint) != nullptr)
		{
			return true;
		}

		const bool bHasViewModelContext = Cast<UClass>(FirstContext) != nullptr || Cast<UClass>(SecondContext) != nullptr;
		return !bHasViewModelContext || IsValid(GetWidgetView(WidgetBlueprint));
	}

	// The existing MVVM view of WidgetBlueprint, or null when it has none. Unlike GetWidgetView, never creates the view
	// extension or the view, so a read leaves a Widget Blueprint without view bindings unchanged and not dirty.
	UMVVMBlueprintView* FindWidgetView(const UWidgetBlueprint* WidgetBlueprint)
	{
		UMVVMWidgetBlueprintExtension_View* Extension = UMVVMWidgetBlueprintExtension_View::GetExtension<UMVVMWidgetBlueprintExtension_View>(WidgetBlueprint);
		return Extension ? Extension->GetBlueprintView() : nullptr;
	}

	// The parent WidgetBlueprints of WidgetBlueprint that have an MVVM view, nearest first. Walks like the view's own
	// WalkParentBlueprintViews but starts from the WidgetBlueprint, so it also works for one without a view, and creates none.
	TArray<const UWidgetBlueprint*> FindParentWidgetBlueprintsWithView(const UWidgetBlueprint* WidgetBlueprint)
	{
		TArray<const UWidgetBlueprint*> Results;
		const UWidgetBlueprint* CurrentBlueprint = WidgetBlueprint;
		while (CurrentBlueprint && CurrentBlueprint->ParentClass)
		{
			const UWidgetBlueprint* ParentBlueprint = Cast<UWidgetBlueprint>(CurrentBlueprint->ParentClass->ClassGeneratedBy);
			if (ParentBlueprint && FindWidgetView(ParentBlueprint))
			{
				Results.Add(ParentBlueprint);
			}
			CurrentBlueprint = ParentBlueprint;
		}
		return Results;
	}

	// A Blueprint ViewModel is backed by several UClass objects: the authoritative GeneratedClass, the SKEL_ skeleton
	// class and transient REINST_/TRASH_ copies left behind by recompiles. Only the GeneratedClass can be registered on
	// a widget and bound against (the widget fails to compile otherwise), so map the others back to it.
	UClass* GetAuthoritativeViewModelClass(UClass* Class)
	{
		if (Class == nullptr)
		{
			return nullptr;
		}

		if (const UBlueprint* Blueprint = UBlueprint::GetBlueprintFromClass(Class))
		{
			return Blueprint->GeneratedClass;
		}

		return Class->HasAnyClassFlags(CLASS_NewerVersionExists) ? nullptr : Class;
	}

	// Edits during PIE are refused unless UMG.Editor.LiveEditInPIE applies them to the running widgets on Compile.
	bool IsRefusedDuringPIE()
	{
		return GEditor->IsPlayingSessionInEditor() && !UUserWidget::IsLiveEditInPIEEnabled();
	}

	// Properties added to a Blueprint ViewModel (e.g. via AddViewModelProperty) only regenerate its skeleton class, the
	// GeneratedClass does not contain them until the Blueprint is compiled. Compile on demand so the ViewModel can be
	// bound against without requiring a manual compile step.
	// Non-class contexts (widgets, null) and native ViewModels are ignored.
	bool EnsureViewModelCompiled(const UObject* ViewModelContext, const TCHAR* Caller)
	{
		UBlueprint* Blueprint = UBlueprint::GetBlueprintFromClass(Cast<UClass>(ViewModelContext));
		if (Blueprint == nullptr || Blueprint->IsUpToDate())
		{
			return true;
		}

		if (IsRefusedDuringPIE())
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("%s: ViewModel '%s' has uncompiled changes and cannot be compiled during PIE unless UMG.Editor.LiveEditInPIE is on."), Caller,
				*Blueprint->GetPathName()));
			return false;
		}

		// A compile would replace the bytecode that the paused script frame still runs.
		if (FSlateApplication::IsInitialized() && FSlateApplication::Get().InKismetDebuggingMode())
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("%s: ViewModel '%s' has uncompiled changes and cannot be compiled while Blueprint execution is paused at a breakpoint."), Caller,
				*Blueprint->GetPathName()));
			return false;
		}

		FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
		if (Blueprint->Status == BS_Error)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: ViewModel '%s' failed to compile. Fix its compile errors before using it."), Caller, *Blueprint->GetPathName()));
			return false;
		}
		return true;
	}

	// Normalizes a binding context that refers to a ViewModel class (see GetAuthoritativeViewModelClass). Non-class contexts
	// (widgets, null for the widget blueprint itself) pass through unchanged. This has no side effects, so callers should
	// normalize all their contexts before compiling any of them via EnsureViewModelCompiled.
	bool NormalizeViewModelContext(UObject*& Context, const TCHAR* Caller)
	{
		UClass* ContextClass = Cast<UClass>(Context);
		if (ContextClass == nullptr)
		{
			return true;
		}

		UClass* ViewModelClass = GetAuthoritativeViewModelClass(ContextClass);
		if (ViewModelClass == nullptr)
		{
			const UBlueprint* Blueprint = UBlueprint::GetBlueprintFromClass(ContextClass);
			if (Blueprint != nullptr && Blueprint->GeneratedClass == nullptr)
			{
				UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: ViewModel '%s' has no generated class. Compile it and fix its compile errors before using it."), Caller, *Blueprint->GetPathName()));
			}
			else
			{
				UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: Class '%s' is a stale class left over from a recompile. Use ListViewModels to get the current class."), Caller, *ContextClass->GetName()));
			}
			return false;
		}

		Context = ViewModelClass;
		return true;
	}

	// Read-only tools must not compile a ViewModel (unlike CreateViewBinding), so they resolve a Blueprint ViewModel context
	// against its skeleton class instead. It already contains properties added since the last compile (e.g. via
	// AddViewModelProperty), and ResolvePropertyPath matches it to the ViewModel registered on the widget.
	UObject* GetNewestViewModelContext(UObject* Context)
	{
		if (const UBlueprint* Blueprint = UBlueprint::GetBlueprintFromClass(Cast<UClass>(Context)))
		{
			if (Blueprint->SkeletonGeneratedClass != nullptr)
			{
				return Blueprint->SkeletonGeneratedClass;
			}
		}
		return Context;
	}

	void BuildPropertyChains_Recursive(const UStruct* Struct, TArray<const FProperty*>& Property, TArray<TArray<const FProperty*>>& OutPropertyChain)
      {
          for (TFieldIterator<FProperty> It(Struct); It; ++It)
          {
              const FProperty* CurrentProperty = *It;
              Property.Add(CurrentProperty);
              OutPropertyChain.Add(Property);

              if (const FStructProperty* StructProp = CastField<FStructProperty>(CurrentProperty))
              {
                  BuildPropertyChains_Recursive(StructProp->Struct, Property, OutPropertyChain);
              }

              Property.Pop();
          }
      }

	// A property path's leaf field, resolved for ListBindingConversionOptions.
	struct FConversionField
	{
		// The type the MVVM compiler checks when binding the field: the property itself, or for a function-backed field
		// a getter's return value (source) or a setter's argument (destination). Null if the field can't be used.
		const FProperty* BindingType = nullptr;
		bool bIsFunction = false;
		// Why BindingType is null. Names the parameter so the caller knows which side to fix.
		FString Error;
	};

	FConversionField ResolveFieldForConversion(UWidgetBlueprint* WidgetBlueprint, const FMVVMBlueprintPropertyPath& Path, bool bIsSource,
		const TCHAR* PathName, const FString& PathText, const FString& ResolveError)
	{
		FConversionField Result;
		if (!ResolveError.IsEmpty() || !Path.IsValid())
		{
			Result.Error = FString::Printf(TEXT("%s '%s' can't be resolved: %s"), PathName, *PathText, ResolveError.IsEmpty() ? TEXT("invalid property path.") : *ResolveError);
			return Result;
		}

		const TArray<UE::MVVM::FMVVMConstFieldVariant> Fields = Path.GetCompleteFields(WidgetBlueprint);
		if (Fields.IsEmpty() || Fields.Last().IsEmpty())
		{
			Result.Error = FString::Printf(TEXT("%s '%s' doesn't resolve to a field that can be compared."), PathName, *PathText);
			return Result;
		}

		const UE::MVVM::FMVVMConstFieldVariant& LeafField = Fields.Last();
		Result.bIsFunction = LeafField.IsFunction();
		const TValueOrError<const FProperty*, FText> TypeResult = bIsSource
			? UE::MVVM::BindingHelper::TryGetPropertyTypeForSourceBinding(LeafField)
			: UE::MVVM::BindingHelper::TryGetPropertyTypeForDestinationBinding(LeafField);
		if (TypeResult.HasError() || TypeResult.GetValue() == nullptr)
		{
			Result.Error = FString::Printf(TEXT("%s '%s' can't be used as a binding %s: %s"), PathName, *PathText, bIsSource ? TEXT("source") : TEXT("destination"),
				TypeResult.HasError() ? *TypeResult.GetError().ToString() : TEXT("it has no value to bind."));
			return Result;
		}
		Result.BindingType = TypeResult.GetValue();
		return Result;
	}

	// GetCPPType() alone drops container inner types (e.g. "TArray" instead of "TArray<int32>").
	FString GetFullCPPTypeName(const FProperty* Property)
	{
		if (!Property)
		{
			return FString();
		}

		FString InnerType;
		FString CppType = Property->GetCPPType(&InnerType);
		if (InnerType.Len())
		{
			CppType.Append(InnerType);
		}
		return CppType;
	}

	// The source types a condition's Value pin links to.
	bool IsSupportedConditionSourceType(const FProperty* Property)
	{
		if (const FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
		{
			return ByteProperty->Enum == nullptr;
		}
		return CastField<FBoolProperty>(Property) != nullptr
			|| CastField<FIntProperty>(Property) != nullptr
			|| CastField<FInt64Property>(Property) != nullptr
			|| CastField<FFloatProperty>(Property) != nullptr
			|| CastField<FDoubleProperty>(Property) != nullptr;
	}

	// How the last field of a path is used. Every field before it is always read.
	enum class EFieldPathUsage : uint8
	{
		Read,
		// Set by a binding: a writable property or a single-argument setter.
		Write,
		// Called by an event binding or a condition (CanCreateSetterGraph with bIsForEvent): a function with any parameters.
		EventCall,
	};

	// The runtime read/write/call checks (MVVMCompiledBindingLibraryCompiler, CanCreateSetterGraph) on one field list.
	TValueOrError<void, FString> CheckRuntimeFieldAccess(TConstArrayView<UE::MVVM::FMVVMConstFieldVariant> Fields, EFieldPathUsage Usage)
	{
		for (int32 Index = 0; Index < Fields.Num(); ++Index)
		{
			const UE::MVVM::FMVVMConstFieldVariant& Field = Fields[Index];
			const EFieldPathUsage FieldUsage = Index == Fields.Num() - 1 ? Usage : EFieldPathUsage::Read;
			switch (FieldUsage)
			{
			case EFieldPathUsage::Read:
				if (!UE::MVVM::BindingHelper::IsValidForSourceBinding(Field))
				{
					return MakeError(FString::Printf(TEXT("Field '%s' is not readable at runtime."), *Field.GetName().ToString()));
				}
				break;
			case EFieldPathUsage::Write:
				if (!UE::MVVM::BindingHelper::IsValidForDestinationBinding(Field))
				{
					return MakeError(FString::Printf(TEXT("Field '%s' is not writable at runtime."), *Field.GetName().ToString()));
				}
				break;
			case EFieldPathUsage::EventCall:
				if (!UE::MVVM::BindingHelper::IsValidForEventBinding(Field))
				{
					return MakeError(FString::Printf(TEXT("Field '%s' can't be called by an event binding."), *Field.GetName().ToString()));
				}
				break;
			}
		}
		return MakeValue();
	}

	// Runs the field checks the MVVM compiler applies to a binding path, so the tools don't list or accept fields that only
	// fail once the widget compiles, e.g. fields hidden by the project's MVVM or property permission lists. Like the compiler,
	// the runtime access checks run on the path with Blueprint getters/setters substituted (e.g. UImage::Brush -> SetBrush).
	// On success, OutRuntimeFields (if given) receives that substituted path, which is what the compiler type-checks.
	TValueOrError<void, FString> ValidateBindingFieldPath(UWidgetBlueprint* WidgetBlueprint, const FMVVMBlueprintPropertyPath& Path, EFieldPathUsage Usage,
		TArray<UE::MVVM::FMVVMConstFieldVariant>* OutRuntimeFields = nullptr)
	{
		TArray<UE::MVVM::FMVVMConstFieldVariant> Fields = Path.GetCompleteFields(WidgetBlueprint);
		const UStruct* RootContainer = WidgetBlueprint->GeneratedClass ? WidgetBlueprint->GeneratedClass : WidgetBlueprint->SkeletonGeneratedClass;

		// A widget or ViewModel added since the last compile has no variable on the generated classes yet. The compiler
		// creates it, so start from the widget's or ViewModel's own class instead.
		if (!Fields.IsEmpty() && Fields[0].IsEmpty())
		{
			const UStruct* SourceClass = nullptr;
			switch (Path.GetSource(WidgetBlueprint))
			{
			case EMVVMBlueprintFieldPathSource::Widget:
				if (const UWidget* Widget = WidgetBlueprint->WidgetTree ? WidgetBlueprint->WidgetTree->FindWidget(Path.GetWidgetName()) : nullptr)
				{
					SourceClass = Widget->GetClass();
				}
				break;
			case EMVVMBlueprintFieldPathSource::ViewModel:
			{
				const UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
				if (const UMVVMBlueprintView* View = MVVMEditorSubsystem ? MVVMEditorSubsystem->GetView(WidgetBlueprint) : nullptr)
				{
					if (const FMVVMBlueprintViewModelContext* ViewModelContext = View->FindViewModelInHierarchy(Path.GetViewModelId()))
					{
						SourceClass = ViewModelContext->GetViewModelClass();
					}
				}
				break;
			}
			default:
				break;
			}

			if (SourceClass == nullptr)
			{
				return MakeError(TEXT("The path is invalid. Unable to determine the widget's source class from the given path."));
			}
			Fields.RemoveAt(0);
			RootContainer = SourceClass;
		}

		if (Fields.IsEmpty())
		{
			return MakeError(TEXT("The path is invalid. No valid field left after resolving the widget source class."));
		}

		// Same order as FMVVMViewBlueprintCompiler::CreateFieldContext: permissions on the path, then on the path with
		// getters/setters substituted, then the runtime access checks.
		const UMVVMDeveloperProjectSettings* Settings = GetDefault<UMVVMDeveloperProjectSettings>();
		if (!Settings->IsPropertyPathAllowed(WidgetBlueprint, RootContainer, Fields))
		{
			return MakeError(TEXT("The path is invalid or uses a field that is not allowed for MVVM bindings in this project."));
		}

		const TValueOrError<TArray<UE::MVVM::FMVVMConstFieldVariant>, FText> RuntimeFieldsResult = UE::MVVM::FieldPathHelper::GenerateFieldPathList(Fields, Usage == EFieldPathUsage::Read);
		if (RuntimeFieldsResult.HasError())
		{
			return MakeError(RuntimeFieldsResult.GetError().ToString());
		}
		if (!Settings->IsPropertyPathAllowed(WidgetBlueprint, RootContainer, RuntimeFieldsResult.GetValue()))
		{
			return MakeError(TEXT("The path's Blueprint getter or setter is not allowed for MVVM bindings in this project."));
		}

		TValueOrError<void, FString> AccessCheck = CheckRuntimeFieldAccess(RuntimeFieldsResult.GetValue(), Usage);
		if (AccessCheck.HasValue() && OutRuntimeFields != nullptr)
		{
			*OutRuntimeFields = RuntimeFieldsResult.GetValue();
		}
		return AccessCheck;
	}

	// The metadata naming the input of a conversion that the editor binds to the destination path, for the destination's current
	// value (e.g. the brush Conv_SetScalarParameter changes). Read like UE::MVVM::FConversionHelper::GetBindToDestinationStringFromConversionFunction.
	const FName NAME_MVVMBindToDestination(TEXT("MVVMBindToDestination"));

	// The input of ConversionFunction that a binding from SourceProperty feeds, chosen the way the Widget Blueprint editor connects
	// it: its pin picker and the conversion graph follow the Blueprint connection rules, which include autocasts such as int to
	// float that the MVVM runtime compatibility check (GetConversionFunctionPins) lacks. Only autocasts between numeric types are
	// taken: every type that autocasts to text would otherwise list each text-taking function. An input that needs a value is preferred
	// over an option with a default, so an int feeds Conv_DoubleToText's Value rather than its MinimumIntegralDigits; within each,
	// an input compatible with the source is preferred over one that needs an autocast. The input named by MVVMBindToDestination
	// is skipped, since the editor binds it to the destination. Unset if no input takes the source.
	TOptional<FMVVMBlueprintPinId> FindSourceArgumentPin(const UMVVMEditorSubsystem& MVVMEditorSubsystem, const UWidgetBlueprint* WidgetBlueprint,
		const UE::MVVM::FConversionFunctionValue& ConversionFunction, const FProperty* SourceProperty)
	{
		if (SourceProperty == nullptr)
		{
			return {};
		}
		if (ConversionFunction.IsNode())
		{
			const UClass* NodeClass = ConversionFunction.GetNode().Get();
			const FName NodeBindToDestinationName = NodeClass ? FName(*NodeClass->GetMetaData(NAME_MVVMBindToDestination)) : FName();
			for (const FMVVMBlueprintPinId& NodePin : MVVMEditorSubsystem.GetConversionFunctionPins(WidgetBlueprint, ConversionFunction, SourceProperty))
			{
				if (NodeBindToDestinationName.IsNone() || NodePin.GetNames().Num() != 1 || NodePin.GetNames()[0] != NodeBindToDestinationName)
				{
					return NodePin;
				}
			}
			return {};
		}

		const UFunction* Function = ConversionFunction.GetFunction();
		if (Function == nullptr)
		{
			return {};
		}
		const TValueOrError<TArray<const FProperty*>, FText> ArgumentsResult = UE::MVVM::BindingHelper::TryGetArgumentsForConversionFunction(Function);
		if (ArgumentsResult.HasError())
		{
			return {};
		}

		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
		FEdGraphPinType SourcePinType;
		const bool bHasSourcePinType = Schema->ConvertPropertyToPinType(SourceProperty, SourcePinType);
		const FName BindToDestinationName(*Function->GetMetaData(NAME_MVVMBindToDestination));
		const UClass* CallingContext = WidgetBlueprint ? WidgetBlueprint->SkeletonGeneratedClass.Get() : nullptr;

		// Same rule as TryAutoConvertBinding: an unconnected enum pin takes the enum's first value (Conv_DoubleToText's
		// RoundingMode), so it only needs a value when it is what takes the source.
		auto IsRequired = [Function, SourceProperty](const FProperty* Argument)
		{
			const FByteProperty* ByteArgument = CastField<FByteProperty>(Argument);
			const bool bIsEnum = Argument->IsA<FEnumProperty>() || (ByteArgument && ByteArgument->Enum);
			FString DefaultValue;
			return (!bIsEnum || Argument->SameType(SourceProperty)) && !UEdGraphSchema_K2::FindFunctionParameterDefaultValue(Function, Argument, DefaultValue);
		};
		auto IsNumeric = [](const FEdGraphPinType& PinType)
		{
			return !PinType.IsContainer() && (PinType.PinCategory == UEdGraphSchema_K2::PC_Int || PinType.PinCategory == UEdGraphSchema_K2::PC_Int64
				|| PinType.PinCategory == UEdGraphSchema_K2::PC_Real || (PinType.PinCategory == UEdGraphSchema_K2::PC_Byte && PinType.PinSubCategoryObject == nullptr));
		};
		auto IsConnectable = [Schema, bHasSourcePinType, &SourcePinType, CallingContext, &IsNumeric](const FProperty* Argument)
		{
			FEdGraphPinType ArgumentPinType;
			return bHasSourcePinType && Schema->ConvertPropertyToPinType(Argument, ArgumentPinType)
				&& (Schema->ArePinTypesCompatible(SourcePinType, ArgumentPinType, CallingContext)
					|| (IsNumeric(SourcePinType) && IsNumeric(ArgumentPinType) && Schema->SearchForAutocastFunction(SourcePinType, ArgumentPinType).IsSet()));
		};

		for (const bool bRequiredOnly : { true, false })
		{
			for (const bool bAllowAutocast : { false, true })
			{
				for (const FProperty* Argument : ArgumentsResult.GetValue())
				{
					if (Argument->GetFName() == BindToDestinationName || (bRequiredOnly && !IsRequired(Argument)))
					{
						continue;
					}
					if (bAllowAutocast ? IsConnectable(Argument) : UE::MVVM::BindingHelper::ArePropertiesCompatible(SourceProperty, Argument))
					{
						return FMVVMBlueprintPinId(TArray<FName>{ Argument->GetFName() });
					}
				}
			}
		}
		return {};
	}

	// True if CreateViewBinding would find a conversion function for these property paths: with ConversionName, a conversion of
	// that name that returns the destination's type and has an input FindSourceArgumentPin finds for the source (the rules of
	// TryApplyNamedConversion); otherwise, the rules of UMVVMEditorSubsystem::TryAutoConvertBinding, a function with exactly one
	// input without a default that takes the source, or a node with exactly one input that takes it. Makes that choice without
	// needing a binding, so CreateViewBinding can reject a binding before it modifies the Widget Blueprint.
	bool CanAutoConvertBinding(const UMVVMEditorSubsystem& MVVMEditorSubsystem, UWidgetBlueprint* WidgetBlueprint,
		const FMVVMBlueprintPropertyPath& SourcePath, const FMVVMBlueprintPropertyPath& DestinationPath, FName ConversionName)
	{
		// TryAutoConvertBinding only converts between property-backed fields.
		const TArray<UE::MVVM::FMVVMConstFieldVariant> SourceFields = SourcePath.GetCompleteFields(WidgetBlueprint);
		const TArray<UE::MVVM::FMVVMConstFieldVariant> DestinationFields = DestinationPath.GetCompleteFields(WidgetBlueprint);
		if (SourceFields.IsEmpty() || !SourceFields.Last().IsProperty() || DestinationFields.IsEmpty() || !DestinationFields.Last().IsProperty())
		{
			return false;
		}
		const FProperty* SourceProperty = SourceFields.Last().GetProperty();
		const FProperty* DestinationProperty = DestinationFields.Last().GetProperty();

		if (!ConversionName.IsNone())
		{
			return MVVMEditorSubsystem.GetConversionFunctions(WidgetBlueprint, nullptr, DestinationProperty).ContainsByPredicate(
				[&MVVMEditorSubsystem, WidgetBlueprint, SourceProperty, ConversionName](const UE::MVVM::FConversionFunctionValue& ConversionFunction)
				{
					return ConversionFunction.GetFName() == ConversionName && FindSourceArgumentPin(MVVMEditorSubsystem, WidgetBlueprint, ConversionFunction, SourceProperty).IsSet();
				});
		}

		for (const UE::MVVM::FConversionFunctionValue& ConversionFunction : MVVMEditorSubsystem.GetConversionFunctions(WidgetBlueprint, SourceProperty, DestinationProperty))
		{
			if (ConversionFunction.IsNode())
			{
				if (MVVMEditorSubsystem.GetConversionFunctionPins(WidgetBlueprint, ConversionFunction, SourceProperty).Num() == 1)
				{
					return true;
				}
				continue;
			}

			const UFunction* Function = ConversionFunction.GetFunction();
			const TValueOrError<TArray<const FProperty*>, FText> ArgumentsResult = UE::MVVM::BindingHelper::TryGetArgumentsForConversionFunction(Function);
			if (ArgumentsResult.HasError())
			{
				continue;
			}

			const FProperty* RequiredArgument = nullptr;
			int32 NumRequiredArguments = 0;
			for (const FProperty* Argument : ArgumentsResult.GetValue())
			{
				// An unconnected enum pin takes the enum's first value (Conv_DoubleToText's RoundingMode), unless it is what takes the source.
				const FByteProperty* ByteArgument = CastField<FByteProperty>(Argument);
				const bool bIsEnum = Argument->IsA<FEnumProperty>() || (ByteArgument && ByteArgument->Enum);
				FString DefaultValue;
				if ((!bIsEnum || Argument->SameType(SourceProperty)) && !UEdGraphSchema_K2::FindFunctionParameterDefaultValue(Function, Argument, DefaultValue))
				{
					RequiredArgument = Argument;
					++NumRequiredArguments;
				}
			}
			if (NumRequiredArguments == 1 && UE::MVVM::BindingHelper::ArePropertiesCompatible(SourceProperty, RequiredArgument))
			{
				return true;
			}
		}
		return false;
	}

	// Without a conversion function the compiler binds the value read from FromPath straight to ToPath, after checking their
	// types with IsBindingValid on the getter/setter-substituted paths. Returns the compiler's error, or an empty string if the
	// types match. Unset if FromPath can't be read or ToPath can't be written, so there is nothing to compare.
	TOptional<FString> FindDirectBindingError(UWidgetBlueprint* WidgetBlueprint, const FMVVMBlueprintPropertyPath& FromPath, const FMVVMBlueprintPropertyPath& ToPath)
	{
		TArray<UE::MVVM::FMVVMConstFieldVariant> FromRuntimeFields;
		TArray<UE::MVVM::FMVVMConstFieldVariant> ToRuntimeFields;
		if (ValidateBindingFieldPath(WidgetBlueprint, FromPath, EFieldPathUsage::Read, &FromRuntimeFields).HasError()
			|| ValidateBindingFieldPath(WidgetBlueprint, ToPath, EFieldPathUsage::Write, &ToRuntimeFields).HasError()
			|| FromRuntimeFields.IsEmpty() || ToRuntimeFields.IsEmpty())
		{
			return {};
		}
		UMVVMSubsystem::FConstDirectionalBindingArgs BindingArgs;
		BindingArgs.SourceBinding = FromRuntimeFields.Last();
		BindingArgs.DestinationBinding = ToRuntimeFields.Last();
		const TValueOrError<bool, FText> BindingCheck = GEngine->GetEngineSubsystem<UMVVMSubsystem>()->IsBindingValid(BindingArgs);
		return BindingCheck.HasError() ? BindingCheck.GetError().ToString() : FString();
	}

	// Resolves the property path to bind an input pin of a conversion function or an event binding to. Raises a script error,
	// starting with ErrorPrefix unless a ViewModel context check raises its own, and returns an invalid path when the path
	// can't be used.
	FMVVMBlueprintPropertyPath ResolveArgumentPath(
		const UMVVMEditorSubsystem& MVVMEditorSubsystem,
		UWidgetBlueprint* WidgetBlueprint,
		UObject* Context,
		const FString& PropertyPath,
		const TCHAR* Caller,
		const FString& ErrorPrefix)
	{
		if (!NormalizeViewModelContext(Context, Caller) || !EnsureViewModelCompiled(Context, Caller))
		{
			return FMVVMBlueprintPropertyPath();
		}

		// The editor builds the path from the widget's variable on the skeleton class; without one it raises an ensure and leaves
		// the pin unbound.
		if (const UWidget* Widget = Cast<UWidget>(Context))
		{
			// The path names the widget only, so a widget of another Widget Blueprint would resolve to a namesake here.
			if (WidgetBlueprint->WidgetTree == nullptr || WidgetBlueprint->WidgetTree->FindWidget(Widget->GetFName()) != Widget)
			{
				UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s Widget '%s' is not in the widget tree of the widget blueprint."), *ErrorPrefix, *Widget->GetPathName()));
				return FMVVMBlueprintPropertyPath();
			}

			const UClass* SkeletonClass = WidgetBlueprint->SkeletonGeneratedClass;
			if (SkeletonClass == nullptr || SkeletonClass->FindPropertyByName(Widget->GetFName()) == nullptr)
			{
				UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s Widget '%s' is not a variable of the widget blueprint. Mark it Is Variable and compile first."), *ErrorPrefix, *Widget->GetName()));
				return FMVVMBlueprintPropertyPath();
			}
		}

		FString Error;
		FMVVMBlueprintPropertyPath Path = MVVMEditorSubsystem.ResolvePropertyPath(WidgetBlueprint, Context, PropertyPath, Error);
		if (!Path.IsValid())
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s %s"), *ErrorPrefix, *Error));
			return FMVVMBlueprintPropertyPath();
		}

		const TValueOrError<void, FString> PathCheck = ValidateBindingFieldPath(WidgetBlueprint, Path, EFieldPathUsage::Read);
		if (PathCheck.HasError())
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s PropertyPath '%s' can't be read by a binding: %s"), *ErrorPrefix, *PropertyPath, *PathCheck.GetError()));
			return FMVVMBlueprintPropertyPath();
		}
		return Path;
	}

	// The pin id of a conversion function's ArgumentName from ListWidgetViewBindings, which joins a pin id's names with '.'
	// (FMVVMBlueprintPinId::ToString). An input of the conversion node has one name, a split struct pin's members included; an
	// input of a node linked into one of those has a name per node, e.g. "Value.A". Invalid when a name is empty.
	FMVVMBlueprintPinId MakeArgumentPinId(const FString& ArgumentName)
	{
		TArray<FString> Segments;
		ArgumentName.ParseIntoArray(Segments, TEXT("."), false);
		TArray<FName> Names;
		Names.Reserve(Segments.Num());
		for (const FString& Segment : Segments)
		{
			// No pin has such a name, and FName fails fatally on it.
			if (Segment.Len() >= NAME_SIZE)
			{
				return FMVVMBlueprintPinId();
			}
			Names.Add(FName(*Segment));
		}
		return FMVVMBlueprintPinId(MoveTemp(Names));
	}
}

FMVVMBindableFieldDescription UMVVMToolset::DescribeBindableField(const UE::MVVM::FMVVMConstFieldVariant& Field, bool bIsReadable, bool bIsWritable, bool bHasNotify)
{
	FMVVMBindableFieldDescription Description;
	Description.FieldName = Field.GetName().ToString();
	Description.bIsReadable = bIsReadable;
	Description.bIsWritable = bIsWritable;
	Description.bHasNotify = bHasNotify;

	// Informational only -- doesn't gate what's returned.
	if (Field.IsProperty())
	{
		if (const FProperty* Property = Field.GetProperty())
		{
			Description.bIsPrivate = Property->HasAnyPropertyFlags(CPF_NativeAccessSpecifierPrivate);
			Description.bIsProtected = Property->HasAnyPropertyFlags(CPF_NativeAccessSpecifierProtected);
		}
	}
	else if (Field.IsFunction())
	{
		if (const UFunction* Function = Field.GetFunction())
		{
			Description.bIsPrivate = Function->HasAnyFunctionFlags(FUNC_Private);
			Description.bIsProtected = Function->HasAnyFunctionFlags(FUNC_Protected);
		}
	}

	// Prefers the readable (getter) side for function-backed fields with independently-typed getter/setter.
	const TValueOrError<const FProperty*, FText> PropertyTypeResult = bIsReadable
		? UE::MVVM::BindingHelper::TryGetPropertyTypeForSourceBinding(Field)
		: UE::MVVM::BindingHelper::TryGetPropertyTypeForDestinationBinding(Field);
	if (PropertyTypeResult.HasValue())
	{
		Description.FieldType = GetFullCPPTypeName(PropertyTypeResult.GetValue());
	}

	// Getters have no argument (FunctionArgumentType stays empty); setters return void (FunctionReturnType
	// stays empty). Both stay empty for a plain property.
	if (Field.IsFunction())
	{
		if (const FProperty* ArgumentProperty = UE::MVVM::BindingHelper::GetFirstArgumentProperty(Field.GetFunction()))
		{
			Description.FunctionArgumentType = GetFullCPPTypeName(ArgumentProperty);
		}
		if (const FProperty* ReturnProperty = UE::MVVM::BindingHelper::GetReturnProperty(Field.GetFunction()))
		{
			Description.FunctionReturnType = GetFullCPPTypeName(ReturnProperty);
		}
	}

	return Description;
}

// Re-resolves Field via FindFieldByName, then delegates to the overload above. FieldName is kept from
// the argument rather than the resolved field, so a resolution failure still reports the name looked up.
FMVVMBindableFieldDescription UMVVMToolset::DescribeBindableField(UClass* OwningClass, FName FieldName, bool bIsReadable, bool bIsWritable, bool bHasNotify)
{
	if (OwningClass == nullptr)
	{
		FMVVMBindableFieldDescription Description;
		Description.FieldName = FieldName.ToString();
		Description.bIsReadable = bIsReadable;
		Description.bIsWritable = bIsWritable;
		Description.bHasNotify = bHasNotify;
		return Description;
	}

	const UE::MVVM::FMVVMFieldVariant Field = UE::MVVM::BindingHelper::FindFieldByName(OwningClass, FMVVMBindingName(FieldName));
	FMVVMBindableFieldDescription Description = DescribeBindableField(UE::MVVM::FMVVMConstFieldVariant(Field), bIsReadable, bIsWritable, bHasNotify);
	Description.FieldName = FieldName.ToString();
	return Description;
}

TArray<FName> UMVVMToolset::GetToolsToHide_Implementation(const TScriptInterface<IToolsetPermissionProvider>& Provider) const
{
	if (!Provider->IsRestricted())
	{
		return {};
	}

	// CreateViewModel authors a new asset, which a restricted host shouldn't offer.
	return { GET_FUNCTION_NAME_CHECKED(UMVVMToolset, CreateViewModel) };
}

void UMVVMToolset::FixupMVVMData(UWidgetBlueprint* WidgetBlueprint)
{
	UMVVMBlueprintView* View = GetWidgetView(WidgetBlueprint);
	if (!IsValid(View))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to Fixup MVVM data widget '%s'. Invalid MVVM View."), *WidgetBlueprint->GetPathName()));
		return;
	}
		
	View->RecreateGeneratedGraphs();
}

UBlueprint* UMVVMToolset::CreateViewModel(const FString& ViewModelName, const FString& PackagePath, UClass* ParentClass)
{
	if (ParentClass == nullptr)
	{
		ParentClass = UMVVMViewModelBase::StaticClass();
	}

	if (!ParentClass  || !ParentClass->IsChildOf(UMVVMViewModelBase::StaticClass()))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create ViewModel '%s'. ParentClassName '%s' does not refer to a UMVVMViewModelBase subclass."), *ViewModelName, ParentClass ? *ParentClass->GetName() : TEXT("null")));
		return nullptr;
	}

	if (!UToolsetLibrary::IsClassAllowed(ParentClass))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("CreateViewModel: ParentClass '%s' is not permitted in this project."), *ParentClass->GetName()));
		return nullptr;
	}

	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(
			FString::Printf(TEXT("CreateViewModel: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on.")));
		return nullptr;
	}

	if (!UToolsetLibrary::ValidateAssetPath(PackagePath))
	{
		return nullptr;
	}

	const FString FullPackageName = PackagePath / ViewModelName;
	FText PackageNameError;
	if(!FPackageName::IsValidLongPackageName(FullPackageName, false, &PackageNameError))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create ViewModel '%s'. Invalid package path '%s'. %s"), *ViewModelName, *FullPackageName, *(PackageNameError.ToString())));
		return nullptr;
	}

	if (FPackageName::DoesPackageExist(FullPackageName))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create ViewModel '%s'. An asset already exists at '%s'."), *ViewModelName, *FullPackageName));
		return nullptr;
	}

	UPackage* Package = CreatePackage(*FullPackageName);
	if (!IsValid(Package))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create ViewModel '%s'. Failed to create package at '%s'."), *ViewModelName, *FullPackageName));
		return nullptr;
	}

	UBlueprintFactory* Factory = NewObject<UBlueprintFactory>();
	Factory->ParentClass = ParentClass;
	UBlueprint* Blueprint = Cast<UBlueprint>(Factory->FactoryCreateNew(UBlueprint::StaticClass(), Package, FName(*ViewModelName), RF_Public | RF_Standalone, nullptr, GWarn));
	if (!IsValid(Blueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create ViewModel '%s'. Blueprint '%s' could not be created."), *ViewModelName, *ParentClass->GetName()));
		Package->MarkAsGarbage();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		return nullptr;
	}

	FAssetRegistryModule::AssetCreated(Blueprint);
	return Blueprint;
}

void UMVVMToolset::AddViewModelProperty(UBlueprint* ViewModel, const FString& PropertyName, const FString& PropertyType, const FString& DefaultValue)
{
	if (!IsValid(ViewModel))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add ViewModel property '%s'. Invalid ViewModel."), *PropertyName));
		return;
	}

	// Same rule as CreateViewModel and ListViewModels. Check the parent class rather than the generated class, which is
	// stale until the Blueprint is compiled.
	if (ViewModel->ParentClass == nullptr || !ViewModel->ParentClass->IsChildOf(UMVVMViewModelBase::StaticClass()))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add ViewModel property '%s'. '%s' is not a ViewModel: its parent class '%s' does not derive from UMVVMViewModelBase. Use a Blueprint created with CreateViewModel."),
			*PropertyName, *ViewModel->GetPathName(), ViewModel->ParentClass ? *ViewModel->ParentClass->GetName() : TEXT("null")));
		return;
	}

	// A macro library, interface or other special Blueprint can have a ViewModel parent class too, but can't hold member
	// variables. CreateViewModel creates a normal Blueprint class, or a const one when the parent class is const.
	if (ViewModel->BlueprintType != BPTYPE_Normal && ViewModel->BlueprintType != BPTYPE_Const)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add ViewModel property '%s'. '%s' is not a ViewModel: it is a %s, not a Blueprint Class. Use a Blueprint created with CreateViewModel."),
			*PropertyName, *ViewModel->GetPathName(), *StaticEnum<EBlueprintType>()->GetDisplayNameTextByValue(ViewModel->BlueprintType).ToString()));
		return;
	}

	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("AddViewModelProperty: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));
		return;
	}

	FKismetNameValidator Validator(ViewModel);
	EValidatorResult Result = Validator.IsValid(PropertyName);
	if (Result != EValidatorResult::Ok)
	{
		const FString ErrorMessage = FKismetNameValidator::GetErrorString(PropertyName, Result);
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add ViewModel property '%s' on ViewModel '%s'. %s"), *PropertyName, *ViewModel->GetPathName(), *ErrorMessage));
		return;
	}

	FString TypeError;
	const TOptional<FEdGraphPinType> MaybePinType = ResolveViewModelPropertyType(PropertyType, TypeError);
	if (!MaybePinType.IsSet())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add ViewModel property '%s' on ViewModel '%s'. Unsupported property type '%s'. %s"),
			*PropertyName, *ViewModel->GetPathName(), *PropertyType, *TypeError));
		return;
	}
	const FEdGraphPinType& PinType = MaybePinType.GetValue();

	// AddMemberVariable stores any text as the default, and the compiler later drops one the type cannot read, so the property
	// would silently get the type's zero value instead. The schema checks the text of scalar values; a hard reference it checks
	// by the object rather than by its path, and a container or struct it does not check, so those are read below.
	const FName Category = PinType.PinCategory;
	const bool bReadAfterAdding = PinType.IsContainer() || Category == UEdGraphSchema_K2::PC_Struct
		|| Category == UEdGraphSchema_K2::PC_Object || Category == UEdGraphSchema_K2::PC_Class || Category == UEdGraphSchema_K2::PC_Interface;
	FString DefaultValueProblem;
	if (!DefaultValue.IsEmpty() && !bReadAfterAdding
		&& !GetDefault<UEdGraphSchema_K2>()->DefaultValueSimpleValidation(PinType, FName(*PropertyName), DefaultValue, nullptr, FText::GetEmpty(), &DefaultValueProblem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add ViewModel property '%s' on ViewModel '%s'. Default value '%s' does not suit type '%s': %s"),
			*PropertyName, *ViewModel->GetPathName(), *DefaultValue, *UE::BlueprintReferences::PinTypeToText(PinType), *DefaultValueProblem));
		return;
	}

	if (!FBlueprintEditorUtils::AddMemberVariable(ViewModel, *PropertyName, PinType, DefaultValue))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add ViewModel property '%s' on ViewModel '%s'."), *PropertyName, *ViewModel->GetPathName()));
		return;
	}

	// Adding the variable regenerated the skeleton class, whose property reads the text as the compiler will.
	if (!DefaultValue.IsEmpty() && bReadAfterAdding)
	{
		const FProperty* Property = ViewModel->SkeletonGeneratedClass ? FindFProperty<FProperty>(ViewModel->SkeletonGeneratedClass, *PropertyName) : nullptr;
		bool bRead = false;
		if (Property)
		{
			void* Scratch = Property->AllocateAndInitializeValue();
			// The import initializes a struct other than these in place, so leave it uninitialized to keep its members from leaking.
			if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
				StructProperty && StructProperty->Struct
				&& StructProperty->Struct != TBaseStructure<FVector>::Get() && StructProperty->Struct != TBaseStructure<FRotator>::Get()
				&& StructProperty->Struct != TBaseStructure<FTransform>::Get() && StructProperty->Struct != TBaseStructure<FLinearColor>::Get())
			{
				Property->DestroyValue(Scratch);
			}
			bRead = FBlueprintEditorUtils::PropertyValueFromString_Direct(Property, DefaultValue, static_cast<uint8*>(Scratch));
			Property->DestroyAndFreeValue(Scratch);
		}
		if (!bRead)
		{
			FBlueprintEditorUtils::RemoveMemberVariable(ViewModel, *PropertyName);
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add ViewModel property '%s' on ViewModel '%s'. Default value '%s' does not suit type '%s': it could not be read as a value of that type."),
				*PropertyName, *ViewModel->GetPathName(), *DefaultValue, *UE::BlueprintReferences::PinTypeToText(PinType)));
			return;
		}
	}

	// Mark variable with FieldNotify metadata
	FBlueprintEditorUtils::SetBlueprintVariableMetaData(ViewModel, *PropertyName, nullptr, FBlueprintMetadata::MD_FieldNotify, TEXT(""));
	FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(ViewModel);
}

TArray<UClass*> UMVVMToolset::ListViewModels(const FString& SearchPath)
{
	// Callers may include a trailing slash (e.g. "/Game/UI/"), but package paths on the asset registry
	// and on UClass packages never do, so normalize it away before comparing.
	FString NormalizedSearchPath = SearchPath;
	NormalizedSearchPath.RemoveFromEnd(TEXT("/"));

	auto MatchesSearchPath = [&NormalizedSearchPath](const UClass* Class) -> bool
	{
		if (Class == nullptr)
		{
			return false;
		}
		if (NormalizedSearchPath.IsEmpty())
		{
			return true;
		}
		const FString PackagePath = FPackageName::GetLongPackagePath(Class->GetPackage()->GetName());
		return PackagePath == NormalizedSearchPath || PackagePath.StartsWith(NormalizedSearchPath + TEXT("/"));
	};

	// GetDerivedClasses walks the in-memory class hierarchy and has no filter option, so
	// we need to filter its results by the search path ourselves. It also returns the SKEL_/REINST_
	// classes of Blueprint ViewModels, which can't be used on a widget, so only keep the authoritative ones.
	TArray<UClass*> Results;
	{
		TArray<UClass*> LoadedClasses;
		GetDerivedClasses(UMVVMViewModelBase::StaticClass(), LoadedClasses, true);
		for (UClass* Class : LoadedClasses)
		{
			// A leftover SKEL_/REINST_/TRASH_ class can still derive from the ViewModel base after its Blueprint was
			// reparented, so check the mapped class again.
			UClass* ViewModelClass = GetAuthoritativeViewModelClass(Class);
			if (ViewModelClass != nullptr && ViewModelClass->IsChildOf(UMVVMViewModelBase::StaticClass()) && MatchesSearchPath(ViewModelClass))
			{
				Results.AddUnique(ViewModelClass);
			}
		}
	}

	FARFilter Filter;
	Filter.ClassPaths.Add(UMVVMViewModelBase::StaticClass()->GetClassPathName());
	Filter.bRecursiveClasses = true;
	if (!NormalizedSearchPath.IsEmpty())
	{
		Filter.PackagePaths.Add(FName(*NormalizedSearchPath));
		Filter.bRecursivePaths = true;
	}

	TArray<FAssetData> AssetList;
	UAssetRegistryHelpers::GetBlueprintAssets(Filter, AssetList);
	for (const FAssetData& AssetData : AssetList)
	{
		// We resolve each asset's generated class (the actual ViewModel class) rather than the UBlueprint wrapper that
		// FAssetData::GetClass() would return.
		FString GeneratedClassPath;
		if (AssetData.GetTagValue(FBlueprintTags::GeneratedClassPath, GeneratedClassPath))
		{
			const FString ClassObjectPath = FPackageName::ExportTextPathToObjectPath(GeneratedClassPath);
			if (UClass* GeneratedClass = LoadClass<UMVVMViewModelBase>(nullptr, *ClassObjectPath))
			{
				Results.AddUnique(GeneratedClass);
			}
		}
	}

	Results.RemoveAll([](const UClass* Class) { return !UToolsetLibrary::IsClassAllowed(Class); });
	return Results;
}

TArray<UClass*> UMVVMToolset::ListWidgetViewModels(UWidgetBlueprint* WidgetBlueprint)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to list ViewModels. Invalid widget blueprint."));
		return TArray<UClass*>();
	}

	// A widget without an MVVM view uses no ViewModels.
	UMVVMBlueprintView* View = FindWidgetView(WidgetBlueprint);
	if (!IsValid(View))
	{
		return TArray<UClass*>();
	}

	TArray<UClass*> Results;
	for(const FMVVMBlueprintViewModelContext& ViewModelContext : View->GetViewModels())
	{
		if (UClass* Class = ViewModelContext.GetViewModelClass())
		{
			Results.Add(Class);
		}
	}

	// ViewModels declared on a parent Widget Blueprint can be bound against by this blueprint too.
	for (const FMVVMBlueprintViewModelContext& ViewModelContext : View->GetInheritedViewModels())
	{
		if (UClass* Class = ViewModelContext.GetViewModelClass())
		{
			Results.AddUnique(Class);
		}
	}
	return Results;
}

TArray<FMVVMViewModelDescription> UMVVMToolset::ListWidgetViewModelsInHierarchy(UWidgetBlueprint* WidgetBlueprint)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("ListWidgetViewModelsInHierarchy: Invalid widget blueprint."));
		return TArray<FMVVMViewModelDescription>();
	}

	TArray<FMVVMViewModelDescription> Results;
	TSet<FGuid> ListedViewModelIds;
	auto AddViewModels = [&Results, &ListedViewModelIds](const UWidgetBlueprint* DeclaringBlueprint, bool bIsInherited)
	{
		const UMVVMBlueprintView* View = FindWidgetView(DeclaringBlueprint);
		if (View == nullptr)
		{
			return;
		}
		for (const FMVVMBlueprintViewModelContext& ViewModelContext : View->GetViewModels())
		{
			bool bAlreadyListed = false;
			ListedViewModelIds.Add(ViewModelContext.GetViewModelId(), &bAlreadyListed);
			if (bAlreadyListed)
			{
				continue;
			}
			FMVVMViewModelDescription& Description = Results.Emplace_GetRef();
			Description.ViewModelId = ViewModelContext.GetViewModelId();
			Description.ViewModelName = ViewModelContext.GetViewModelName();
			Description.ViewModelClass = ViewModelContext.GetViewModelClass();
			Description.bIsInherited = bIsInherited;
			Description.DeclaringWidgetBlueprint = DeclaringBlueprint->GetPathName();
		}
	};

	AddViewModels(WidgetBlueprint, /*bIsInherited*/false);
	for (const UWidgetBlueprint* ParentBlueprint : FindParentWidgetBlueprintsWithView(WidgetBlueprint))
	{
		AddViewModels(ParentBlueprint, /*bIsInherited*/true);
	}
	return Results;
}

void UMVVMToolset::AddViewModelToWidget(UWidgetBlueprint* WidgetBlueprint, UClass* ViewModelClass)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to add ViewModel to widget. Invalid widget blueprint."));
		return;
	}

	if (!ViewModelClass)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("AddViewModelToWidget: ViewModelClass is required."));
		return;
	}

	// Registering a SKEL_ class would make the widget fail to compile, so register the authoritative class instead.
	UObject* ViewModelContext = ViewModelClass;
	if (!NormalizeViewModelContext(ViewModelContext, TEXT("AddViewModelToWidget")))
	{
		return;
	}
	ViewModelClass = CastChecked<UClass>(ViewModelContext);

	// Same rule as the editor's ViewModel picker (SMVVMSelectViewModel). Widgets and UI Components implement
	// INotifyFieldValueChanged too, but they are not ViewModels.
	if (ViewModelClass->IsChildOf(UWidget::StaticClass()) || ViewModelClass->IsChildOf(UUIComponent::StaticClass()))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("AddViewModelToWidget: '%s' is a widget or UI Component, not a ViewModel. Use a ViewModel class, see ListViewModels."), *ViewModelClass->GetName()));
		return;
	}
	if (!ViewModelClass->ImplementsInterface(UNotifyFieldValueChanged::StaticClass()))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("AddViewModelToWidget: '%s' is not a ViewModel: it does not implement INotifyFieldValueChanged. Use a ViewModel class, see ListViewModels."), *ViewModelClass->GetName()));
		return;
	}

	if (!UToolsetLibrary::IsClassAllowed(ViewModelClass))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("AddViewModelToWidget: ViewModelClass '%s' is not permitted in this project."), *ViewModelClass->GetName()));
		return;
	}

	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("AddViewModelToWidget: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));
		return;
	}

	if (!EnsureViewModelCompiled(ViewModelClass, TEXT("AddViewModelToWidget")))
	{
		return;
	}

	UMVVMBlueprintView* View = GetWidgetView(WidgetBlueprint);
	if (!IsValid(View))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add ViewModel to widget '%s'. Invalid MVVM View."), *WidgetBlueprint->GetPathName()));
		return;
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to remove binding. UMVVMEditorSubsystem not loaded.")));
		return;
	}

	if (!MVVMEditorSubsystem->AddViewModel(WidgetBlueprint, ViewModelClass).IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add ViewModel '%s' to widget '%s'."), *ViewModelClass->GetName(), *WidgetBlueprint->GetPathName()));
	}
}

namespace
{
	// Fills one direction of a binding's conversion (function name + input-pin sources).
	// When bSourceToDestination is true this extracts the forward (source -> destination)
	// conversion; otherwise the backward (destination -> source) conversion, covering TwoWay and
	// OneWayToSource bindings. Returns true when a conversion function is present for that
	// direction, in which case the matching direct property path (SourcePath / DestinationPath) is
	// emptied and the real inputs live on the conversion function's argument pins. Mirrors the
	// per-direction extraction in UE::MVVM::Private::GetBindingPathName so a multi-argument
	// conversion is represented correctly.
	bool PopulateBindingConversion(const UWidgetBlueprint* WidgetBlueprint, const FMVVMBlueprintViewBinding& Binding, bool bSourceToDestination, FMVVMViewBindingConversion& OutConversion)
	{
		const UMVVMBlueprintViewConversionFunction* ConversionFunction = Binding.Conversion.GetConversionFunction(bSourceToDestination);
		if (!ConversionFunction)
		{
			return false;
		}

		// An unresolved function reference (e.g. a Node whose class is gone) has no name. Report it the
		// same way GetBindingPathName does instead of the "None" string of an empty FName.
		const FName FunctionName = ConversionFunction->GetConversionFunction().GetName();
		OutConversion.FunctionName = FunctionName.IsNone() ? TEXT("<ERROR>") : FunctionName.ToString();
		for (const FMVVMBlueprintPin& Pin : ConversionFunction->GetPins())
		{
			// A split struct pin carries no value of its own; its inputs are the sub-pins that follow it.
			if (Pin.IsSplit())
			{
				continue;
			}

			FMVVMViewBindingSource& Source = OutConversion.Sources.Emplace_GetRef();
			Source.ArgumentName = Pin.GetId().ToString();
			Source.bIsOrphaned = Pin.GetStatus() == EMVVMBlueprintPinStatus::Orphaned;
			if (Pin.UsedPathAsValue())
			{
				Source.Path = Pin.GetPath().ToString(WidgetBlueprint, false, false);
			}
			else
			{
				// Unbound pin: report its literal default value instead of a property path.
				Source.Path = Pin.GetValueAsString(WidgetBlueprint->SkeletonGeneratedClass);
				Source.bIsLiteralValue = true;
			}
		}
		return true;
	}

	// WidgetBlueprint is the one that declares Binding: paths are rendered against its widgets and ViewModels.
	FMVVMViewBindingDescription DescribeBinding(const UWidgetBlueprint* WidgetBlueprint, const FMVVMBlueprintViewBinding& Binding, bool bIsInherited)
	{
		FMVVMViewBindingDescription Description;
		Description.BindingId = Binding.BindingId;
		Description.DisplayName = Binding.GetDisplayNameString(WidgetBlueprint, true);
		Description.BindingType = Binding.BindingType;
		Description.bEnabled = Binding.bEnabled;
		Description.bCompile = Binding.bCompile;
		Description.bOverrideExecutionMode = Binding.bOverrideExecutionMode;
		Description.ExecutionMode = Binding.OverrideExecutionMode;
		Description.bIsInherited = bIsInherited;
		Description.DeclaringWidgetBlueprint = WidgetBlueprint->GetPathName();

		// Source (forward) endpoint: a source-to-destination conversion, or a direct property path.
		if (!PopulateBindingConversion(WidgetBlueprint, Binding, /*bSourceToDestination*/true, Description.SourceToDestinationConversion)
			&& Binding.SourcePath.IsValid())
		{
			Description.SourcePath = Binding.SourcePath.ToString(WidgetBlueprint, false, false);
		}

		// Destination (backward) endpoint: a destination-to-source conversion, or a direct property path.
		if (!PopulateBindingConversion(WidgetBlueprint, Binding, /*bSourceToDestination*/false, Description.DestinationToSourceConversion)
			&& Binding.DestinationPath.IsValid())
		{
			Description.DestinationPath = Binding.DestinationPath.ToString(WidgetBlueprint, false, false);
		}
		return Description;
	}
}

TArray<FMVVMViewBindingDescription> UMVVMToolset::ListWidgetViewBindings(UWidgetBlueprint* WidgetBlueprint)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to list view bindings. Invalid widget blueprint."));
		return TArray<FMVVMViewBindingDescription>();
	}

	// A widget without an MVVM view has no view bindings.
	UMVVMBlueprintView* View = FindWidgetView(WidgetBlueprint);
	if (!IsValid(View))
	{
		return TArray<FMVVMViewBindingDescription>();
	}

	TArray<FMVVMViewBindingDescription> Results;
	for (const FMVVMBlueprintViewBinding& Binding : View->GetBindings())
	{
		Results.Add(DescribeBinding(WidgetBlueprint, Binding, /*bIsInherited*/false));
	}

	return Results;
}

TArray<FMVVMViewBindingDescription> UMVVMToolset::ListInheritedWidgetViewBindings(UWidgetBlueprint* WidgetBlueprint)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("ListInheritedWidgetViewBindings: Invalid widget blueprint."));
		return TArray<FMVVMViewBindingDescription>();
	}

	TArray<FMVVMViewBindingDescription> Results;
	for (const UWidgetBlueprint* ParentBlueprint : FindParentWidgetBlueprintsWithView(WidgetBlueprint))
	{
		for (const FMVVMBlueprintViewBinding& Binding : FindWidgetView(ParentBlueprint)->GetBindings())
		{
			Results.Add(DescribeBinding(ParentBlueprint, Binding, /*bIsInherited*/true));
		}
	}
	return Results;
}

void UMVVMToolset::RemoveWidgetViewBinding(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingId)
{
	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("RemoveWidgetViewBinding: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));
		return;
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to remove binding. UMVVMEditorSubsystem not loaded.")));
		return;
	}

	FString ErrorMessage;
	UMVVMBlueprintView* View = GetWidgetView(WidgetBlueprint);
	if (!IsValid(View))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to remove binding. Invalid MVVM View")));
		return;
	}

	FMVVMBlueprintViewBinding* Binding = View->GetBinding(BindingId);
	if (Binding == nullptr)
	{	
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to remove binding. Invalid BindingId '%s'."), *BindingId.ToString()));
		return;
	}

	MVVMEditorSubsystem->RemoveBinding(WidgetBlueprint, *Binding);
	if (View->GetBinding(BindingId) != nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to remove binding due to an unknown reason.")));
	}
}

void UMVVMToolset::SetWidgetViewBindingEnabled(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, bool bEnabled, bool bCompile)
{
	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to set binding enabled state. UMVVMEditorSubsystem not loaded.")));
		return;
	}
	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("SetWidgetViewBindingEnabled: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));
		return;
	}

	UMVVMBlueprintView* View = GetWidgetView(WidgetBlueprint);
	if (!IsValid(View))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to set binding enabled state. Invalid MVVM View")));
		return;
	}

	FMVVMBlueprintViewBinding* Binding = View->GetBinding(BindingID);
	if (Binding == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to set binding enabled state. Invalid BindingId '%s'."), *BindingID.ToString()));
		return;
	}

	MVVMEditorSubsystem->SetEnabledForBinding(WidgetBlueprint, *Binding, bEnabled);
	MVVMEditorSubsystem->SetCompileForBinding(WidgetBlueprint, *Binding, bCompile);
}

bool UMVVMToolset::SetBindingMode(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, EMVVMBindingMode Mode)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to set binding mode. Invalid widget blueprint."));
		return false;
	}

	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("SetBindingMode: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));
		return false;
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to set binding mode. UMVVMEditorSubsystem not loaded.")));
		return false;
	}

	UMVVMBlueprintView* View = GetWidgetView(WidgetBlueprint);
	if (!IsValid(View))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to set binding mode. Invalid MVVM View")));
		return false;
	}

	FMVVMBlueprintViewBinding* Binding = View->GetBinding(BindingID);
	if (Binding == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to set binding mode. Invalid BindingId '%s'."), *BindingID.ToString()));
		return false;
	}

	MVVMEditorSubsystem->SetBindingTypeForBinding(WidgetBlueprint, *Binding, Mode);
	return true;
}

void UMVVMToolset::SetConversionFunctionArgumentLiteral(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, const FString& ArgumentName, const FString& Value, bool bSourceToDestination)
{
	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(
			TEXT("SetConversionFunctionArgumentLiteral: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));

		return;
	}

	const TCHAR* FailurePrefix = TEXT("Failed to set conversion function argument");

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. UMVVMEditorSubsystem not loaded."), FailurePrefix, *ArgumentName));
		
		return;
	}

	FText Error;
	if (!MVVMEditorSubsystem->SetConversionFunctionArgumentLiteral(WidgetBlueprint, BindingID, ArgumentName, Value, bSourceToDestination, Error))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. %s"), FailurePrefix, *ArgumentName, *Error.ToString()));
		
		return;
	}

	// Only an edit marks the blueprint as modified. A failed compile keeps the edit; the caller reads the errors with CompileWidgetBlueprint.
	if (!WidgetBlueprint->IsUpToDate())
	{
		FKismetEditorUtilities::CompileBlueprint(WidgetBlueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
		if (WidgetBlueprint->Status == BS_Error)
		{
			UE_LOGF(LogMVVMToolset, Warning, "Conversion function argument '%ls' was edited, but widget blueprint '%ls' failed to compile. Use CompileWidgetBlueprint to read the errors.", *ArgumentName, *WidgetBlueprint->GetPathName());
		}
	}
}

void UMVVMToolset::SetConversionFunctionArgumentPath(
	UWidgetBlueprint* WidgetBlueprint,
	const FGuid& BindingID,
	const FString& ArgumentName,
	const FString& PropertyPath,
	UObject* Context,
	bool bSourceToDestination)
{
	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(
			TEXT("SetConversionFunctionArgumentPath: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));

		return;
	}

	const TCHAR* FailurePrefix = TEXT("Failed to set the path of conversion function argument");

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. UMVVMEditorSubsystem not loaded."), FailurePrefix, *ArgumentName));

		return;
	}

	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. Invalid widget blueprint."), FailurePrefix, *ArgumentName));

		return;
	}

	UMVVMBlueprintView* View = MVVMEditorSubsystem->GetView(WidgetBlueprint);
	FMVVMBlueprintViewBinding* Binding = View ? View->GetBinding(BindingID) : nullptr;
	if (Binding == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. Invalid BindingId '%s'. Use a BindingId from ListWidgetViewBindings."), FailurePrefix, *ArgumentName, *BindingID.ToString()));

		return;
	}

	UMVVMBlueprintViewConversionFunction* ConversionFunction = Binding->Conversion.GetConversionFunction(bSourceToDestination);
	if (ConversionFunction == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The binding has no %s conversion function. ListWidgetViewBindings shows which direction has one."), FailurePrefix, *ArgumentName, bSourceToDestination ? TEXT("source to destination") : TEXT("destination to source")));

		return;
	}

	// The editor builds no graph for a conversion function that no longer resolves, so its pin wouldn't be found; this says why.
	if (!ConversionFunction->IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The binding's conversion function no longer resolves or isn't a valid conversion function (e.g. it was deleted). Remove the binding and create it again with CreateViewBinding."), FailurePrefix, *ArgumentName));

		return;
	}

	// The same input test as UMVVMEditorSubsystem::SetConversionFunctionArgumentLiteral: the return value and a split struct pin
	// aren't arguments.
	const FMVVMBlueprintPinId PinId = MakeArgumentPinId(ArgumentName);
	const UEdGraphPin* Pin = PinId.IsValid() ? MVVMEditorSubsystem->GetConversionFunctionArgumentPin(WidgetBlueprint, *Binding, PinId, bSourceToDestination) : nullptr;
	if (Pin == nullptr || Pin->bOrphanedPin || !UE::MVVM::ConversionFunctionHelper::IsInputPin(Pin))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The conversion function has no such input pin. Use an ArgumentName from the binding's conversion Sources in ListWidgetViewBindings."), FailurePrefix, *ArgumentName));

		return;
	}
	const FText PinTypeText = UEdGraphSchema_K2::TypeToText(Pin->PinType);

	// A refused path is undone by restoring the pin's saved path, or its literal from the graph pin. Setting a path first removes
	// the nodes the pin is linked to, so a link that isn't a property path in both the saved pin and the graph (e.g. a nested
	// conversion function) would be lost, and re-saving the pins drops saved inputs nested under it; refuse both before any change.
	// So is a saved path without a source (a nested conversion function), also when the graph couldn't rebuild it and doesn't link it.
	const FMVVMBlueprintPin* SavedPin = ConversionFunction->GetPins().FindByPredicate([&PinId](const FMVVMBlueprintPin& Other) { return Other.GetId() == PinId; });
	const FMVVMBlueprintPropertyPath PreviousPath = SavedPin && SavedPin->UsedPathAsValue() ? SavedPin->GetPath() : FMVVMBlueprintPropertyPath();
	if ((Pin->LinkedTo.Num() > 0
			&& (!PreviousPath.IsValid() || !MVVMEditorSubsystem->GetPathForConversionFunctionArgument(WidgetBlueprint, *Binding, PinId, bSourceToDestination).IsValid()))
		|| (SavedPin != nullptr && SavedPin->GetPath().HasPaths() && !PreviousPath.IsValid())
		|| ConversionFunction->GetPins().ContainsByPredicate([&PinId](const FMVVMBlueprintPin& Other) { return Other.GetId().IsChildOf(PinId); }))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The pin is linked to something other than a property path, e.g. a nested conversion function, or has saved inputs of one, or holds a saved one the graph doesn't link, which this tool couldn't restore if the path were refused. Clear it with ClearConversionFunctionArgumentPath, or set a new literal, first; only a new literal removes saved inputs of a nested conversion function."), FailurePrefix, *ArgumentName));

		return;
	}

	// After the checks above, so a ViewModel isn't compiled for a call that is refused anyway. If compiling a ViewModel with
	// uncompiled changes breaks the pin's current path (e.g. renames or retypes its property), a refused path can't restore it;
	// the header says to compile changed ViewModels first.
	const FMVVMBlueprintPropertyPath Path = ResolveArgumentPath(*MVVMEditorSubsystem, WidgetBlueprint, Context, PropertyPath, TEXT("SetConversionFunctionArgumentPath"), FString::Printf(TEXT("%s '%s'."), FailurePrefix, *ArgumentName));
	if (!Path.IsValid())
	{
		return;
	}

	{
		// One undo step, so undoing a refused path doesn't undo only its restore.
		FScopedTransaction Transaction(NSLOCTEXT("MVVMToolset", "SetConversionFunctionArgumentPath", "MVVM Set Conversion Function Argument Path"));

		// The editor records the view but not the conversion function, which holds the saved pins; as in
		// UMVVMEditorSubsystem::SetConversionFunctionArgumentLiteral, undo wouldn't restore them otherwise.
		ConversionFunction->SetFlags(RF_Transactional);
		ConversionFunction->Modify();
		MVVMEditorSubsystem->SetPathForConversionFunctionArgument(WidgetBlueprint, *Binding, PinId, Path, bSourceToDestination);

		// The editor saves the new path before it connects it, and leaves the pin unconnected when the path's type doesn't fit.
		if (!MVVMEditorSubsystem->GetPathForConversionFunctionArgument(WidgetBlueprint, *Binding, PinId, bSourceToDestination).IsValid())
		{
			if (PreviousPath.IsValid())
			{
				MVVMEditorSubsystem->SetPathForConversionFunctionArgument(WidgetBlueprint, *Binding, PinId, PreviousPath, bSourceToDestination);
			}
			else
			{
				// The pin's literal value is still on the graph pin. There's no API to re-save one pin, so this re-saves them all
				// from the graph, as UMVVMBlueprintView::PreSave's SavePinValues does (which also drops orphaned pins).
				ConversionFunction->UpdatePinValues(WidgetBlueprint);
			}
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The editor couldn't connect '%s' to the pin, which takes a %s. Bind it to a property of a type that fits."), FailurePrefix, *ArgumentName, *PropertyPath, *PinTypeText.ToString()));

			return;
		}
	}

	// A failed compile keeps the edit; the caller reads the errors with CompileWidgetBlueprint.
	if (!WidgetBlueprint->IsUpToDate())
	{
		FKismetEditorUtilities::CompileBlueprint(WidgetBlueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
		if (WidgetBlueprint->Status == BS_Error)
		{
			UE_LOGF(LogMVVMToolset, Warning, "Conversion function argument '%ls' was bound to '%ls', but widget blueprint '%ls' failed to compile. Use CompileWidgetBlueprint to read the errors.", *ArgumentName, *PropertyPath, *WidgetBlueprint->GetPathName());
		}
	}
}

void UMVVMToolset::ClearConversionFunctionArgumentPath(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, const FString& ArgumentName, bool bSourceToDestination)
{
	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(
			TEXT("ClearConversionFunctionArgumentPath: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));

		return;
	}

	const TCHAR* FailurePrefix = TEXT("Failed to clear the path of conversion function argument");

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. UMVVMEditorSubsystem not loaded."), FailurePrefix, *ArgumentName));

		return;
	}

	UMVVMBlueprintView* View = GetWidgetView(WidgetBlueprint);
	if (!IsValid(View))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. Invalid MVVM View."), FailurePrefix, *ArgumentName));

		return;
	}

	FMVVMBlueprintViewBinding* Binding = View->GetBinding(BindingID);
	if (Binding == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. Invalid BindingId '%s'."), FailurePrefix, *ArgumentName, *BindingID.ToString()));

		return;
	}

	const UMVVMBlueprintViewConversionFunction* ConversionFunction = Binding->Conversion.GetConversionFunction(bSourceToDestination);
	if (ConversionFunction == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The binding has no %s conversion function."), FailurePrefix, *ArgumentName, bSourceToDestination ? TEXT("source to destination") : TEXT("destination to source")));

		return;
	}

	// The editor builds no graph for a conversion function that no longer resolves, so its pin wouldn't be found; this says why.
	if (!ConversionFunction->IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The binding's conversion function no longer resolves or isn't a valid conversion function (e.g. it was deleted). Remove the binding and create it again with CreateViewBinding."), FailurePrefix, *ArgumentName));

		return;
	}

	const FMVVMBlueprintPinId PinId = MakeArgumentPinId(ArgumentName);
	const UEdGraphPin* Pin = PinId.IsValid() ? MVVMEditorSubsystem->GetConversionFunctionArgumentPin(WidgetBlueprint, *Binding, PinId, bSourceToDestination) : nullptr;
	if (Pin == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The conversion function has no such input pin."), FailurePrefix, *ArgumentName));

		return;
	}

	// A pin can also hold a saved path the graph doesn't link (e.g. a nested conversion function it couldn't rebuild), which
	// SetConversionFunctionArgumentPath refuses to replace until it is cleared.
	const FMVVMBlueprintPin* SavedPin = ConversionFunction->GetPins().FindByPredicate([&PinId](const FMVVMBlueprintPin& Other) { return Other.GetId() == PinId; });
	if (Pin->LinkedTo.Num() == 0 && (SavedPin == nullptr || !SavedPin->GetPath().HasPaths()))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The pin is not bound to a property path."), FailurePrefix, *ArgumentName));

		return;
	}

	MVVMEditorSubsystem->SetPathForConversionFunctionArgument(WidgetBlueprint, *Binding, PinId, FMVVMBlueprintPropertyPath(), bSourceToDestination);

	// A failed compile keeps the edit; the caller reads the errors with CompileWidgetBlueprint.
	FKismetEditorUtilities::CompileBlueprint(WidgetBlueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
	if (WidgetBlueprint->Status == BS_Error)
	{
		UE_LOGF(LogMVVMToolset, Warning, "Conversion function argument '%ls' was edited, but widget blueprint '%ls' failed to compile. Use CompileWidgetBlueprint to read the errors.", *ArgumentName, *WidgetBlueprint->GetPathName());
	}
}

TArray<FString> UMVVMToolset::ListBindableWidgetProperties(UWidgetBlueprint* WidgetBlueprint, UWidget* Widget)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to list bindable widget properties. Invalid widget blueprint."));
		return TArray<FString>();
	}

	if (!IsValid(Widget))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to list bindable widget properties. Invalid widget."));
		return TArray<FString>();
	}

	// Mirror the Accessor fallback used elsewhere in this file (e.g. ListWidgetViewEvents):
	// freshly created/uncompiled blueprints may not have a GeneratedClass yet.
	const UClass* AccessorClass = WidgetBlueprint->GeneratedClass ? WidgetBlueprint->GeneratedClass : WidgetBlueprint->SkeletonGeneratedClass;

	const UClass* WidgetClass = Widget->GetClass();
	const UMVVMDeveloperProjectSettings* Settings = GetDefault<UMVVMDeveloperProjectSettings>();

	// Same permission filter as the editor's binding picker; the compiler rejects anything it hides.
	TArray<FString> Results;
	const TArray<FMVVMAvailableBinding> Bindings = UMVVMSubsystem::GetAvailableBindings(WidgetClass, AccessorClass);
	Results.Reserve(Bindings.Num());
	for (const FMVVMAvailableBinding& Binding : Bindings)
	{
		const UE::MVVM::FMVVMConstFieldVariant Field = UE::MVVM::BindingHelper::FindFieldByName(WidgetClass, Binding.GetBindingName());
		if (Settings->IsPropertyPathAllowed(WidgetBlueprint, WidgetClass, MakeArrayView(&Field, 1)))
		{
			Results.Add(Binding.GetBindingName().ToString());
		}
	}
	return Results;
}

FMVVMBindableFieldListResult UMVVMToolset::ListClassBindableFields(UClass* TargetClass, UClass* AccessorClass)
{
	if (TargetClass == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to list bindable fields. Invalid TargetClass."));
		return FMVVMBindableFieldListResult();
	}

	// A class with no INotifyFieldValueChanged (e.g. AActor) isn't an error; GetAvailableBindings already
	// reports bHasNotify = false for every field.
	const TArray<FMVVMAvailableBinding> AvailableBindings = UMVVMSubsystem::GetAvailableBindings(TargetClass, AccessorClass);

	FMVVMBindableFieldListResult Result;
	Result.AvailableFieldCount = AvailableBindings.Num();

	Result.Fields.Reserve(AvailableBindings.Num());
	for (const FMVVMAvailableBinding& Binding : AvailableBindings)
	{
		Result.Fields.Add(DescribeBindableField(TargetClass, Binding.GetBindingName().ToName(), Binding.IsReadable(), Binding.IsWritable(), Binding.HasNotify()));
	}
	return Result;
}

FMVVMBindableFieldListResult UMVVMToolset::ListPropertyPathBindableFields(UWidgetBlueprint* WidgetBlueprint, const FString& PropertyPath, UObject* Context)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to list bindable fields. Invalid widget blueprint."));
		return FMVVMBindableFieldListResult();
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to list bindable fields for widget '%s'. UMVVMEditorSubsystem not loaded."), *WidgetBlueprint->GetName()));
		return FMVVMBindableFieldListResult();
	}

	Context = GetNewestViewModelContext(Context);

	FString Error;
	const FMVVMBlueprintPropertyPath ResolvedPath = MVVMEditorSubsystem->ResolvePropertyPath(WidgetBlueprint, Context, PropertyPath, Error);
	if (!Error.IsEmpty())
	{
		// An unresolved PropertyPath is a normal "not found" outcome, not a caller mistake -- return an
		// empty, non-error result, but keep the reason.
		FMVVMBindableFieldListResult Result;
		Result.ErrorMessage = Error;
		return Result;
	}

	// Uses GetCompleteFields, not GetFields, like ResolveFieldForConversion above.
	const TArray<UE::MVVM::FMVVMConstFieldVariant> ResolvedFields = ResolvedPath.GetCompleteFields(WidgetBlueprint);
	if (ResolvedFields.IsEmpty() || ResolvedFields.Last().IsEmpty())
	{
		return FMVVMBindableFieldListResult();
	}

	const UE::MVVM::FMVVMConstFieldVariant& LeafField = ResolvedFields.Last();
	// GetOwner() returns a UScriptStruct (not UClass) for a struct-nested leaf (e.g. "ColorAndOpacity.R");
	// OwningClass legitimately stays null then. Only used for the notify-capable lookup below.
	UClass* OwningClass = Cast<UClass>(LeafField.GetOwner());
	const FName FieldName = LeafField.GetName();

	// Readable/writable stand in for source/destination binding validity.
	const TValueOrError<void, FString> SourceCheck = ValidateBindingFieldPath(WidgetBlueprint, ResolvedPath, EFieldPathUsage::Read);
	const TValueOrError<void, FString> DestinationCheck = ValidateBindingFieldPath(WidgetBlueprint, ResolvedPath, EFieldPathUsage::Write);
	const bool bIsReadable = SourceCheck.HasValue() && UE::MVVM::BindingHelper::TryGetPropertyTypeForSourceBinding(LeafField).HasValue();
	const bool bIsWritable = DestinationCheck.HasValue() && UE::MVVM::BindingHelper::TryGetPropertyTypeForDestinationBinding(LeafField).HasValue();
	if (!bIsReadable && !bIsWritable && (SourceCheck.HasError() || DestinationCheck.HasError()))
	{
		FMVVMBindableFieldListResult Result;
		Result.ErrorMessage = SourceCheck.HasError() ? SourceCheck.GetError() : DestinationCheck.GetError();
		return Result;
	}

	// OwningClass is passed as both Container and Accessor, granting full access for this read-only lookup.
	bool bHasNotify = false;
	if (OwningClass != nullptr)
	{
		const FMVVMBindingName LeafBindingName(FieldName);
		for (const FMVVMAvailableBinding& AvailableBinding : UMVVMSubsystem::GetAvailableBindings(OwningClass, OwningClass))
		{
			if (AvailableBinding.GetBindingName() == LeafBindingName)
			{
				bHasNotify = AvailableBinding.HasNotify();
				break;
			}
		}
	}

	FMVVMBindableFieldListResult Result;
	Result.Fields.Add(DescribeBindableField(LeafField, bIsReadable, bIsWritable, bHasNotify));
	Result.AvailableFieldCount = Result.Fields.Num();
	return Result;
}

namespace
{
	// UMVVMEditorSubsystem::TryAutoConvertBinding with a ConversionName, with the source bound the way the editor connects it
	// (FindSourceArgumentPin) rather than by the MVVM runtime compatibility check alone, and also for a destination that is a
	// function (a setter), which TryAutoConvertBinding doesn't take: the destination type is then the setter's argument. Assigns
	// the conversion function when it converts to the destination's type, and binds the source to the input FindSourceArgumentPin
	// picks. False otherwise, including when the graph doesn't connect the source to that input.
	bool TryApplyNamedConversion(UMVVMEditorSubsystem& MVVMEditorSubsystem, UWidgetBlueprint* WidgetBlueprint, FMVVMBlueprintViewBinding& Binding, FName ConversionName)
	{
		// Assigning a conversion function clears the binding's source path.
		const FMVVMBlueprintPropertyPath SourcePath = Binding.SourcePath;

		// The types UMVVMEditorSubsystem::IsValidConversionFunction reads from paths: a getter's return value, a setter's argument.
		// Resolved again before each use: assigning a candidate edits the view and its graphs, which can regenerate the skeleton
		// class the properties come from.
		const FMVVMBlueprintPropertyPath DestinationPath = Binding.DestinationPath;
		auto ResolveEndpoints = [WidgetBlueprint, &SourcePath, &DestinationPath](const FProperty*& OutSourceProperty, const FProperty*& OutDestinationValueProperty, bool& bOutIsSetterDestination)
		{
			const TArray<UE::MVVM::FMVVMConstFieldVariant> SourceFields = SourcePath.GetCompleteFields(WidgetBlueprint);
			const TArray<UE::MVVM::FMVVMConstFieldVariant> DestinationFields = DestinationPath.GetCompleteFields(WidgetBlueprint);
			if (SourceFields.IsEmpty() || DestinationFields.IsEmpty())
			{
				return false;
			}
			const UE::MVVM::FMVVMConstFieldVariant& SourceField = SourceFields.Last();
			OutSourceProperty = SourceField.IsProperty()
				? SourceField.GetProperty()
				: (SourceField.IsFunction() ? UE::MVVM::BindingHelper::GetReturnProperty(SourceField.GetFunction()) : nullptr);
			const UE::MVVM::FMVVMConstFieldVariant& DestinationField = DestinationFields.Last();
			bOutIsSetterDestination = DestinationField.IsFunction();
			OutDestinationValueProperty = bOutIsSetterDestination
				? UE::MVVM::BindingHelper::GetFirstArgumentProperty(DestinationField.GetFunction())
				: (DestinationField.IsProperty() ? DestinationField.GetProperty() : nullptr);
			return OutSourceProperty != nullptr && OutDestinationValueProperty != nullptr;
		};
		const FProperty* SourceProperty = nullptr;
		const FProperty* DestinationValueProperty = nullptr;
		bool bIsSetterDestination = false;
		if (!ResolveEndpoints(SourceProperty, DestinationValueProperty, bIsSetterDestination))
		{
			return false;
		}

		// The project's conversion functions. Neither the source nor the setter's argument type is passed: the AllowedList filter
		// (UE::MVVM::ConversionFunctionLibrary::FCollection::GetFunctions) tests a function's arguments against the source, and a
		// node's result against the destination, in the reverse direction, so it would drop a function whose input takes a base
		// class of the source and a node whose result is a subclass of the argument. GetConversionFunctionPins tests the source
		// against the inputs, SetSourceToDestinationConversionFunction a function's return type and the check below a node's
		// result, in the right direction.
		for (const UE::MVVM::FConversionFunctionValue& ConversionFunction : MVVMEditorSubsystem.GetConversionFunctions(WidgetBlueprint, nullptr, nullptr))
		{
			if (ConversionFunction.GetFName() != ConversionName)
			{
				continue;
			}
			if (!ResolveEndpoints(SourceProperty, DestinationValueProperty, bIsSetterDestination))
			{
				return false;
			}

			// A setter has no current value to give the input that MVVMBindToDestination names.
			if (bIsSetterDestination && !(ConversionFunction.IsFunction() ? ConversionFunction.GetFunction()->GetMetaData(NAME_MVVMBindToDestination) : ConversionFunction.GetNode()->GetMetaData(NAME_MVVMBindToDestination)).IsEmpty())
			{
				continue;
			}

			// SetSourceToDestinationConversionFunction tests a function's return type against the setter as the generated class has
			// it, which a Blueprint setter changed since the last compile doesn't match yet; this tests it against the skeleton's.
			if (ConversionFunction.IsFunction() && !UE::MVVM::BindingHelper::ArePropertiesCompatible(UE::MVVM::BindingHelper::GetReturnProperty(ConversionFunction.GetFunction()), DestinationValueProperty))
			{
				continue;
			}

			// Another conversion function of that name (e.g. in another allowed class) may still take the source.
			const TOptional<FMVVMBlueprintPinId> SourceArgumentPin = FindSourceArgumentPin(MVVMEditorSubsystem, WidgetBlueprint, ConversionFunction, SourceProperty);
			if (!SourceArgumentPin.IsSet())
			{
				continue;
			}

			const FMVVMBlueprintFunctionReference FunctionReference = ConversionFunction.IsFunction()
				? FMVVMBlueprintFunctionReference(WidgetBlueprint, ConversionFunction.GetFunction())
				: FMVVMBlueprintFunctionReference(ConversionFunction.GetNode());
			MVVMEditorSubsystem.SetSourceToDestinationConversionFunction(WidgetBlueprint, Binding, FunctionReference);

			// It validates a function's return type against the destination and, when it rejects it, assigns nothing and removes the
			// conversion an earlier candidate left.
			const UMVVMBlueprintViewConversionFunction* AssignedConversionFunction = Binding.Conversion.GetConversionFunction(true);
			if (AssignedConversionFunction == nullptr || AssignedConversionFunction->GetConversionFunction() != FunctionReference)
			{
				continue;
			}

			// That validation covers a function's return type but not a node's result. An async node calls the setter in its own
			// graph, which CreateSetterGraph links without checking the connection; another node's result reaches the setter after
			// a runtime check(ArePropertiesCompatible).
			if (ConversionFunction.IsNode())
			{
				if (!ResolveEndpoints(SourceProperty, DestinationValueProperty, bIsSetterDestination))
				{
					return false;
				}
				const UEdGraphPin* ResultPin = UE::MVVM::ConversionFunctionHelper::FindOutputPin(AssignedConversionFunction->GetWrapperNode());
				const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
				FEdGraphPinType DestinationPinType;
				const bool bResultFits = ResultPin != nullptr && (AssignedConversionFunction->IsUbergraphPage()
					? !ResultPin->LinkedTo.IsEmpty()
					: Schema->ConvertPropertyToPinType(DestinationValueProperty, DestinationPinType) && Schema->ArePinTypesCompatible(ResultPin->PinType, DestinationPinType, WidgetBlueprint->SkeletonGeneratedClass));
				if (!bResultFits)
				{
					continue;
				}
			}

			// UMVVMBlueprintViewConversionFunction::SetGraphPin checks that the pin exists.
			if (MVVMEditorSubsystem.GetConversionFunctionArgumentPin(WidgetBlueprint, Binding, SourceArgumentPin.GetValue(), true) == nullptr)
			{
				continue;
			}
			MVVMEditorSubsystem.SetPathForConversionFunctionArgument(WidgetBlueprint, Binding, SourceArgumentPin.GetValue(), SourcePath, true);

			// The editor saves the path before it connects it (through an autocast node when the input needs one). For a node it
			// picks the input ignoring array shape, so an array source can be given a scalar input that the graph then refuses to
			// connect. The search ends here either way: setting the path regenerates the skeleton class
			// (MarkBlueprintAsStructurallyModified), which frees DestinationValueProperty and SourceProperty when they come from it
			// (e.g. a setter function or a variable of the widget blueprint).
			return MVVMEditorSubsystem.GetPathForConversionFunctionArgument(WidgetBlueprint, Binding, SourceArgumentPin.GetValue(), true).IsValid();
		}
		return false;
	}
}

FGuid UMVVMToolset::CreateViewBinding(UWidgetBlueprint* WidgetBlueprint, const FString& SourcePropertyPath, const FString& DestinationPropertyPath, UObject* SourceContext, UObject* DestinationContext, FName ConversionName)
{
	FString Error;

	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to create view binding. Invalid widget blueprint."));
		return FGuid();
	}

	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("CreateViewBinding: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));
		return FGuid();
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create binding. UMVVMEditorSubsystem not loaded.")));
		return FGuid();
	}

	if (!NormalizeViewModelContext(SourceContext, TEXT("CreateViewBinding")) || !NormalizeViewModelContext(DestinationContext, TEXT("CreateViewBinding")))
	{
		return FGuid();
	}

	if (!EnsureViewModelCompiled(SourceContext, TEXT("CreateViewBinding")) || !EnsureViewModelCompiled(DestinationContext, TEXT("CreateViewBinding")))
	{
		return FGuid();
	}

	if (!EnsureViewForViewModelContexts(WidgetBlueprint, SourceContext, DestinationContext))
	{
		return FGuid();
	}

	const FMVVMBlueprintPropertyPath SourcePath = MVVMEditorSubsystem->ResolvePropertyPath(WidgetBlueprint, SourceContext, SourcePropertyPath, Error);
	if(!SourcePath.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create view binding. Invalid SourcePropertyPath. Reason: %s. If the field only exists on a subclass of an intermediate object's declared type, bind to that object and cast in a Pure Const conversion function on the WidgetBlueprint."), *Error));
		return FGuid();
	}

	const FMVVMBlueprintPropertyPath DestinationPath = MVVMEditorSubsystem->ResolvePropertyPath(WidgetBlueprint, DestinationContext, DestinationPropertyPath, Error);
	if(!DestinationPath.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create view binding. Invalid DestinationPropertyPath. Reason: %s"), *Error));
		return FGuid();
	}

	const TValueOrError<void, FString> SourceCheck = ValidateBindingFieldPath(WidgetBlueprint, SourcePath, EFieldPathUsage::Read);
	if (SourceCheck.HasError())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create view binding. SourcePropertyPath '%s' can't be used as a binding source: %s"), *SourcePropertyPath, *SourceCheck.GetError()));
		return FGuid();
	}

	const TValueOrError<void, FString> DestinationCheck = ValidateBindingFieldPath(WidgetBlueprint, DestinationPath, EFieldPathUsage::Write);
	if (DestinationCheck.HasError())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create view binding. DestinationPropertyPath '%s' can't be used as a binding destination: %s"), *DestinationPropertyPath, *DestinationCheck.GetError()));
		return FGuid();
	}

	// The fields are resolved on each call: editing the binding can regenerate the skeleton class and free the ones it had.
	auto GetDirectBindingError = [WidgetBlueprint, &SourcePath, &DestinationPath]() -> FString
	{
		return FindDirectBindingError(WidgetBlueprint, SourcePath, DestinationPath).Get(FString());
	};
	auto RaiseUnknownConversionError = [&ConversionName, &SourcePropertyPath, &DestinationPropertyPath]()
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create view binding. Conversion function '%s' does not exist or can't convert from '%s' to '%s'. See ListConversionFunctions. WidgetBlueprint functions must be Pure and Const, take the source type as input, return the destination type (for a setter, its argument's type), and be compiled first."),
			*ConversionName.ToString(), *SourcePropertyPath, *DestinationPropertyPath));
	};
	auto RaiseTypeMismatchError = [WidgetBlueprint, &SourcePath, &DestinationPath, &SourcePropertyPath, &DestinationPropertyPath](const FString& BindingError)
	{
		// The binding is always created source to destination, so a pair whose types only match the other way (e.g. a UTexture2D
		// destination for a UObject source) can't be created and then switched to OneWayToSource with SetBindingMode.
		const TOptional<FString> ReverseBindingError = FindDirectBindingError(WidgetBlueprint, DestinationPath, SourcePath);
		const bool bReverseMatches = ReverseBindingError.IsSet() && ReverseBindingError.GetValue().IsEmpty();
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create view binding from '%s' to '%s'. %s No conversion function was given or found. Use ListBindingConversionOptions to find one and pass it as ConversionName.%s"),
			*SourcePropertyPath, *DestinationPropertyPath, *BindingError,
			bReverseMatches ? TEXT(" The types do match from the destination to the source: for a binding in that direction, pass DestinationPropertyPath as SourcePropertyPath and SourcePropertyPath as DestinationPropertyPath (with their contexts swapped too).") : TEXT("")));
	};

	// A setter destination gets a conversion function only when one is named, unlike a property destination.
	const TArray<UE::MVVM::FMVVMConstFieldVariant> DestinationFields = DestinationPath.GetCompleteFields(WidgetBlueprint);
	const bool bIsSetterDestination = !DestinationFields.IsEmpty() && DestinationFields.Last().IsFunction();

	// Reject a binding that can't be created before anything is modified: GetWidgetView and AddBinding create the MVVM view
	// on a Widget Blueprint that has none yet, which removing the binding again wouldn't undo. A named conversion to a setter
	// is only checked once TryApplyNamedConversion has tried to assign it.
	if (!ConversionName.IsNone())
	{
		if (!bIsSetterDestination && !CanAutoConvertBinding(*MVVMEditorSubsystem, WidgetBlueprint, SourcePath, DestinationPath, ConversionName))
		{
			RaiseUnknownConversionError();
			return FGuid();
		}
	}
	else if (const FString BindingError = GetDirectBindingError(); !BindingError.IsEmpty()
		&& !CanAutoConvertBinding(*MVVMEditorSubsystem, WidgetBlueprint, SourcePath, DestinationPath, NAME_None))
	{
		RaiseTypeMismatchError(BindingError);
		return FGuid();
	}

	// The subsystem calls below each open their own transaction. Group them so the binding is created with a single
	// undo step, and so a rejected binding (added, then removed again) doesn't leave an undo step that restores it.
	FScopedTransaction Transaction(NSLOCTEXT("MVVMToolset", "CreateViewBinding", "MVVM Create Binding"));

	FMVVMBlueprintViewBinding& NewBinding = MVVMEditorSubsystem->AddBinding(WidgetBlueprint);
	MVVMEditorSubsystem->SetSourcePathForBinding(WidgetBlueprint, NewBinding, SourcePath);
	MVVMEditorSubsystem->SetDestinationPathForBinding(WidgetBlueprint, NewBinding, DestinationPath, true);

	const bool bConverted = !ConversionName.IsNone()
		? TryApplyNamedConversion(*MVVMEditorSubsystem, WidgetBlueprint, NewBinding, ConversionName)
		: (!bIsSetterDestination && MVVMEditorSubsystem->TryAutoConvertBinding(WidgetBlueprint, NewBinding, NAME_None));

	// TryAutoConvertBinding saves the source on the input it picks without checking that the graph connected it (e.g. an array
	// and a node's input of its element type); TryApplyNamedConversion checks that itself.
	const UMVVMBlueprintViewConversionFunction* ForwardConversionFunction = NewBinding.Conversion.GetConversionFunction(true);
	const FMVVMBlueprintPin* SourcePin = ForwardConversionFunction ? ForwardConversionFunction->GetPins().FindByPredicate([&SourcePath](const FMVVMBlueprintPin& Pin) { return Pin.GetPath() == SourcePath; }) : nullptr;
	const bool bSourceConnected = bIsSetterDestination || !ConversionName.IsNone() || (SourcePin != nullptr && MVVMEditorSubsystem->GetPathForConversionFunctionArgument(WidgetBlueprint, NewBinding, SourcePin->GetId(), true).IsValid());
	if ((!bConverted || !bSourceConnected) && !ConversionName.IsNone())
	{
		// Don't leave a binding behind that silently ignores the requested conversion
		MVVMEditorSubsystem->RemoveBinding(WidgetBlueprint, NewBinding);
		RaiseUnknownConversionError();
		return FGuid();
	}

	// Backstop for the type check above, in case the inferred conversion function wasn't assigned after all
	// (SetSourceToDestinationConversionFunction can still reject it). Don't leave a binding behind that only fails at compile time.
	if (NewBinding.Conversion.GetConversionFunction(true) == nullptr)
	{
		if (const FString BindingError = GetDirectBindingError(); !BindingError.IsEmpty())
		{
			MVVMEditorSubsystem->RemoveBinding(WidgetBlueprint, NewBinding);
			RaiseTypeMismatchError(BindingError);
			return FGuid();
		}
	}

	// An async conversion node sets the destination from its own graph, built by CreateSetterGraph. Unlike the native write
	// path, that also needs a struct container in the destination path to be writable. A widget or ViewModel added since
	// the last compile has no variable to resolve the path against yet, so the check waits for the compiler then.
	if (!DestinationFields.IsEmpty() && !DestinationFields[0].IsEmpty())
	{
		for (const bool bSourceToDestination : { true, false })
		{
			const UMVVMBlueprintViewConversionFunction* ConversionFunction = NewBinding.Conversion.GetConversionFunction(bSourceToDestination);
			if (ConversionFunction == nullptr || !ConversionFunction->IsUbergraphPage())
			{
				continue;
			}

			const TValueOrError<void, FText> SetterCheck = UE::MVVM::ConversionFunctionHelper::CanCreateSetterGraph(WidgetBlueprint, DestinationPath);
			if (SetterCheck.HasError())
			{
				MVVMEditorSubsystem->RemoveBinding(WidgetBlueprint, NewBinding);
				UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create view binding. Conversion function '%s' is async and can't set DestinationPropertyPath '%s': %s"),
					*ConversionName.ToString(), *DestinationPropertyPath, *SetterCheck.GetError().ToString()));
				return FGuid();
			}
		}
	}
	return NewBinding.BindingId;
}

FMVVMViewConfig UMVVMToolset::GetWidgetViewConfig(UWidgetBlueprint* WidgetBlueprint)
{
	FMVVMViewConfig OutConfiguration;
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to get View Config. Invalid widget blueprint."));
		return OutConfiguration;
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to get View Config for widget '%s'. UMVVMEditorSubsystem not loaded."), *WidgetBlueprint->GetPathName()));
		return OutConfiguration;
	}

	UMVVMBlueprintView* View = MVVMEditorSubsystem->GetView(WidgetBlueprint);
	if (!IsValid(View))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to get View Config for widget '%s'. No MVVM View on the widget blueprint."), *WidgetBlueprint->GetPathName()));
		return OutConfiguration;
	}

	UMVVMBlueprintViewSettings* ViewSettings = View->GetSettings();
	if (!IsValid(ViewSettings))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to get View Config for widget '%s'. Configuration missing on View."), *WidgetBlueprint->GetPathName()));
		return OutConfiguration;
	}

	OutConfiguration.bInitializeSourcesOnConstruct = ViewSettings->bInitializeSourcesOnConstruct;
	OutConfiguration.bInitializeBindingsOnConstruct = ViewSettings->bInitializeBindingsOnConstruct;
	OutConfiguration.bInitializeEventsOnConstruct = ViewSettings->bInitializeEventsOnConstruct;
	OutConfiguration.bCreateViewWithoutBindings = ViewSettings->bCreateViewWithoutBindings;
	return OutConfiguration;
}

void UMVVMToolset::SetWidgetViewConfig(UWidgetBlueprint* WidgetBlueprint, const FMVVMViewConfig& Configuration)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to set View Config. Invalid widget blueprint."));
		return;
	}

	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("SetWidgetViewConfig: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));
		return;
	}

	UMVVMBlueprintView* View = GetWidgetView(WidgetBlueprint);
	if (!IsValid(View))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to set View Config for widget '%s'. No MVVM View on the widget blueprint."), *WidgetBlueprint->GetPathName()));
		return;
	}

	UMVVMBlueprintViewSettings* ViewSettings = View->GetSettings();
	if (!IsValid(ViewSettings))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to set View Config for widget '%s'. Configuration missing on View."), *WidgetBlueprint->GetPathName()));
		return;
	}

	// Mirror UMVVMBlueprintViewSettings' EditCondition: Bindings cannot auto-init if Sources won't.
	const bool bClampedInitializeBindings = Configuration.bInitializeBindingsOnConstruct && Configuration.bInitializeSourcesOnConstruct;
	if (bClampedInitializeBindings != Configuration.bInitializeBindingsOnConstruct)
	{
		UE_LOGF(LogMVVMToolset, Warning, "SetWidgetViewConfig on '%ls': bInitializeBindingsOnConstruct forced to false because bInitializeSourcesOnConstruct is false.", *WidgetBlueprint->GetPathName());
	}

	WidgetBlueprint->Modify();
	View->Modify();
	ViewSettings->Modify();

	ViewSettings->bInitializeSourcesOnConstruct = Configuration.bInitializeSourcesOnConstruct;
	ViewSettings->bInitializeBindingsOnConstruct = bClampedInitializeBindings;
	ViewSettings->bInitializeEventsOnConstruct = Configuration.bInitializeEventsOnConstruct;
	ViewSettings->bCreateViewWithoutBindings = Configuration.bCreateViewWithoutBindings;

	// Only notify property-change listeners when the UMG Designer is opened to update the detail panel
	if (UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
	{
		if (AssetEditorSubsystem->FindEditorForAsset(WidgetBlueprint, /*bFocusIfOpen=*/false) != nullptr)
		{
			FPropertyChangedEvent ChangedEvent(nullptr, EPropertyChangeType::ValueSet);
			ViewSettings->PostEditChangeProperty(ChangedEvent);
		}
	}

	FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(WidgetBlueprint);
}

TArray<FMVVMViewConversionFunctionDescription> UMVVMToolset::ListConversionFunctions(UWidgetBlueprint* WidgetBlueprint)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to get available conversion functions for widget. Invalid widget blueprint."));
		return TArray<FMVVMViewConversionFunctionDescription>();
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to get available conversion functions for widget %s. UMVVMEditorSubsystem not loaded."), *WidgetBlueprint->GetName()));
		return TArray<FMVVMViewConversionFunctionDescription>();
	}
	
	TArray<FMVVMViewConversionFunctionDescription> Results;
	for (const UE::MVVM::FConversionFunctionValue& ConversionFunction : MVVMEditorSubsystem->GetConversionFunctions(WidgetBlueprint, nullptr, nullptr))
	{
		FMVVMViewConversionFunctionDescription& Description = Results.Emplace_GetRef();
		Description.ConversionFunction = ConversionFunction.GetFunction();
		Description.ConversionNode = ConversionFunction.GetNode();
	}
	return Results;
}

FMVVMBindingConversionResult UMVVMToolset::ListBindingConversionOptions(UWidgetBlueprint* WidgetBlueprint, const FString& SourcePropertyPath, const FString& DestinationPropertyPath, UObject* SourceContext, UObject* DestinationContext)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to list binding conversion options. Invalid widget blueprint."));
		return FMVVMBindingConversionResult();
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to list binding conversion options for widget %s. UMVVMEditorSubsystem not loaded."), *WidgetBlueprint->GetName()));
		return FMVVMBindingConversionResult();
	}

	SourceContext = GetNewestViewModelContext(SourceContext);
	DestinationContext = GetNewestViewModelContext(DestinationContext);

	FString SourceError;
	FString DestinationError;
	const FMVVMBlueprintPropertyPath SourcePath = MVVMEditorSubsystem->ResolvePropertyPath(WidgetBlueprint, SourceContext, SourcePropertyPath, SourceError);
	const FMVVMBlueprintPropertyPath DestinationPath = MVVMEditorSubsystem->ResolvePropertyPath(WidgetBlueprint, DestinationContext, DestinationPropertyPath, DestinationError);

	// An unresolved side isn't a caller mistake -- no script error is raised. ErrorMessage says which side and why, so the
	// result can't be mistaken for two fields that can't be bridged.
	const FConversionField SourceField = ResolveFieldForConversion(WidgetBlueprint, SourcePath, true, TEXT("SourcePropertyPath"), SourcePropertyPath, SourceError);
	const FConversionField DestinationField = ResolveFieldForConversion(WidgetBlueprint, DestinationPath, false, TEXT("DestinationPropertyPath"), DestinationPropertyPath, DestinationError);
	if (SourceField.BindingType == nullptr || DestinationField.BindingType == nullptr)
	{
		TArray<FString> Reasons;
		if (SourceField.BindingType == nullptr)
		{
			Reasons.Add(SourceField.Error);
		}
		if (DestinationField.BindingType == nullptr)
		{
			Reasons.Add(DestinationField.Error);
		}

		FMVVMBindingConversionResult Result;
		Result.ErrorMessage = FString::Join(Reasons, TEXT(" "));
		return Result;
	}
	// The field checks CreateViewBinding runs (project permissions, also on the path with Blueprint getters/setters
	// substituted, and runtime access), so a pair it would reject isn't reported as bindable.
	const TValueOrError<void, FString> SourceCheck = ValidateBindingFieldPath(WidgetBlueprint, SourcePath, EFieldPathUsage::Read);
	const TValueOrError<void, FString> DestinationCheck = ValidateBindingFieldPath(WidgetBlueprint, DestinationPath, EFieldPathUsage::Write);
	if (SourceCheck.HasError() || DestinationCheck.HasError())
	{
		TArray<FString> Reasons;
		if (SourceCheck.HasError())
		{
			Reasons.Add(FString::Printf(TEXT("SourcePropertyPath '%s' can't be used as a binding source: %s"), *SourcePropertyPath, *SourceCheck.GetError()));
		}
		if (DestinationCheck.HasError())
		{
			Reasons.Add(FString::Printf(TEXT("DestinationPropertyPath '%s' can't be used as a binding destination: %s"), *DestinationPropertyPath, *DestinationCheck.GetError()));
		}

		FMVVMBindingConversionResult Result;
		Result.ErrorMessage = FString::Join(Reasons, TEXT(" "));
		return Result;
	}

	const FProperty* SourceProperty = SourceField.BindingType;
	const FProperty* DestinationProperty = DestinationField.BindingType;

	FMVVMBindingConversionResult Result;

	// Same type check the compiler applies to a binding without a conversion function, so a setter whose argument
	// matches the source (e.g. CheckBox.SetIsChecked from a bool) is directly compatible.
	Result.bDirectlyCompatible = UE::MVVM::BindingHelper::ArePropertiesCompatible(SourceProperty, DestinationProperty);

	// CreateViewBinding applies conversion functions through TryAutoConvertBinding, which only converts between two
	// property-backed fields. Listing options for a function-backed field would point at bindings it can't create.
	if (SourceField.bIsFunction || DestinationField.bIsFunction)
	{
		if (!Result.bDirectlyCompatible)
		{
			TArray<FString> Reasons;
			if (SourceField.bIsFunction)
			{
				Reasons.Add(FString::Printf(TEXT("SourcePropertyPath '%s' is a function-backed field returning %s; CreateViewBinding can't apply a conversion function to it, so the destination must take a compatible type."),
					*SourcePropertyPath, *GetFullCPPTypeName(SourceProperty)));
			}
			if (DestinationField.bIsFunction)
			{
				Reasons.Add(FString::Printf(TEXT("DestinationPropertyPath '%s' is a function-backed field taking %s; CreateViewBinding can't apply a conversion function to it, so the source must have a compatible type."),
					*DestinationPropertyPath, *GetFullCPPTypeName(DestinationProperty)));
			}
			Result.ErrorMessage = FString::Join(Reasons, TEXT(" "));
		}
		return Result;
	}

	// bDirectlyCompatible and ConversionOptions are always both computed independently of each other.

	// The conversions CreateViewBinding can apply by name (TryApplyNamedConversion): those returning the destination's type with an
	// input that takes the source as the editor connects it, autocasts included. GetConversionFunctions given the source would test
	// it with the MVVM runtime compatibility check only, which drops float-taking functions for an int source and lists
	// Conv_DoubleToText for it only through its int MinimumIntegralDigits option.
	TArray<UE::MVVM::FConversionFunctionValue> ConversionFunctions = MVVMEditorSubsystem->GetConversionFunctions(WidgetBlueprint, nullptr, DestinationProperty);
	TArray<FMVVMBlueprintPinId> SourceArgumentPins;
	SourceArgumentPins.Reserve(ConversionFunctions.Num());
	for (int32 Index = ConversionFunctions.Num() - 1; Index >= 0; --Index)
	{
		const TOptional<FMVVMBlueprintPinId> SourceArgumentPin = FindSourceArgumentPin(*MVVMEditorSubsystem, WidgetBlueprint, ConversionFunctions[Index], SourceProperty);
		if (SourceArgumentPin.IsSet())
		{
			SourceArgumentPins.Insert(SourceArgumentPin.GetValue(), 0);
		}
		else
		{
			ConversionFunctions.RemoveAt(Index);
		}
	}
	Result.AvailableConversionOptionCount = ConversionFunctions.Num();

	// TryApplyNamedConversion takes the first conversion of a name (another allowed library can have one too).
	TMap<FName, int32> FirstConversionFunctionIndexByName;
	FirstConversionFunctionIndexByName.Reserve(ConversionFunctions.Num());
	for (int32 Index = 0; Index < ConversionFunctions.Num(); ++Index)
	{
		FirstConversionFunctionIndexByName.FindOrAdd(ConversionFunctions[Index].GetFName(), Index);
	}

	Result.ConversionOptions.Reserve(ConversionFunctions.Num());
	for (const UE::MVVM::FConversionFunctionValue& ConversionFunction : ConversionFunctions)
	{
		FMVVMConversionOptionDescription& Description = Result.ConversionOptions.Emplace_GetRef();
		Description.Name = ConversionFunction.GetName();
		Description.DisplayName = ConversionFunction.GetDisplayName().ToString();
		Description.Tooltip = ConversionFunction.GetTooltip().ToString();
		Description.FunctionCategory = ConversionFunction.GetCategory().ToString();
		Description.bIsFunction = ConversionFunction.IsFunction();

		// Node-backed options (bIsFunction == false) have no FProperty-based pin type; left empty
		// deliberately, not a gap.
		if (Description.bIsFunction)
		{
			// Report the input CreateViewBinding binds the source to for this ConversionName, so the option describes the binding
			// it would make.
			const int32 BoundIndex = FirstConversionFunctionIndexByName.FindChecked(ConversionFunction.GetFName());
			const UE::MVVM::FConversionFunctionValue& BoundConversionFunction = ConversionFunctions[BoundIndex];
			if (BoundConversionFunction.IsFunction())
			{
				const FMVVMBlueprintPinId& SourceArgumentPin = SourceArgumentPins[BoundIndex];
				const TValueOrError<TArray<const FProperty*>, FText> ArgumentsResult = UE::MVVM::BindingHelper::TryGetArgumentsForConversionFunction(BoundConversionFunction.GetFunction());
				if (SourceArgumentPin.GetNames().Num() == 1 && ArgumentsResult.HasValue())
				{
					const FName ArgumentName = SourceArgumentPin.GetNames()[0];
					for (const FProperty* ArgumentProperty : ArgumentsResult.GetValue())
					{
						if (ArgumentProperty->GetFName() == ArgumentName)
						{
							Description.ExpectedArgumentName = ArgumentName.ToString();
							Description.ExpectedArgumentType = GetFullCPPTypeName(ArgumentProperty);
							break;
						}
					}
				}
			}
			if (const FProperty* ReturnProperty = UE::MVVM::BindingHelper::GetReturnProperty(ConversionFunction.GetFunction()))
			{
				Description.ExpectedReturnType = GetFullCPPTypeName(ReturnProperty);
			}
		}
	}

	return Result;
}

TArray<FMVVMViewEventBindingDescription> UMVVMToolset::ListWidgetViewEventBindings(UWidgetBlueprint* WidgetBlueprint)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to list view event bindings for null widget")));
		return TArray<FMVVMViewEventBindingDescription>();
	}

	// A widget without an MVVM view has no view event bindings.
	UMVVMBlueprintView* View = FindWidgetView(WidgetBlueprint);
	if (!IsValid(View))
	{
		return TArray<FMVVMViewEventBindingDescription>();
	}

	TArray<FMVVMViewEventBindingDescription> Results;
	for (UMVVMBlueprintViewEvent* Event : View->GetEvents())
	{
		if (!IsValid(Event))
		{
			continue;
		}

		const FMVVMBlueprintPropertyPath& EventPath = Event->GetEventPath();
		const FMVVMBlueprintPropertyPath& DestinationPath = Event->GetDestinationPath();

		FMVVMViewEventBindingDescription& Description = Results.Emplace_GetRef();
		Description.Event = Event;
		Description.DisplayName = Event->GetDisplayName(true).ToString();
		Description.EventPath = EventPath.ToString(WidgetBlueprint, false, false);
		Description.DestinationPath = DestinationPath.ToString(WidgetBlueprint, false, false);
		Description.EventWidgetName = EventPath.GetWidgetName();
		Description.EventViewModelId = EventPath.GetViewModelId();
		Description.bEnabled = Event->bEnabled;
		for (const FMVVMBlueprintPin& Pin : Event->GetPins())
		{
			// A split struct pin carries no value of its own; its inputs are the sub-pins that follow it.
			if (Pin.IsSplit())
			{
				continue;
			}

			FMVVMViewBindingSource& Source = Description.Arguments.Emplace_GetRef();
			Source.ArgumentName = Pin.GetId().ToString();
			Source.bIsOrphaned = Pin.GetStatus() == EMVVMBlueprintPinStatus::Orphaned;
			if (Pin.UsedPathAsValue())
			{
				Source.Path = Pin.GetPath().ToString(WidgetBlueprint, false, false);
			}
			else
			{
				// Unbound pin: report its literal default value instead of a property path.
				Source.Path = Pin.GetValueAsString(WidgetBlueprint->SkeletonGeneratedClass);
				Source.bIsLiteralValue = true;
			}
		}
	}

	return Results;
}

UMVVMBlueprintViewEvent* UMVVMToolset::CreateViewEventBinding(UWidgetBlueprint* WidgetBlueprint, const FString& EventPropertyPath, const FString& DestinationPropertyPath, UObject* EventContext, UObject* DestinationContext)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to get Create view binding for null widget")));
		return nullptr;
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create binding. UMVVMEditorSubsystem not loaded.")));
		return nullptr;
	}

	// Validate both contexts before compiling either, so a failing call doesn't recompile the event ViewModel.
	if (!NormalizeViewModelContext(EventContext, TEXT("CreateViewEventBinding")) || !NormalizeViewModelContext(DestinationContext, TEXT("CreateViewEventBinding")))
	{
		return nullptr;
	}

	if (!EnsureViewModelCompiled(EventContext, TEXT("CreateViewEventBinding")) || !EnsureViewModelCompiled(DestinationContext, TEXT("CreateViewEventBinding")))
	{
		return nullptr;
	}

	if (!EnsureViewForViewModelContexts(WidgetBlueprint, EventContext, DestinationContext))
	{
		return nullptr;
	}

	FString Error;
	const FMVVMBlueprintPropertyPath EventPath = MVVMEditorSubsystem->ResolvePropertyPath(WidgetBlueprint, EventContext, EventPropertyPath, Error);
	if(!EventPath.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create view binding. %s"), *Error));
		return nullptr;
	}

	const FMVVMBlueprintPropertyPath DestinationPath = MVVMEditorSubsystem->ResolvePropertyPath(WidgetBlueprint, DestinationContext, DestinationPropertyPath, Error);
	if(!DestinationPath.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create view binding. %s"), *Error));
		return nullptr;
	}

	const TValueOrError<void, FString> EventCheck = ValidateBindingFieldPath(WidgetBlueprint, EventPath, EFieldPathUsage::Read);
	if (EventCheck.HasError())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create view event binding. EventPropertyPath '%s' can't be used as an event: %s"), *EventPropertyPath, *EventCheck.GetError()));
		return nullptr;
	}

	const TValueOrError<void, FString> DestinationCheck = ValidateBindingFieldPath(WidgetBlueprint, DestinationPath, EFieldPathUsage::EventCall);
	if (DestinationCheck.HasError())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to create view event binding. DestinationPropertyPath '%s' can't be called by an event: %s"), *DestinationPropertyPath, *DestinationCheck.GetError()));
		return nullptr;
	}

	UMVVMBlueprintViewEvent* Event = MVVMEditorSubsystem->AddEvent(WidgetBlueprint);
	if (!IsValid(Event))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add event binding to widget blueprint.")));
		return nullptr;
	}

	Event->SetEventPath(EventPath);
	Event->SetDestinationPath(DestinationPath);
	return Event;
}

TArray<FString> UMVVMToolset::ListWidgetViewEvents(UWidgetBlueprint* WidgetBlueprint)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to get available view events for null widget")));
		return TArray<FString>();
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to get available view events for widget %s. UMVVMEditorSubsystem not loaded."), *WidgetBlueprint->GetName()));
		return TArray<FString>();
	}

	if (!IsValid(WidgetBlueprint->WidgetTree))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to get available view events for invalid widget.")));
		return TArray<FString>();
	}

	TArray<FString> OutEventProperties;

	{
		const UClass* RootClass = WidgetBlueprint->GeneratedClass ? WidgetBlueprint->GeneratedClass : WidgetBlueprint->SkeletonGeneratedClass;
		TArray<const FProperty*> Chain;
		TArray<TArray<const FProperty*>> AllChains;
		BuildPropertyChains_Recursive(RootClass, Chain, AllChains);

		for (const TArray<const FProperty*>& WidgetChain : AllChains)
		{
			FMVVMBlueprintPropertyPath BlueprintPropertyPath;
			BlueprintPropertyPath.SetSelfContext();
			for (const FProperty* Prop : WidgetChain)
			{
				BlueprintPropertyPath.AppendPropertyPath(WidgetBlueprint, UE::MVVM::FMVVMConstFieldVariant(Prop));
			}
			if (UMVVMBlueprintViewEvent::Supports(WidgetBlueprint, BlueprintPropertyPath))
			{
				OutEventProperties.Add(BlueprintPropertyPath.ToString(WidgetBlueprint, false, false));
			}
		}
	}

	WidgetBlueprint->WidgetTree->ForEachWidget([WidgetBlueprint, &OutEventProperties](UWidget* Widget)
	{
		if (!Widget)
		{
			return;
		}

		TArray<const FProperty*> Chain;
		TArray<TArray<const FProperty*>> AllChains;
		BuildPropertyChains_Recursive(Widget->GetClass(), Chain, AllChains);

		for (const TArray<const FProperty*>& WidgetChain : AllChains)
		{
			FMVVMBlueprintPropertyPath BlueprintPropertyPath;
			BlueprintPropertyPath.SetWidgetName(Widget->GetFName());
			for (const FProperty* Prop : WidgetChain)
			{
				BlueprintPropertyPath.AppendPropertyPath(WidgetBlueprint, UE::MVVM::FMVVMConstFieldVariant(Prop));
			}
			if (UMVVMBlueprintViewEvent::Supports(WidgetBlueprint, BlueprintPropertyPath))
			{
				OutEventProperties.Add(BlueprintPropertyPath.ToString(WidgetBlueprint, false, false));
			}
		}
	});


	// Add view model events
	UMVVMBlueprintView* View = GetWidgetView(WidgetBlueprint);
	if (!IsValid(View))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to set list ViewModels used by widget '%s'. Invalid MVVM View."), *GetPathNameSafe(WidgetBlueprint)));
		return TArray<FString>();

	}

	// Events of ViewModels inherited from a parent Widget Blueprint can be bound by this blueprint too.
	TArray<FMVVMBlueprintViewModelContext> ViewModelContexts(View->GetViewModels());
	ViewModelContexts.Append(View->GetInheritedViewModels());

	for (const FMVVMBlueprintViewModelContext& ViewModelContext : ViewModelContexts)
	{
		if (UClass* Class = ViewModelContext.GetViewModelClass())
		{
			TArray<const FProperty*> Chain;
			TArray<TArray<const FProperty*>> AllChains;
			BuildPropertyChains_Recursive(Class, Chain, AllChains);

			for (const TArray<const FProperty*>& WidgetChain : AllChains)
			{
				FMVVMBlueprintPropertyPath BlueprintPropertyPath;
				BlueprintPropertyPath.SetViewModelId(ViewModelContext.GetViewModelId());
				for (const FProperty* Prop : WidgetChain)
				{
					BlueprintPropertyPath.AppendPropertyPath(WidgetBlueprint, UE::MVVM::FMVVMConstFieldVariant(Prop));
				}
				if (UMVVMBlueprintViewEvent::Supports(WidgetBlueprint, BlueprintPropertyPath))
				{
					OutEventProperties.Add(BlueprintPropertyPath.ToString(WidgetBlueprint, false, false));
				}
			}
		}
	}

	return OutEventProperties;
}

void UMVVMToolset::SetEventBindingArgumentLiteral(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewEvent* Event, const FString& ArgumentName, const FString& Value)
{
	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(
			TEXT("SetEventBindingArgumentLiteral: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));

		return;
	}

	const TCHAR* FailurePrefix = TEXT("Failed to set event binding argument");

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. UMVVMEditorSubsystem not loaded."), FailurePrefix, *ArgumentName));

		return;
	}

	FText Error;
	if (!MVVMEditorSubsystem->SetEventArgumentLiteral(WidgetBlueprint, Event, ArgumentName, Value, Error))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. %s"), FailurePrefix, *ArgumentName, *Error.ToString()));

		return;
	}

	// Only an edit marks the blueprint as modified. A failed compile keeps the edit; the caller reads the errors with CompileWidgetBlueprint.
	if (!WidgetBlueprint->IsUpToDate())
	{
		FKismetEditorUtilities::CompileBlueprint(WidgetBlueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
		if (WidgetBlueprint->Status == BS_Error)
		{
			UE_LOGF(LogMVVMToolset, Warning, "Event binding argument '%ls' was edited, but widget blueprint '%ls' failed to compile. Use CompileWidgetBlueprint to read the errors.", *ArgumentName, *WidgetBlueprint->GetPathName());
		}
	}
}

void UMVVMToolset::SetEventBindingArgumentPath(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewEvent* Event, const FString& ArgumentName, const FString& PropertyPath, UObject* Context)
{
	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("SetEventBindingArgumentPath: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));

		return;
	}

	const TCHAR* FailurePrefix = TEXT("Failed to set the path of event binding argument");

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. UMVVMEditorSubsystem not loaded."), FailurePrefix, *ArgumentName));

		return;
	}

	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. Invalid widget blueprint."), FailurePrefix, *ArgumentName));

		return;
	}

	const UMVVMBlueprintView* View = MVVMEditorSubsystem->GetView(WidgetBlueprint);
	if (View == nullptr || !IsValid(Event) || !View->GetEvents().Contains(Event))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The event is not in the view of the widget blueprint."), FailurePrefix, *ArgumentName));

		return;
	}

	// The same test as UMVVMEditorSubsystem::SetEventArgumentLiteral: the destination's self and execute pins aren't arguments.
	// An event's pins are all on its wrapper node, a split struct pin's members included, so each has a one-name id.
	const FName PinName(*ArgumentName);
	const FMVVMBlueprintPinId PinId(MakeArrayView(&PinName, 1));
	const UEdGraphPin* Pin = Event->GetOrCreateGraphPin(PinId);
	if (Pin == nullptr || Pin->bOrphanedPin || !UE::MVVM::ConversionFunctionHelper::IsInputPin(Pin))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The event has no such input pin."), FailurePrefix, *ArgumentName));

		return;
	}

	// A refused path is undone by setting the previous path again, and the event saves the path the graph connects. A saved path
	// that no longer connects (e.g. after its property changed type) would be saved as empty, so refuse it before any change.
	if (Pin->LinkedTo.IsEmpty() && Event->GetPinPath(PinId).IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The pin's saved path no longer connects (e.g. its property changed type), and this tool couldn't restore it if the path were refused. Set the pin's literal with SetEventBindingArgumentLiteral first, or fix the property."), FailurePrefix, *ArgumentName));

		return;
	}

	// After the check above. If compiling a ViewModel with uncompiled changes breaks the pin's current path (e.g. renames or
	// retypes its property), a refused path can't restore it; the header says to compile changed ViewModels first.
	const FMVVMBlueprintPropertyPath Path = ResolveArgumentPath(*MVVMEditorSubsystem, WidgetBlueprint, Context, PropertyPath, TEXT("SetEventBindingArgumentPath"), FString::Printf(TEXT("%s '%s'."), FailurePrefix, *ArgumentName));
	if (!Path.IsValid())
	{
		return;
	}

	// Without the flag, undo wouldn't restore the event's saved pins.
	Event->SetFlags(RF_Transactional);
	const FMVVMBlueprintPropertyPath PreviousPath = Event->GetPinPath(PinId);
	{
		// One undo step, so undoing a refused path doesn't undo only its restore.
		FScopedTransaction Transaction(NSLOCTEXT("MVVMToolset", "SetEventBindingArgumentPath", "MVVM Set Event Argument Path"));
		MVVMEditorSubsystem->SetEventArgumentPath(Event, PinId, Path);

		// The editor removes the pin's previous path first, and saves an empty path when it can't connect the new one.
		if (!Event->GetPinPath(PinId).IsValid())
		{
			if (PreviousPath.IsValid())
			{
				MVVMEditorSubsystem->SetEventArgumentPath(Event, PinId, PreviousPath);
			}
			else
			{
				// The pin's literal value is still on the graph pin.
				Event->Modify();
				Event->UpdatePinValues();
			}
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The editor couldn't connect '%s' to the pin; check that the property's type fits the pin's type."), FailurePrefix, *ArgumentName, *PropertyPath));

			return;
		}
	}

	// A failed compile keeps the edit; the caller reads the errors with CompileWidgetBlueprint.
	if (!WidgetBlueprint->IsUpToDate())
	{
		FKismetEditorUtilities::CompileBlueprint(WidgetBlueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
		if (WidgetBlueprint->Status == BS_Error)
		{
			UE_LOGF(LogMVVMToolset, Warning, "Event binding argument '%ls' was bound to '%ls', but widget blueprint '%ls' failed to compile. Use CompileWidgetBlueprint to read the errors.", *ArgumentName, *PropertyPath, *WidgetBlueprint->GetPathName());
		}
	}
}

namespace
{
	// The Viewmodel Extensions' entry fields are private, and only the editor's Details customizations set them, as friends
	// (FMVVMPanelWidgetExtensionCustomizationExtender, FMVVMListViewBaseExtensionCustomizationExtender). The tools reach
	// them by name.
	struct FPanelExtensionProperties
	{
		FNameProperty* WidgetName = nullptr;
		FStructProperty* EntryViewModelId = nullptr;
		FClassProperty* EntryWidgetClass = nullptr;
		FObjectProperty* SlotObj = nullptr;

		// False, with the reason in OutError, when the engine renamed or retyped one of them.
		bool Find(FString& OutError)
		{
			const UClass* ExtensionClass = UMVVMBlueprintViewExtension_PanelWidget::StaticClass();
			WidgetName = FindFProperty<FNameProperty>(ExtensionClass, FName("WidgetName"));
			EntryViewModelId = FindFProperty<FStructProperty>(ExtensionClass, FName("EntryViewModelId"));
			EntryWidgetClass = FindFProperty<FClassProperty>(ExtensionClass, FName("EntryWidgetClass"));
			SlotObj = FindFProperty<FObjectProperty>(ExtensionClass, FName("SlotObj"));

			if (!WidgetName || !EntryViewModelId || EntryViewModelId->Struct != TBaseStructure<FGuid>::Get() || !EntryWidgetClass || !SlotObj)
			{
				OutError = FString::Printf(TEXT("%s no longer has the WidgetName, EntryViewModelId, EntryWidgetClass and SlotObj properties the MVVM toolset sets."), *ExtensionClass->GetName());
				return false;
			}
			return true;
		}
	};

	struct FListViewExtensionProperties
	{
		FNameProperty* WidgetName = nullptr;
		FStructProperty* EntryViewModelId = nullptr;

		// False, with the reason in OutError, when the engine renamed or retyped one of them.
		bool Find(FString& OutError)
		{
			const UClass* ExtensionClass = UMVVMBlueprintViewExtension_ListViewBase::StaticClass();
			WidgetName = FindFProperty<FNameProperty>(ExtensionClass, FName("WidgetName"));
			EntryViewModelId = FindFProperty<FStructProperty>(ExtensionClass, FName("EntryViewModelId"));

			if (!WidgetName || !EntryViewModelId || EntryViewModelId->Struct != TBaseStructure<FGuid>::Get())
			{
				OutError = FString::Printf(TEXT("%s no longer has the WidgetName and EntryViewModelId properties the MVVM toolset sets."), *ExtensionClass->GetName());
				return false;
			}
			return true;
		}
	};

	// The MVVM view of the Widget Blueprint that generated WidgetClass, or null when there's none.
	const UMVVMBlueprintView* FindWidgetClassView(const UClass* WidgetClass)
	{
		const UWidgetBlueprint* WidgetBlueprint = Cast<UWidgetBlueprint>(UBlueprint::GetBlueprintFromClass(WidgetClass));
		const UMVVMWidgetBlueprintExtension_View* ViewExtension = WidgetBlueprint
			? UMVVMWidgetBlueprintExtension_View::GetExtension<UMVVMWidgetBlueprintExtension_View>(WidgetBlueprint)
			: nullptr;
		return ViewExtension ? ViewExtension->GetBlueprintView() : nullptr;
	}

	// The entry gets its items through its generated class, so the settings the tools check must match it, as with
	// EnsureViewModelCompiled. False, with the reason in OutError, when the entry Widget Blueprint fails to compile.
	bool EnsureEntryWidgetCompiled(const UClass* EntryWidgetClass, FString& OutError)
	{
		UBlueprint* EntryBlueprint = UBlueprint::GetBlueprintFromClass(EntryWidgetClass);
		if (EntryBlueprint == nullptr || EntryBlueprint->IsUpToDate())
		{
			return true;
		}

		FKismetEditorUtilities::CompileBlueprint(EntryBlueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
		if (EntryBlueprint->Status == BS_Error)
		{
			OutError = FString::Printf(TEXT("Entry Widget Blueprint '%s' failed to compile. Fix its compile errors first."), *EntryBlueprint->GetPathName());
			return false;
		}
		return true;
	}

	// The ViewModel named EntryViewModelName in the entry Widget Blueprint's own view, or null with the reason in OutError.
	// Like the Details panel's Entry Viewmodel picker, this doesn't look at inherited ViewModels.
	const FMVVMBlueprintViewModelContext* FindEntryViewModel(const UClass* EntryWidgetClass, FName EntryViewModelName, FString& OutError)
	{
		const UMVVMBlueprintView* EntryView = FindWidgetClassView(EntryWidgetClass);
		if (EntryView == nullptr)
		{
			OutError = FString::Printf(TEXT("Entry widget class '%s' has no ViewModels."), *GetNameSafe(EntryWidgetClass));
			return nullptr;
		}

		const FMVVMBlueprintViewModelContext* EntryViewModel = EntryView->FindViewModel(EntryViewModelName);
		if (EntryViewModel == nullptr)
		{
			const FString ViewModelNames = FString::JoinBy(EntryView->GetViewModels(), TEXT(", "),
				[](const FMVVMBlueprintViewModelContext& ViewModelContext)
				{
					return ViewModelContext.GetViewModelName().ToString();
				});
			OutError = FString::Printf(TEXT("Entry widget class '%s' has no ViewModel '%s'. Its ViewModels: %s."),
				*GetNameSafe(EntryWidgetClass), *EntryViewModelName.ToString(), ViewModelNames.IsEmpty() ? TEXT("none") : *ViewModelNames);
			return nullptr;
		}

		// The extension hands each item to the entry with UMVVMView::SetViewModel, which refuses a ViewModel the compiler
		// didn't mark settable (FMVVMViewBlueprintCompiler::CompileSources).
		const bool bCanBeSet = EntryViewModel->CreationType == EMVVMBlueprintViewModelContextCreationType::Manual || EntryViewModel->bCreateSetterFunction;
		if (!bCanBeSet)
		{
			OutError = FString::Printf(TEXT("ViewModel '%s' of entry widget class '%s' can't be set at runtime, so the entries wouldn't get their items. Set its Creation Type to Manual, or turn on Create Public Setter."),
				*EntryViewModelName.ToString(), *GetNameSafe(EntryWidgetClass));
			return nullptr;
		}
		return EntryViewModel;
	}

	// The name of the ViewModel with EntryViewModelId in the entry Widget Blueprint's own view; None when there's none.
	FName FindEntryViewModelName(const UClass* EntryWidgetClass, const FGuid& EntryViewModelId)
	{
		const UMVVMBlueprintView* EntryView = FindWidgetClassView(EntryWidgetClass);
		const FMVVMBlueprintViewModelContext* EntryViewModel = EntryView ? EntryView->FindViewModel(EntryViewModelId) : nullptr;
		return EntryViewModel ? EntryViewModel->GetViewModelName() : FName();
	}

	// The widget's extension of ExtensionType, the same lookup as the Details customizations' GetPanelWidgetExtension and
	// GetListBaseViewExtension.
	template <typename ExtensionType>
	ExtensionType* FindWidgetExtension(const UWidgetBlueprint* WidgetBlueprint, FName WidgetName)
	{
		if (const UMVVMWidgetBlueprintExtension_View* ViewExtension = UMVVMWidgetBlueprintExtension_View::GetExtension<UMVVMWidgetBlueprintExtension_View>(WidgetBlueprint))
		{
			for (UMVVMBlueprintViewExtension* Extension : ViewExtension->GetBlueprintExtensionsForWidget(WidgetName))
			{
				if (ExtensionType* TypedExtension = Cast<ExtensionType>(Extension))
				{
					return TypedExtension;
				}
			}
		}
		return nullptr;
	}
}

void UMVVMToolset::AddPanelViewModelExtension(UWidgetBlueprint* WidgetBlueprint, FName PanelWidgetName, UClass* EntryWidgetClass, FName EntryViewModelName)
{
	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("AddPanelViewModelExtension: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));

		return;
	}

	const TCHAR* FailurePrefix = TEXT("Failed to add a Viewmodel Extension to panel");

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. UMVVMEditorSubsystem not loaded."), FailurePrefix, *PanelWidgetName.ToString()));

		return;
	}

	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. Invalid widget blueprint."), FailurePrefix, *PanelWidgetName.ToString()));

		return;
	}

	UWidget* Widget = WidgetBlueprint->WidgetTree ? WidgetBlueprint->WidgetTree->FindWidget(PanelWidgetName) : nullptr;
	if (Widget == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The widget blueprint has no widget with that name."), FailurePrefix, *PanelWidgetName.ToString()));

		return;
	}

	// The same filter that decides whether the Details panel offers "Add Viewmodel Extension".
	UPanelWidget* Panel = Cast<UPanelWidget>(Widget);
	if (Panel == nullptr || !Panel->CanHaveMultipleChildren())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. It is a %s; a Viewmodel Extension needs a panel that can have several children, e.g. a VerticalBox. For a list view, use AddListViewViewModelExtension."), FailurePrefix, *PanelWidgetName.ToString(), *Widget->GetClass()->GetName()));

		return;
	}

	if (!GetDefault<UMVVMDeveloperProjectSettings>()->IsExtensionSupportedForPanelClass(Panel->GetClass()))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The project's MVVM settings don't allow a Viewmodel Extension on a %s."), FailurePrefix, *PanelWidgetName.ToString(), *Panel->GetClass()->GetName()));

		return;
	}

	// The Details panel offers to delete the children instead; a tool never deletes widgets.
	if (Panel->GetChildrenCount() > 0)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. It has %d child widgets, which a Viewmodel Extension replaces. Remove them first."), FailurePrefix, *PanelWidgetName.ToString(), Panel->GetChildrenCount()));

		return;
	}

	if (FindWidgetExtension<UMVVMBlueprintViewExtension_PanelWidget>(WidgetBlueprint, PanelWidgetName) != nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. It already has a Viewmodel Extension; ListWidgetViewModelExtensions describes it."), FailurePrefix, *PanelWidgetName.ToString()));

		return;
	}

	// The skeleton class, or one left over from a recompile, would be a stale entry class.
	const UWidgetBlueprint* EntryWidgetBlueprint = Cast<UWidgetBlueprint>(UBlueprint::GetBlueprintFromClass(EntryWidgetClass));
	UClass* EntryGeneratedClass = EntryWidgetBlueprint ? EntryWidgetBlueprint->GeneratedClass.Get() : nullptr;
	if (EntryGeneratedClass == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. EntryWidgetClass '%s' is not the class of a compiled Widget Blueprint."), FailurePrefix, *PanelWidgetName.ToString(), *GetNameSafe(EntryWidgetClass)));

		return;
	}

	FString Error;
	if (!EnsureEntryWidgetCompiled(EntryGeneratedClass, Error))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. %s"), FailurePrefix, *PanelWidgetName.ToString(), *Error));

		return;
	}

	// CreateWidget refuses these classes, so the panel couldn't create its entries.
	if (EntryGeneratedClass->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. EntryWidgetClass '%s' is abstract or deprecated, so the panel couldn't create entries from it."), FailurePrefix, *PanelWidgetName.ToString(), *EntryGeneratedClass->GetName()));

		return;
	}

	const FMVVMBlueprintViewModelContext* EntryViewModel = FindEntryViewModel(EntryGeneratedClass, EntryViewModelName, Error);
	if (EntryViewModel == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. %s"), FailurePrefix, *PanelWidgetName.ToString(), *Error));

		return;
	}
	const FGuid EntryViewModelId = EntryViewModel->GetViewModelId();

	FPanelExtensionProperties Properties;
	if (!Properties.Find(Error))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. %s"), FailurePrefix, *PanelWidgetName.ToString(), *Error));

		return;
	}

	FScopedTransaction Transaction(NSLOCTEXT("MVVMToolset", "AddPanelViewModelExtension", "MVVM Add Viewmodel Extension"));
	WidgetBlueprint->Modify();
	MVVMEditorSubsystem->RequestView(WidgetBlueprint);
	UMVVMWidgetBlueprintExtension_View* ViewExtension = UMVVMWidgetBlueprintExtension_View::RequestExtension<UMVVMWidgetBlueprintExtension_View>(WidgetBlueprint);

	// As the Details panel: CreatePanelWidgetViewExtensionIfNotExisting, then the Entry Widget Class property, then SetEntryViewModel.
	UMVVMBlueprintViewExtension_PanelWidget* Extension = CastChecked<UMVVMBlueprintViewExtension_PanelWidget>(
		ViewExtension->CreateBlueprintWidgetExtension(UMVVMBlueprintViewExtension_PanelWidget::StaticClass(), PanelWidgetName));
	Extension->Modify();
	Properties.WidgetName->SetPropertyValue_InContainer(Extension, PanelWidgetName);
	Properties.SlotObj->SetObjectPropertyValue_InContainer(Extension, NewObject<UPanelSlot>(Extension, Panel->GetSlotClass(), NAME_None, RF_Transactional));
	Properties.EntryWidgetClass->SetObjectPropertyValue_InContainer(Extension, EntryGeneratedClass);
	*Properties.EntryViewModelId->ContainerPtrToValuePtr<FGuid>(Extension) = EntryViewModelId;

	// The Details panel also refreshes the open designer's preview. An open designer rebuilds it from the extension
	// (OnPreviewContentChanged), and doing it on the asset's own panel would add real children to it.
	FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(WidgetBlueprint);
}

void UMVVMToolset::AddListViewViewModelExtension(UWidgetBlueprint* WidgetBlueprint, FName ListViewWidgetName, FName EntryViewModelName)
{
	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(
			TEXT("AddListViewViewModelExtension: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));

		return;
	}

	const TCHAR* FailurePrefix = TEXT("Failed to add a Viewmodel Extension to list view");

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. UMVVMEditorSubsystem not loaded."), FailurePrefix, *ListViewWidgetName.ToString()));

		return;
	}

	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. Invalid widget blueprint."), FailurePrefix, *ListViewWidgetName.ToString()));

		return;
	}

	UWidget* Widget = WidgetBlueprint->WidgetTree ? WidgetBlueprint->WidgetTree->FindWidget(ListViewWidgetName) : nullptr;
	if (Widget == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The widget blueprint has no widget with that name."), FailurePrefix, *ListViewWidgetName.ToString()));

		return;
	}

	// The same filter that decides whether the Details panel offers "Add Viewmodel Extension" on a list view.
	const UListViewBase* ListView = Cast<UListViewBase>(Widget);
	if (ListView == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. It is a %s, not a list view such as a ListView or a TileView. For a panel, use AddPanelViewModelExtension."), FailurePrefix, *ListViewWidgetName.ToString(), *Widget->GetClass()->GetName()));

		return;
	}

	if (!GetDefault<UMVVMDeveloperProjectSettings>()->IsExtensionSupportedForListViewBaseClass(ListView->GetClass()))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The project's MVVM settings don't allow a Viewmodel Extension on a %s."), FailurePrefix, *ListViewWidgetName.ToString(), *ListView->GetClass()->GetName()));

		return;
	}

	if (FindWidgetExtension<UMVVMBlueprintViewExtension_ListViewBase>(WidgetBlueprint, ListViewWidgetName) != nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. It already has a Viewmodel Extension; ListWidgetViewModelExtensions describes it."), FailurePrefix, *ListViewWidgetName.ToString()));

		return;
	}

	// The extension has no entry class of its own: the Entry Viewmodel picker lists the ViewModels of the list view's Entry Widget Class.
	const TSubclassOf<UUserWidget> EntryWidgetClass = ListView->GetEntryWidgetClass();
	if (EntryWidgetClass.Get() == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The list view has no Entry Widget Class. Set it first."), FailurePrefix, *ListViewWidgetName.ToString()));

		return;
	}

	FString Error;
	if (!EnsureEntryWidgetCompiled(EntryWidgetClass.Get(), Error))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. %s"), FailurePrefix, *ListViewWidgetName.ToString(), *Error));

		return;
	}

	const FMVVMBlueprintViewModelContext* EntryViewModel = FindEntryViewModel(EntryWidgetClass.Get(), EntryViewModelName, Error);
	if (EntryViewModel == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. %s"), FailurePrefix, *ListViewWidgetName.ToString(), *Error));

		return;
	}
	const FGuid EntryViewModelId = EntryViewModel->GetViewModelId();

	FListViewExtensionProperties Properties;
	if (!Properties.Find(Error))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. %s"), FailurePrefix, *ListViewWidgetName.ToString(), *Error));

		return;
	}

	FScopedTransaction Transaction(NSLOCTEXT("MVVMToolset", "AddListViewViewModelExtension", "MVVM Add Viewmodel Extension"));
	WidgetBlueprint->Modify();
	MVVMEditorSubsystem->RequestView(WidgetBlueprint);
	UMVVMWidgetBlueprintExtension_View* ViewExtension = UMVVMWidgetBlueprintExtension_View::RequestExtension<UMVVMWidgetBlueprintExtension_View>(WidgetBlueprint);

	// As the Details panel: CreateListBaseViewExtensionIfNotExisting, then SetEntryViewModel.
	UMVVMBlueprintViewExtension_ListViewBase* Extension = CastChecked<UMVVMBlueprintViewExtension_ListViewBase>(
		ViewExtension->CreateBlueprintWidgetExtension(UMVVMBlueprintViewExtension_ListViewBase::StaticClass(), ListViewWidgetName));
	Extension->Modify();
	Properties.WidgetName->SetPropertyValue_InContainer(Extension, ListViewWidgetName);
	*Properties.EntryViewModelId->ContainerPtrToValuePtr<FGuid>(Extension) = EntryViewModelId;
	FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(WidgetBlueprint);
}

TArray<FMVVMViewModelExtensionDescription> UMVVMToolset::ListWidgetViewModelExtensions(UWidgetBlueprint* WidgetBlueprint)
{
	TArray<FMVVMViewModelExtensionDescription> Descriptions;
	if (!IsValid(WidgetBlueprint) || WidgetBlueprint->WidgetTree == nullptr)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to list Viewmodel Extensions. Invalid widget blueprint."));
		return Descriptions;
	}

	FString Error;
	FPanelExtensionProperties PanelProperties;
	if (!PanelProperties.Find(Error))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to list Viewmodel Extensions of widget blueprint '%s'. %s"), *WidgetBlueprint->GetPathName(), *Error));
		return Descriptions;
	}

	WidgetBlueprint->WidgetTree->ForEachWidget([WidgetBlueprint, &PanelProperties, &Descriptions](UWidget* Widget)
	{
		FMVVMViewModelExtensionDescription Description;
		if (const UMVVMBlueprintViewExtension_PanelWidget* PanelExtension = FindWidgetExtension<UMVVMBlueprintViewExtension_PanelWidget>(WidgetBlueprint, Widget->GetFName()))
		{
			Description.EntryWidgetClass = Cast<UClass>(PanelProperties.EntryWidgetClass->GetObjectPropertyValue_InContainer(PanelExtension));
			Description.EntryViewModelName = FindEntryViewModelName(Description.EntryWidgetClass.Get(), PanelExtension->GetEntryViewModelId());
		}
		else if (const UMVVMBlueprintViewExtension_ListViewBase* ListViewExtension = FindWidgetExtension<UMVVMBlueprintViewExtension_ListViewBase>(WidgetBlueprint, Widget->GetFName()))
		{
			const UListViewBase* ListView = Cast<UListViewBase>(Widget);
			Description.EntryWidgetClass = ListView ? ListView->GetEntryWidgetClass() : nullptr;
			Description.EntryViewModelName = FindEntryViewModelName(Description.EntryWidgetClass.Get(), ListViewExtension->GetEntryViewModelId());
		}
		else
		{
			return;
		}

		Description.WidgetName = Widget->GetFName();
		Description.WidgetClass = Widget->GetClass();
		Descriptions.Add(MoveTemp(Description));
	});
	return Descriptions;
}

UMVVMBlueprintViewCondition* UMVVMToolset::AddViewCondition(UWidgetBlueprint* WidgetBlueprint, const FString& SourcePropertyPath, const FString& DestinationPropertyPath, EMVVMConditionOperation Operation, float Value, UObject* SourceContext, UObject* DestinationContext, float MaxValue)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to add view condition. Invalid widget blueprint."));
		return nullptr;
	}

	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("AddViewCondition: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));
		return nullptr;
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to add view condition. UMVVMEditorSubsystem not loaded."));
		return nullptr;
	}

	if (!NormalizeViewModelContext(SourceContext, TEXT("AddViewCondition")) || !NormalizeViewModelContext(DestinationContext, TEXT("AddViewCondition")))
	{
		return nullptr;
	}

	if (!EnsureViewModelCompiled(SourceContext, TEXT("AddViewCondition")) || !EnsureViewModelCompiled(DestinationContext, TEXT("AddViewCondition")))
	{
		return nullptr;
	}

	if (!EnsureViewForViewModelContexts(WidgetBlueprint, SourceContext, DestinationContext))
	{
		return nullptr;
	}

	FString Error;
	const FMVVMBlueprintPropertyPath SourcePath = MVVMEditorSubsystem->ResolvePropertyPath(WidgetBlueprint, SourceContext, SourcePropertyPath, Error);
	if (!SourcePath.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add view condition. Invalid SourcePropertyPath. Reason: %s"), *Error));
		return nullptr;
	}

	const FMVVMBlueprintPropertyPath DestinationPath = MVVMEditorSubsystem->ResolvePropertyPath(WidgetBlueprint, DestinationContext, DestinationPropertyPath, Error);
	if (!DestinationPath.IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add view condition. Invalid DestinationPropertyPath. Reason: %s"), *Error));
		return nullptr;
	}

	const TArray<UE::MVVM::FMVVMConstFieldVariant> SourceFields = SourcePath.GetCompleteFields(WidgetBlueprint);
	const TValueOrError<void, FString> SourceCheck = ValidateBindingFieldPath(WidgetBlueprint, SourcePath, EFieldPathUsage::Read);
	if (SourceCheck.HasError())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add view condition. SourcePropertyPath '%s' can't be used as a condition source: %s"), *SourcePropertyPath, *SourceCheck.GetError()));
		return nullptr;
	}

	const TValueOrError<void, FString> DestinationCheck = ValidateBindingFieldPath(WidgetBlueprint, DestinationPath, EFieldPathUsage::EventCall);
	if (DestinationCheck.HasError())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add view condition. DestinationPropertyPath '%s' can't be used as a condition destination: %s"), *DestinationPropertyPath, *DestinationCheck.GetError()));
		return nullptr;
	}

	// The compiler leaves a source of any other type unlinked without an error, and the condition then compares against 0.
	const FProperty* SourceProperty = nullptr;
	if (!SourceFields.IsEmpty())
	{
		const TValueOrError<const FProperty*, FText> SourceType = UE::MVVM::BindingHelper::TryGetPropertyTypeForSourceBinding(SourceFields.Last());
		SourceProperty = SourceType.HasValue() ? SourceType.GetValue() : nullptr;
	}
	if (!IsSupportedConditionSourceType(SourceProperty))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to add view condition. Source '%s' is of type '%s'. Supported source types: bool, uint8 (not an enum), int32, int64, float and double."),
			*SourcePropertyPath, SourceProperty != nullptr ? *GetFullCPPTypeName(SourceProperty) : TEXT("unknown")));
		return nullptr;
	}

	UMVVMBlueprintViewCondition* Condition = nullptr;
	{
		// The subsystem calls below each open their own transaction. Group them so the condition is added with a single undo step.
		FScopedTransaction Transaction(NSLOCTEXT("MVVMToolset", "AddViewCondition", "MVVM Add Condition"));

		Condition = MVVMEditorSubsystem->AddCondition(WidgetBlueprint);
		if (Condition == nullptr)
		{
			UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to add view condition. Condition bindings are not allowed in this project (MVVM developer setting bAllowConditionBinding)."));
			return nullptr;
		}

		// Source before destination: once the destination is set, setting the source recompiles the skeleton while the
		// source path is still empty, which logs "The condition path is invalid.".
		MVVMEditorSubsystem->SetConditionPath(Condition, SourcePath, false);
		MVVMEditorSubsystem->SetConditionDestinationPath(Condition, DestinationPath);
		MVVMEditorSubsystem->SetConditionOperation(Condition, Operation);
		MVVMEditorSubsystem->SetConditionOperationValue(Condition, Value);
		MVVMEditorSubsystem->SetConditionOperationMaxValue(Condition, MaxValue);
	}

	// Fills the condition's compilation messages that ListViewConditions reports.
	FKismetEditorUtilities::CompileBlueprint(WidgetBlueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
	return Condition;
}

TArray<FMVVMViewConditionDescription> UMVVMToolset::ListViewConditions(UWidgetBlueprint* WidgetBlueprint)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to list view conditions. Invalid widget blueprint."));
		return TArray<FMVVMViewConditionDescription>();
	}

	const UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to list view conditions for widget '%s'. UMVVMEditorSubsystem not loaded."), *WidgetBlueprint->GetPathName()));
		return TArray<FMVVMViewConditionDescription>();
	}

	// GetView, not GetWidgetView: listing must not create a View.
	const UMVVMBlueprintView* View = MVVMEditorSubsystem->GetView(WidgetBlueprint);
	if (View == nullptr)
	{
		return TArray<FMVVMViewConditionDescription>();
	}

	TArray<FMVVMViewConditionDescription> Results;
	for (UMVVMBlueprintViewCondition* Condition : View->GetConditions())
	{
		if (!IsValid(Condition))
		{
			continue;
		}

		FMVVMViewConditionDescription& Description = Results.Emplace_GetRef();
		Description.Condition = Condition;
		Description.SourcePath = Condition->GetConditionPath().ToString(WidgetBlueprint, false, false);
		Description.DestinationPath = Condition->GetDestinationPath().ToString(WidgetBlueprint, false, false);
		Description.Operation = Condition->GetOperation();
		Description.Value = Condition->GetOperationValue();
		Description.MaxValue = Condition->GetOperationMaxValue();
		for (const FMVVMBlueprintPin& Pin : Condition->GetPins())
		{
			// A split struct pin carries no value of its own; its inputs are the sub-pins that follow it.
			if (Pin.IsSplit())
			{
				continue;
			}

			FMVVMViewBindingSource& Source = Description.Arguments.Emplace_GetRef();
			Source.ArgumentName = Pin.GetId().ToString();
			if (Pin.UsedPathAsValue())
			{
				Source.Path = Pin.GetPath().ToString(WidgetBlueprint, false, false);
			}
			else
			{
				Source.Path = Pin.GetValueAsString(WidgetBlueprint->SkeletonGeneratedClass);
				Source.bIsLiteralValue = true;
			}
		}

		// The compiler appends a condition's messages on every compile without clearing them first.
		for (const FText& Message : Condition->GetCompilationMessages(UMVVMBlueprintViewCondition::EMessageType::Error))
		{
			Description.CompileErrors.AddUnique(Message.ToString());
		}
		for (const FText& Message : Condition->GetCompilationMessages(UMVVMBlueprintViewCondition::EMessageType::Warning))
		{
			Description.CompileWarnings.AddUnique(Message.ToString());
		}
	}

	return Results;
}

bool UMVVMToolset::SetViewConditionOperation(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewCondition* Condition, EMVVMConditionOperation Operation, float Value, float MaxValue)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to set view condition operation. Invalid widget blueprint."));
		return false;
	}

	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("SetViewConditionOperation: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));
		return false;
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to set view condition operation. UMVVMEditorSubsystem not loaded."));
		return false;
	}

	const UMVVMBlueprintView* View = MVVMEditorSubsystem->GetView(WidgetBlueprint);
	if (View == nullptr || !View->GetConditions().Contains(Condition))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to set view condition operation. Condition '%s' is not in the MVVM View of widget '%s'."), *GetPathNameSafe(Condition), *WidgetBlueprint->GetPathName()));
		return false;
	}

	{
		FScopedTransaction Transaction(NSLOCTEXT("MVVMToolset", "SetViewConditionOperation", "MVVM Set Condition Operation"));
		MVVMEditorSubsystem->SetConditionOperation(Condition, Operation);
		MVVMEditorSubsystem->SetConditionOperationValue(Condition, Value);
		MVVMEditorSubsystem->SetConditionOperationMaxValue(Condition, MaxValue);
	}

	FKismetEditorUtilities::CompileBlueprint(WidgetBlueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
	return true;
}

void UMVVMToolset::SetViewConditionArgumentLiteral(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewCondition* Condition, const FString& ArgumentName, const FString& Value)
{
	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("SetViewConditionArgumentLiteral: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));

		return;
	}

	const TCHAR* FailurePrefix = TEXT("Failed to set view condition argument");

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. UMVVMEditorSubsystem not loaded."), FailurePrefix, *ArgumentName));

		return;
	}

	FText Error;
	if (!MVVMEditorSubsystem->SetConditionArgumentLiteral(WidgetBlueprint, Condition, ArgumentName, Value, Error))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. %s"), FailurePrefix, *ArgumentName, *Error.ToString()));

		return;
	}

	// Only an edit marks the blueprint as modified. A failed compile keeps the edit; the caller reads the errors with CompileWidgetBlueprint.
	if (!WidgetBlueprint->IsUpToDate())
	{
		FKismetEditorUtilities::CompileBlueprint(WidgetBlueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
		if (WidgetBlueprint->Status == BS_Error)
		{
			UE_LOGF(LogMVVMToolset, Warning, "View condition argument '%ls' was edited, but widget blueprint '%ls' failed to compile. Use CompileWidgetBlueprint to read the errors.", *ArgumentName, *WidgetBlueprint->GetPathName());
		}
	}
}

void UMVVMToolset::SetViewConditionArgumentPath(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewCondition* Condition, const FString& ArgumentName, const FString& PropertyPath, UObject* Context)
{
	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("SetViewConditionArgumentPath: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));

		return;
	}

	const TCHAR* FailurePrefix = TEXT("Failed to set the path of view condition argument");

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. UMVVMEditorSubsystem not loaded."), FailurePrefix, *ArgumentName));

		return;
	}

	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. Invalid widget blueprint."), FailurePrefix, *ArgumentName));

		return;
	}

	const UMVVMBlueprintView* View = MVVMEditorSubsystem->GetView(WidgetBlueprint);
	if (View == nullptr || !IsValid(Condition) || !View->GetConditions().Contains(Condition))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The condition is not in the view of the widget blueprint."), FailurePrefix, *ArgumentName));

		return;
	}

	// The same test as UMVVMEditorSubsystem::SetConditionArgumentLiteral: the destination's self and execute pins aren't arguments.
	const FName PinName(*ArgumentName);
	const FMVVMBlueprintPinId PinId(MakeArrayView(&PinName, 1));
	const UEdGraphPin* Pin = Condition->GetOrCreateGraphPin(PinId);
	if (Pin == nullptr || Pin->bOrphanedPin || !UE::MVVM::ConversionFunctionHelper::IsInputPin(Pin))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The condition has no such input pin."), FailurePrefix, *ArgumentName));

		return;
	}

	// A refused path is undone by setting the previous path again, and the condition saves the path the graph connects. A saved
	// path that no longer connects (e.g. after its property changed type) would be saved as empty, so refuse it before any change.
	if (Pin->LinkedTo.IsEmpty() && Condition->GetPinPath(PinId).IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The pin's saved path no longer connects (e.g. its property changed type), and this tool couldn't restore it if the path were refused. Remove it with ClearViewConditionArgumentPath first, or fix the property."), FailurePrefix, *ArgumentName));

		return;
	}

	// After the check above. If compiling a ViewModel with uncompiled changes breaks the pin's current path (e.g. renames or
	// retypes its property), a refused path can't restore it; the header says to compile changed ViewModels first.
	const FMVVMBlueprintPropertyPath Path = ResolveArgumentPath(*MVVMEditorSubsystem, WidgetBlueprint, Context, PropertyPath, TEXT("SetViewConditionArgumentPath"), FString::Printf(TEXT("%s '%s'."), FailurePrefix, *ArgumentName));
	if (!Path.IsValid())
	{
		return;
	}

	const FMVVMBlueprintPropertyPath PreviousPath = Condition->GetPinPath(PinId);
	{
		// One undo step, so undoing a refused path doesn't undo only its restore.
		FScopedTransaction Transaction(NSLOCTEXT("MVVMToolset", "SetViewConditionArgumentPath", "MVVM Set Condition Argument Path"));
		MVVMEditorSubsystem->SetConditionArgumentPath(Condition, PinId, Path);

		// The editor removes the pin's previous path first, and saves an empty path when it can't connect the new one.
		if (!Condition->GetPinPath(PinId).IsValid())
		{
			if (PreviousPath.IsValid())
			{
				MVVMEditorSubsystem->SetConditionArgumentPath(Condition, PinId, PreviousPath);
			}
			else
			{
				// The pin's literal value is still on the graph pin.
				Condition->Modify();
				Condition->UpdatePinValues();
			}
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The editor couldn't connect '%s' to the pin; check that the property's type fits the pin's type."), FailurePrefix, *ArgumentName, *PropertyPath));

			return;
		}
	}

	// A failed compile keeps the edit; the caller reads the errors with CompileWidgetBlueprint.
	if (!WidgetBlueprint->IsUpToDate())
	{
		FKismetEditorUtilities::CompileBlueprint(WidgetBlueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
		if (WidgetBlueprint->Status == BS_Error)
		{
			UE_LOGF(LogMVVMToolset, Warning, "View condition argument '%ls' was bound to '%ls', but widget blueprint '%ls' failed to compile. Use CompileWidgetBlueprint to read the errors.", *ArgumentName, *PropertyPath, *WidgetBlueprint->GetPathName());
		}
	}
}

void UMVVMToolset::ClearViewConditionArgumentPath(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewCondition* Condition, const FString& ArgumentName)
{
	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("ClearViewConditionArgumentPath: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));

		return;
	}

	const TCHAR* FailurePrefix = TEXT("Failed to clear the path of view condition argument");

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. UMVVMEditorSubsystem not loaded."), FailurePrefix, *ArgumentName));

		return;
	}

	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. Invalid widget blueprint."), FailurePrefix, *ArgumentName));

		return;
	}

	const UMVVMBlueprintView* View = MVVMEditorSubsystem->GetView(WidgetBlueprint);
	if (View == nullptr || !IsValid(Condition) || !View->GetConditions().Contains(Condition))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The condition is not in the view of the widget blueprint."), FailurePrefix, *ArgumentName));

		return;
	}

	const FName PinName(*ArgumentName);
	const FMVVMBlueprintPinId PinId(MakeArrayView(&PinName, 1));
	const UEdGraphPin* Pin = Condition->GetOrCreateGraphPin(PinId);
	if (Pin == nullptr || Pin->bOrphanedPin || !UE::MVVM::ConversionFunctionHelper::IsInputPin(Pin))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The condition has no such input pin."), FailurePrefix, *ArgumentName));

		return;
	}

	if (Pin->LinkedTo.IsEmpty() && !Condition->GetPinPath(PinId).IsValid())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s '%s'. The pin is not bound to a property path."), FailurePrefix, *ArgumentName));

		return;
	}

	// The same edit as clearing the path in the View Binding panel.
	MVVMEditorSubsystem->SetConditionArgumentPath(Condition, PinId, FMVVMBlueprintPropertyPath());

	// A failed compile keeps the edit; the caller reads the errors with CompileWidgetBlueprint.
	FKismetEditorUtilities::CompileBlueprint(WidgetBlueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
	if (WidgetBlueprint->Status == BS_Error)
	{
		UE_LOGF(LogMVVMToolset, Warning, "View condition argument '%ls' was edited, but widget blueprint '%ls' failed to compile. Use CompileWidgetBlueprint to read the errors.", *ArgumentName, *WidgetBlueprint->GetPathName());
	}
}

void UMVVMToolset::RemoveViewCondition(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewCondition* Condition)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to remove view condition. Invalid widget blueprint."));
		return;
	}

	if (IsRefusedDuringPIE())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("RemoveViewCondition: Not supported during PIE unless UMG.Editor.LiveEditInPIE is on."));
		return;
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to remove view condition. UMVVMEditorSubsystem not loaded."));
		return;
	}

	const UMVVMBlueprintView* View = MVVMEditorSubsystem->GetView(WidgetBlueprint);
	if (View == nullptr || !View->GetConditions().Contains(Condition))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to remove view condition. Condition '%s' is not in the MVVM View of widget '%s'."), *GetPathNameSafe(Condition), *WidgetBlueprint->GetPathName()));
		return;
	}

	MVVMEditorSubsystem->RemoveCondition(WidgetBlueprint, Condition);
	if (View->GetConditions().Contains(Condition))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to remove view condition due to an unknown reason."));
	}
}

bool UMVVMToolset::SetWidgetPreviewActive(UWidgetBlueprint* WidgetBlueprint, bool bActive)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to set preview active. Invalid widget blueprint."));
		return false;
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to set preview active. UMVVMEditorSubsystem not loaded."));
		return false;
	}

	MVVMEditorSubsystem->SetBlueprintPreviewActive(WidgetBlueprint, bActive);
	return MVVMEditorSubsystem->IsBlueprintPreviewActive(WidgetBlueprint) == bActive;
}

bool UMVVMToolset::GetWidgetPreviewActive(UWidgetBlueprint* WidgetBlueprint)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to get preview state. Invalid widget blueprint."));
		return false;
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to get preview state. UMVVMEditorSubsystem not loaded."));
		return false;
	}

	return MVVMEditorSubsystem->IsBlueprintPreviewActive(WidgetBlueprint);
}

FString UMVVMToolset::ReadPreviewWidgetProperty(UWidgetBlueprint* WidgetBlueprint, FName WidgetName, FName PropertyName)
{
	if (!IsValid(WidgetBlueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to read preview property. Invalid widget blueprint."));
		return FString();
	}

	UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
	if (!IsValid(MVVMEditorSubsystem))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("Failed to read preview property. UMVVMEditorSubsystem not loaded."));
		return FString();
	}

	UUserWidget* DesignTimeWidget = MVVMEditorSubsystem->GetDesignTimePreviewWidget(WidgetBlueprint);
	if (!IsValid(DesignTimeWidget))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to read preview property. No design-time preview widget for '%s' - is its designer open?"), *WidgetBlueprint->GetName()));
		return FString();
	}

	UObject* Container = DesignTimeWidget;
	if (!WidgetName.IsNone())
	{
		Container = DesignTimeWidget->GetWidgetFromName(WidgetName);
		if (!IsValid(Container))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to read preview property. Widget '%s' not found on the preview widget."), *WidgetName.ToString()));
			return FString();
		}
	}

	const FProperty* Property = Container->GetClass()->FindPropertyByName(PropertyName);
	if (!Property)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("Failed to read preview property. Property '%s' not found on '%s'."), *PropertyName.ToString(), *Container->GetClass()->GetName()));
		return FString();
	}

	FString Out;
	Property->ExportText_InContainer(0, Out, Container, nullptr, nullptr, PPF_None);
	return Out;
}

namespace
{
	// The subsystem for a tool that edits WidgetBlueprint's view. Raises and returns null during PIE or without the subsystem.
	UMVVMEditorSubsystem* GetSubsystemForEdit(const UWidgetBlueprint* WidgetBlueprint, const TCHAR* ToolName)
	{
		if (!IsValid(WidgetBlueprint))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: Invalid widget blueprint."), ToolName));
			return nullptr;
		}
		if (GEditor->IsPlayingSessionInEditor())
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: Not supported during PIE."), ToolName));
			return nullptr;
		}
		UMVVMEditorSubsystem* MVVMEditorSubsystem = GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>();
		if (!IsValid(MVVMEditorSubsystem))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: UMVVMEditorSubsystem not loaded."), ToolName));
			return nullptr;
		}
		return MVVMEditorSubsystem;
	}

	// The binding BindingID of WidgetBlueprint's view, and in OutSubsystem the subsystem that edits it. Raises and returns null
	// when the tool can't run (see GetSubsystemForEdit) or the binding isn't in the view.
	FMVVMBlueprintViewBinding* FindBindingForEdit(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, const TCHAR* ToolName, UMVVMEditorSubsystem*& OutSubsystem)
	{
		OutSubsystem = GetSubsystemForEdit(WidgetBlueprint, ToolName);
		if (OutSubsystem == nullptr)
		{
			return nullptr;
		}
		UMVVMBlueprintView* View = OutSubsystem->GetView(WidgetBlueprint);
		FMVVMBlueprintViewBinding* Binding = View ? View->GetBinding(BindingID) : nullptr;
		if (Binding == nullptr)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: Invalid BindingId '%s'."), ToolName, *BindingID.ToString()));
		}
		return Binding;
	}

	// The subsystem for a tool that edits Event of WidgetBlueprint's view. Raises and returns null when the tool can't run (see
	// GetSubsystemForEdit) or Event isn't in the view.
	UMVVMEditorSubsystem* GetSubsystemForEventEdit(const UWidgetBlueprint* WidgetBlueprint, const UMVVMBlueprintViewEvent* Event, const TCHAR* ToolName)
	{
		UMVVMEditorSubsystem* MVVMEditorSubsystem = GetSubsystemForEdit(WidgetBlueprint, ToolName);
		if (MVVMEditorSubsystem == nullptr)
		{
			return nullptr;
		}
		const UMVVMBlueprintView* View = MVVMEditorSubsystem->GetView(WidgetBlueprint);
		if (View == nullptr || Event == nullptr || !View->GetEvents().Contains(Event))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: The event is not in the widget blueprint's view. Use ListWidgetViewEventBindings to get it."), ToolName));
			return nullptr;
		}
		return MVVMEditorSubsystem;
	}

	enum class EPinEdit : uint8
	{
		Split,
		Recombine,
		ResetOrphaned,
	};

	const TCHAR* LexToString(EPinEdit Edit)
	{
		switch (Edit)
		{
		case EPinEdit::Split: return TEXT("split (it must be an unsplit struct pin that isn't bound to a path)");
		case EPinEdit::Recombine: return TEXT("recombined (it must be a member of a split struct pin, e.g. 'Pin_X')");
		case EPinEdit::ResetOrphaned: return TEXT("reset (it must be orphaned: an input the function no longer has)");
		}
		return TEXT("");
	}

	// The subsystem's CanResetOrphanedPin also accepts a pin id that names no pin at all.
	bool IsSavedOrphanedPin(TArrayView<const FMVVMBlueprintPin> SavedPins, const FMVVMBlueprintPinId& PinId)
	{
		return SavedPins.ContainsByPredicate([&PinId](const FMVVMBlueprintPin& Pin)
		{
			return Pin.GetId() == PinId && Pin.GetStatus() == EMVVMBlueprintPinStatus::Orphaned;
		});
	}

	// Applies Edit to the pin ArgumentName of a binding's conversion function, then recompiles.
	void EditConversionFunctionArgumentPin(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, const FString& ArgumentName, bool bSourceToDestination, EPinEdit Edit, const TCHAR* ToolName)
	{
		UMVVMEditorSubsystem* MVVMEditorSubsystem = nullptr;
		FMVVMBlueprintViewBinding* Binding = FindBindingForEdit(WidgetBlueprint, BindingID, ToolName, MVVMEditorSubsystem);
		if (Binding == nullptr)
		{
			return;
		}
		if (Binding->Conversion.GetConversionFunction(bSourceToDestination) == nullptr)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: The binding has no conversion function in that direction."), ToolName));
			return;
		}

		const FMVVMBlueprintPinId PinId = MakeArgumentPinId(ArgumentName);
		const bool bCanEdit = PinId.IsValid() && (Edit == EPinEdit::Split ? MVVMEditorSubsystem->CanSplitPin(WidgetBlueprint, *Binding, PinId, bSourceToDestination)
			: Edit == EPinEdit::Recombine ? MVVMEditorSubsystem->CanRecombinePin(WidgetBlueprint, *Binding, PinId, bSourceToDestination)
			: IsSavedOrphanedPin(Binding->Conversion.GetConversionFunction(bSourceToDestination)->GetPins(), PinId) && MVVMEditorSubsystem->CanResetOrphanedPin(WidgetBlueprint, *Binding, PinId, bSourceToDestination));
		if (!bCanEdit)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: Pin '%s' can't be %s. See ListWidgetViewBindings for the pins."), ToolName, *ArgumentName, LexToString(Edit)));
			return;
		}

		switch (Edit)
		{
		case EPinEdit::Split: MVVMEditorSubsystem->SplitPin(WidgetBlueprint, *Binding, PinId, bSourceToDestination); break;
		case EPinEdit::Recombine: MVVMEditorSubsystem->RecombinePin(WidgetBlueprint, *Binding, PinId, bSourceToDestination); break;
		case EPinEdit::ResetOrphaned: MVVMEditorSubsystem->ResetOrphanedPin(WidgetBlueprint, *Binding, PinId, bSourceToDestination); break;
		}
		CompileAfterEdit(WidgetBlueprint, ToolName);
	}

	// Applies Edit to the pin ArgumentName of an event binding, then recompiles.
	void EditEventBindingArgumentPin(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewEvent* Event, const FString& ArgumentName, EPinEdit Edit, const TCHAR* ToolName)
	{
		UMVVMEditorSubsystem* MVVMEditorSubsystem = GetSubsystemForEventEdit(WidgetBlueprint, Event, ToolName);
		if (MVVMEditorSubsystem == nullptr)
		{
			return;
		}

		const FMVVMBlueprintPinId PinId = MakeArgumentPinId(ArgumentName);
		const bool bCanEdit = PinId.IsValid() && (Edit == EPinEdit::Split ? MVVMEditorSubsystem->CanSplitPin(WidgetBlueprint, Event, PinId)
			: Edit == EPinEdit::Recombine ? MVVMEditorSubsystem->CanRecombinePin(WidgetBlueprint, Event, PinId)
			: IsSavedOrphanedPin(Event->GetPins(), PinId) && MVVMEditorSubsystem->CanResetOrphanedPin(WidgetBlueprint, Event, PinId));
		if (!bCanEdit)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: Pin '%s' can't be %s. See ListWidgetViewEventBindings for the pins."), ToolName, *ArgumentName, LexToString(Edit)));
			return;
		}

		switch (Edit)
		{
		case EPinEdit::Split: MVVMEditorSubsystem->SplitPin(WidgetBlueprint, Event, PinId); break;
		case EPinEdit::Recombine: MVVMEditorSubsystem->RecombinePin(WidgetBlueprint, Event, PinId); break;
		case EPinEdit::ResetOrphaned: MVVMEditorSubsystem->ResetOrphanedPin(WidgetBlueprint, Event, PinId); break;
		}
		CompileAfterEdit(WidgetBlueprint, ToolName);
	}
}

FGuid UMVVMToolset::DuplicateWidgetViewBinding(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID)
{
	UMVVMEditorSubsystem* MVVMEditorSubsystem = nullptr;
	const FMVVMBlueprintViewBinding* Binding = FindBindingForEdit(WidgetBlueprint, BindingID, TEXT("DuplicateWidgetViewBinding"), MVVMEditorSubsystem);
	UMVVMBlueprintView* View = MVVMEditorSubsystem ? MVVMEditorSubsystem->GetView(WidgetBlueprint) : nullptr;
	if (Binding == nullptr || View == nullptr)
	{
		return FGuid();
	}

	FGuid NewBindingId;
	{
		// As the editor's Duplicate does.
		const FScopedTransaction Transaction(NSLOCTEXT("MVVMToolset", "DuplicateWidgetViewBinding", "MVVM Duplicate Binding"));
		View->Modify();
		const FMVVMBlueprintViewBinding* NewBinding = View->DuplicateBinding(Binding);
		NewBindingId = NewBinding ? NewBinding->BindingId : FGuid();
	}
	CompileAfterEdit(WidgetBlueprint, TEXT("DuplicateWidgetViewBinding"));
	return NewBindingId;
}

bool UMVVMToolset::SetBindingExecutionMode(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, EMVVMExecutionMode Mode)
{
	UMVVMEditorSubsystem* MVVMEditorSubsystem = nullptr;
	FMVVMBlueprintViewBinding* Binding = FindBindingForEdit(WidgetBlueprint, BindingID, TEXT("SetBindingExecutionMode"), MVVMEditorSubsystem);
	if (Binding == nullptr)
	{
		return false;
	}
	if (!GetDefault<UMVVMDeveloperProjectSettings>()->IsExecutionModeAllowed(Mode))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("SetBindingExecutionMode: Execution mode '%s' isn't allowed by the project's MVVM settings (AllowedExecutionMode)."),
			*StaticEnum<EMVVMExecutionMode>()->GetNameStringByValue(static_cast<int64>(Mode))));
		return false;
	}

	MVVMEditorSubsystem->OverrideExecutionModeForBinding(WidgetBlueprint, *Binding, Mode);
	CompileAfterEdit(WidgetBlueprint, TEXT("SetBindingExecutionMode"));
	return true;
}

bool UMVVMToolset::ResetBindingExecutionMode(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID)
{
	UMVVMEditorSubsystem* MVVMEditorSubsystem = nullptr;
	FMVVMBlueprintViewBinding* Binding = FindBindingForEdit(WidgetBlueprint, BindingID, TEXT("ResetBindingExecutionMode"), MVVMEditorSubsystem);
	if (Binding == nullptr)
	{
		return false;
	}

	MVVMEditorSubsystem->ResetExecutionModeForBinding(WidgetBlueprint, *Binding);
	CompileAfterEdit(WidgetBlueprint, TEXT("ResetBindingExecutionMode"));
	return true;
}

void UMVVMToolset::SplitConversionFunctionArgumentPin(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, const FString& ArgumentName, bool bSourceToDestination)
{
	EditConversionFunctionArgumentPin(WidgetBlueprint, BindingID, ArgumentName, bSourceToDestination, EPinEdit::Split, TEXT("SplitConversionFunctionArgumentPin"));
}

void UMVVMToolset::RecombineConversionFunctionArgumentPin(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, const FString& ArgumentName, bool bSourceToDestination)
{
	EditConversionFunctionArgumentPin(WidgetBlueprint, BindingID, ArgumentName, bSourceToDestination, EPinEdit::Recombine, TEXT("RecombineConversionFunctionArgumentPin"));
}

void UMVVMToolset::ResetOrphanedConversionFunctionArgumentPin(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, const FString& ArgumentName, bool bSourceToDestination)
{
	EditConversionFunctionArgumentPin(WidgetBlueprint, BindingID, ArgumentName, bSourceToDestination, EPinEdit::ResetOrphaned, TEXT("ResetOrphanedConversionFunctionArgumentPin"));
}

void UMVVMToolset::SplitEventBindingArgumentPin(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewEvent* Event, const FString& ArgumentName)
{
	EditEventBindingArgumentPin(WidgetBlueprint, Event, ArgumentName, EPinEdit::Split, TEXT("SplitEventBindingArgumentPin"));
}

void UMVVMToolset::RecombineEventBindingArgumentPin(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewEvent* Event, const FString& ArgumentName)
{
	EditEventBindingArgumentPin(WidgetBlueprint, Event, ArgumentName, EPinEdit::Recombine, TEXT("RecombineEventBindingArgumentPin"));
}

void UMVVMToolset::ResetOrphanedEventBindingArgumentPin(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewEvent* Event, const FString& ArgumentName)
{
	EditEventBindingArgumentPin(WidgetBlueprint, Event, ArgumentName, EPinEdit::ResetOrphaned, TEXT("ResetOrphanedEventBindingArgumentPin"));
}

void UMVVMToolset::RemoveViewEventBinding(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewEvent* Event)
{
	UMVVMEditorSubsystem* MVVMEditorSubsystem = GetSubsystemForEventEdit(WidgetBlueprint, Event, TEXT("RemoveViewEventBinding"));
	if (MVVMEditorSubsystem == nullptr)
	{
		return;
	}

	MVVMEditorSubsystem->RemoveEvent(WidgetBlueprint, Event);
	const UMVVMBlueprintView* View = MVVMEditorSubsystem->GetView(WidgetBlueprint);
	if (View != nullptr && View->GetEvents().Contains(Event))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("RemoveViewEventBinding: Failed to remove the event binding due to an unknown reason."));
		return;
	}
	CompileAfterEdit(WidgetBlueprint, TEXT("RemoveViewEventBinding"));
}

TArray<FString> UMVVMToolset::CompileMVVMBlueprint(UBlueprint* Blueprint)
{
	TArray<FString> Messages;
	if (!IsValid(Blueprint))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("CompileMVVMBlueprint: Invalid blueprint."));
		return Messages;
	}
	if (GEditor->IsPlayingSessionInEditor())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("CompileMVVMBlueprint: Not supported during PIE."));
		return Messages;
	}
	const bool bIsViewModel = Blueprint->ParentClass && Blueprint->ParentClass->IsChildOf(UMVVMViewModelBase::StaticClass());
	if (!Blueprint->IsA<UWidgetBlueprint>() && !bIsViewModel)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("CompileMVVMBlueprint: '%s' is neither a Widget Blueprint nor a ViewModel Blueprint."), *Blueprint->GetPathName()));
		return Messages;
	}

	FCompilerResultsLog Results;
	Results.SetSourcePath(Blueprint->GetPathName());
	Results.bSilentMode = true;
	FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection, &Results);
	for (const TSharedRef<FTokenizedMessage>& Message : Results.Messages)
	{
		const EMessageSeverity::Type Severity = Message->GetSeverity();
		if (Severity == EMessageSeverity::Error || Severity == EMessageSeverity::Warning || Severity == EMessageSeverity::PerformanceWarning)
		{
			Messages.Add(FString::Printf(TEXT("%s: %s"), Severity == EMessageSeverity::Error ? TEXT("Error") : TEXT("Warning"), *Message->ToText().ToString()));
		}
	}
	return Messages;
}
