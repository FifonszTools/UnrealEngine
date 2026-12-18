// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "MVVMBlueprintView.h"
#include "ToolsetRegistry/UToolsetRegistry.h"
#include "Types/MVVMConditionOperation.h"
#include "Types/MVVMConversionFunctionValue.h"
#include "Types/MVVMExecutionMode.h"
#include "Types/MVVMFieldVariant.h"
#include "UObject/UnrealType.h"

#include "MVVMToolset.generated.h"

/* Information about a conversion function. Note, can either be a function or node. */
USTRUCT(BlueprintType)
struct FMVVMViewConversionFunctionDescription
{
	GENERATED_BODY()

	/* If the conversion function is a UFunction, this value will be set */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TObjectPtr<const UFunction> ConversionFunction;

	/* If the conversion function is a UK2Node, this value will be set */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TSubclassOf<UK2Node> ConversionNode;
};

USTRUCT(BlueprintType)
struct FMVVMViewBindingSource
{
	GENERATED_BODY()

	/* True when Path holds a literal default value rather than a bound property path. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bIsLiteralValue = false;

	/* Name of the function or event input pin this feeds. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString ArgumentName;

	/*
	The source property path (e.g. "ViewModel.Health"), or a literal default value
	when the input pin is not bound to a property path (see bIsLiteralValue).
	*/
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString Path;

	/* True when the function or event no longer has this input (e.g. it was renamed); remove it with ResetOrphanedConversionFunctionArgumentPin or ResetOrphanedEventBindingArgumentPin. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bIsOrphaned = false;
};

/* Information about an existing MVVM View event binding. */
USTRUCT(BlueprintType)
struct FMVVMViewEventBindingDescription
{
	GENERATED_BODY()

	/* The underlying event binding object. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TObjectPtr<UMVVMBlueprintViewEvent> Event;

	/* Human readable display name of the event binding. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString DisplayName;

	/* The event property path the binding listens to (e.g. the widget's multicast delegate). */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString EventPath;

	/* The destination property path modified when the event is triggered. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString DestinationPath;

	/* Name of the source widget the event originates from, if the event source is a widget. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FName EventWidgetName;

	/* Id of the source ViewModel the event originates from, if the event source is a ViewModel. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FGuid EventViewModelId;

	/* Whether the event binding is enabled. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bEnabled = false;

	/* One entry per event input pin; a split struct pin is listed by its sub-pins. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TArray<FMVVMViewBindingSource> Arguments;
};

class UUserWidget;

/* Information about a Viewmodel Extension on a panel or list view of a WidgetBlueprint. */
USTRUCT(BlueprintType)
struct FMVVMViewModelExtensionDescription
{
	GENERATED_BODY()

	/* Name of the panel or list view in the WidgetBlueprint's widget tree. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FName WidgetName;

	/* Class of that widget, e.g. VerticalBox or ListView. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TSubclassOf<UWidget> WidgetClass;

	/* The widget created for each item: the panel extension's Entry Widget Class, or the list view's own. Null when unset. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TSubclassOf<UUserWidget> EntryWidgetClass;

	/* The ViewModel of the entry widget that each item is assigned to. None when unset or when the entry widget no longer has it. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FName EntryViewModelName;
};

/* Information about a ViewModel of a WidgetBlueprint, its own or one a parent WidgetBlueprint declares. */
USTRUCT(BlueprintType)
struct FMVVMViewModelDescription
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FGuid ViewModelId;

	/* Name of the ViewModel, the first element of binding paths that read it, e.g. "PlayerVM" in "PlayerVM.Health". */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FName ViewModelName;

	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TObjectPtr<UClass> ViewModelClass = nullptr;

	/* Whether a parent WidgetBlueprint declares the ViewModel. The child can bind to it but can't rename, edit or remove it. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bIsInherited = false;

	/* Path of the WidgetBlueprint that declares the ViewModel. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString DeclaringWidgetBlueprint;
};

/* Information about an existing MVVM View condition. */
USTRUCT(BlueprintType)
struct FMVVMViewConditionDescription
{
	GENERATED_BODY()

	/* The underlying condition object. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TObjectPtr<UMVVMBlueprintViewCondition> Condition;

	/* Display path of the compared source, prefixed with its context's name (e.g. "MyViewModel.Health"). */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString SourcePath;

	/* Display path of the destination called or set when the condition is true, prefixed with its context's name (e.g. "MyImage.SetOpacity"). */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString DestinationPath;

	/* The comparison applied to the source value. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	EMVVMConditionOperation Operation = EMVVMConditionOperation::Equal;

	/* Value the source is compared against; the lower bound of a Between operation. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	float Value = 0.0f;

	/* Upper bound of a Between operation. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	float MaxValue = 0.0f;

	/* One entry per destination input pin; a split struct pin is listed by its sub-pins. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TArray<FMVVMViewBindingSource> Arguments;

	/* Errors of the condition from the last compile of the widget blueprint. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TArray<FString> CompileErrors;

	/* Warnings of the condition from the last compile of the widget blueprint. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TArray<FString> CompileWarnings;
};

/* One direction of a binding's conversion (source -> destination, or destination -> source). */
USTRUCT(BlueprintType)
struct FMVVMViewBindingConversion
{
	GENERATED_BODY()

	/*
	Name of the conversion function for this direction. Empty when this direction has no
	conversion function - the matching direct property path (SourcePath / DestinationPath) is
	used instead, or the binding mode does not drive this direction. "<ERROR>" when a conversion
	function is set but its function reference cannot be resolved.
	*/
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString FunctionName;

	/*
	One entry per conversion input pin (so something like MakeVector(VM.X, VM.Y, VM.Z) would
	have three entries). Split struct pins are not listed themselves; each of their sub-pins
	gets its own entry instead (e.g. "InVector_X"). Empty when FunctionName is empty.
	*/
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TArray<FMVVMViewBindingSource> Sources;
};

/* Information about an existing MVVM View property binding. */
USTRUCT(BlueprintType)
struct FMVVMViewBindingDescription
{
	GENERATED_BODY()

	/* Unique id of the binding; use with RemoveWidgetViewBinding / SetBindingMode / SetWidgetViewBindingEnabled. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FGuid BindingId;

	/*
	Canonical display name of the binding, of the form "Destination <- Source"
	(or "<->" / "->" depending on the binding mode). Conversion bindings are rendered as
	"Function(Arg1, Arg2, ...)". Not unique: bindings with the same endpoints share the same
	display name. Use BindingId to identify a binding.
	*/
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString DisplayName;

	/*
	The source property path the binding reads from (right-hand side, e.g. "ViewModel.Health").
	Empty when a source-to-destination conversion function supplies the value instead - see
	SourceToDestinationConversion.
	*/
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString SourcePath;

	/*
	The destination property path the binding writes to (left-hand side, e.g. "MyWidget.Text").
	Empty when a destination-to-source conversion function supplies the value instead - see
	DestinationToSourceConversion.
	*/
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString DestinationPath;

	/*
	Forward (source -> destination) conversion, applied for OneTimeToDestination,
	OneWayToDestination and TwoWay bindings. FunctionName is empty when the source is a direct
	property path (see SourcePath).
	*/
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FMVVMViewBindingConversion SourceToDestinationConversion;

	/*
	Backward (destination -> source) conversion, applied for OneWayToSource and TwoWay bindings.
	FunctionName is empty when the destination is a direct property path (see DestinationPath).
	*/
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FMVVMViewBindingConversion DestinationToSourceConversion;

	/* The binding mode (OneWayToDestination, TwoWay, OneWayToSource, etc.). */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	EMVVMBindingMode BindingType = EMVVMBindingMode::OneWayToDestination;

	/* Whether the binding is enabled by default. The instance may enable it at runtime. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bEnabled = false;

	/* Whether the binding is compiled (usable at runtime). If false it is editor-visible only. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bCompile = false;

	/* Whether the binding overrides the view's execution mode; see SetBindingExecutionMode. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bOverrideExecutionMode = false;

	/* The binding's execution mode when bOverrideExecutionMode is true; otherwise unused. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	EMVVMExecutionMode ExecutionMode = EMVVMExecutionMode::Immediate;

	/* Whether a parent WidgetBlueprint declares the binding (see ListInheritedWidgetViewBindings). Inherited bindings are read-only in the child. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bIsInherited = false;

	/* Path of the WidgetBlueprint that declares the binding. Its paths are relative to that WidgetBlueprint, and edits go to it. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString DeclaringWidgetBlueprint;
};

/* Configuration of a WidgetBlueprint's MVVM View. */
USTRUCT(BlueprintType)
struct FMVVMViewConfig
{
	GENERATED_BODY()

	/* Auto initialize the view sources when the Widget is constructed. */
	UPROPERTY(BlueprintReadWrite, Category = "MVVM")
	bool bInitializeSourcesOnConstruct = true;

	/* Auto initialize the view bindings when the Widget is constructed. Requires bInitializeSourcesOnConstruct. */
	UPROPERTY(BlueprintReadWrite, Category = "MVVM")
	bool bInitializeBindingsOnConstruct = true;

	/* Auto initialize the view events when the Widget is constructed. */
	UPROPERTY(BlueprintReadWrite, Category = "MVVM")
	bool bInitializeEventsOnConstruct = true;

	/* Create the view even when there are no view bindings or events. */
	UPROPERTY(BlueprintReadWrite, Category = "MVVM")
	bool bCreateViewWithoutBindings = false;
};

/* Describes a single field valid as an MVVM binding source or destination: its type and readable/writable/notify characteristics. */
USTRUCT(BlueprintType)
struct FMVVMBindableFieldDescription
{
	GENERATED_BODY()

	/* Name of the field as it would appear in a property path. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString FieldName;

	/* C++ type of the field (e.g. "float", "FText"). */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString FieldType;

	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bIsReadable = false;

	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bIsWritable = false;

	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bHasNotify = false;

	/* True if a native (C++) private member. Informational only -- doesn't affect bindability. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bIsPrivate = false;

	/* True if a native (C++) protected member. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bIsProtected = false;

	/* Argument type of a function-backed field's setter. Empty for a plain property or a getter-backed field. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString FunctionArgumentType;

	/* Return type of a function-backed field's getter. Empty for a plain property or a setter-backed field. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString FunctionReturnType;
};

/* Result of listing every field on a class or property path valid as an MVVM binding source or destination. */
USTRUCT(BlueprintType)
struct FMVVMBindableFieldListResult
{
	GENERATED_BODY()

	/* Keep alphabetically first: output keys are sorted, and this is the canary if Fields gets cut. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	int32 AvailableFieldCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TArray<FMVVMBindableFieldDescription> Fields;

	/* Why the lookup found nothing, if it didn't. Empty on success. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString ErrorMessage;
};

/* Describes a single candidate conversion function (or node) that could bridge a source and destination type. */
USTRUCT(BlueprintType)
struct FMVVMConversionOptionDescription
{
	GENERATED_BODY()

	/* Real name -- pass this as CreateViewBinding's ConversionName, not DisplayName. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString Name;

	/* Human-readable label. Not usable as ConversionName -- see Name. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString DisplayName;

	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString Tooltip;

	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString FunctionCategory;

	/* Name of the parameter CreateViewBinding binds the source to when this option is passed as ConversionName: the first
	   parameter without a default that takes the source, else the first parameter that takes it. A parameter of a type the
	   source converts to only through a Blueprint autocast (e.g. an int32 source on a float or double parameter) is used
	   after one that takes the source as is, so an int32 source binds to Conv_DoubleToText's Value. Empty for node-backed
	   options (bIsFunction false), and for a function-backed one whose Name CreateViewBinding resolves to an earlier option
	   of the same Name that is a node. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString ExpectedArgumentName;

	/* C++ type of the ExpectedArgumentName parameter; empty when ExpectedArgumentName is. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString ExpectedArgumentType;

	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString ExpectedReturnType;

	/* False = backed by a UK2Node subclass rather than a UFunction. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bIsFunction = false;
};

/* Result of checking whether/how a source and destination field can be bound. */
USTRUCT(BlueprintType)
struct FMVVMBindingConversionResult
{
	GENERATED_BODY()

	/* Keep alphabetically first: output keys are sorted, and this is the canary if ConversionOptions gets cut. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	int32 AvailableConversionOptionCount = 0;

	/* True if the source and destination types already bind directly, with no conversion function needed. */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	bool bDirectlyCompatible = false;

	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	TArray<FMVVMConversionOptionDescription> ConversionOptions;

	/* Why the two fields couldn't be compared, or why a setter destination that doesn't bind directly can't be
	   converted either. Empty when a source and a property destination simply can't be bridged (bDirectlyCompatible false
	   and no ConversionOptions). */
	UPROPERTY(BlueprintReadOnly, Category = "MVVM")
	FString ErrorMessage;
};

/*
	Toolset for authoring ModelViewViewModel (MVVM) data on UMG Widget Blueprints.

	The Model-View-ViewModel pattern decouples a UMG widget's presentation (the View)
	from the data and logic that drives it (the ViewModel). Bindings wire individual
	widget properties to ViewModel properties so the UI reflects state changes
	automatically, optionally routing values through conversion functions when the
	source and destination types differ, and event bindings forward widget events
	(multicast delegates) onto the ViewModel.

	This toolset exposes an API to configure WidgetBlueprint's MVVM data:
	  - Author ViewModel Blueprints derived from UMVVMViewModelBase and add
	    typed properties to them.
	  - Discover ViewModels on disk, attach them to a WidgetBlueprint, and list
	    the ones currently registered on a widget.
	  - Create, list, and remove property-to-property view bindings between
	    widgets, ViewModels, and the WidgetBlueprint itself, optionally selecting
	    a conversion function when types don't match.
	  - Set the literal values or property paths of a binding's conversion
	    function arguments, or unbind an argument from its property path.
	  - Create event bindings from widget multicast delegates to ViewModel
	    handlers, enumerate the events available to bind, and set the literal
	    values or property paths an event binding sends.
	  - Add and list the Viewmodel Extensions of panels and list views, which
	    create an entry widget per ViewModel in an array and give each entry
	    its ViewModel.
	  - Create, list, and remove conditions that run a destination when a source
	    value compares true against a constant, and change their comparison.
	  - Repair MVVM state on a WidgetBlueprint by regenerating its binding graphs
	    to match the stored binding data.
*/
UCLASS(BlueprintType, Hidden)
class UMVVMToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	/*
	Attempts to fixup MVVM data. This function can be called if the MVVM Generated Blueprint graphs like conversion functions report compilation errors.
	It regenerates the graphs to ensure parity with view binding data.
	@param WidgetBlueprint - WidgetBlueprint to fixup
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable), Category = "MVVM")
	static void FixupMVVMData(UWidgetBlueprint* WidgetBlueprint);

	/*
	Creates a new ViewModel asset

	@param ViewModelName - Desired ViewModel asset name.
	@param PackagePath - Target path in which the asset should reside
	@param ParentClass - Class of which the ViewModel should derive. Must derive UMVVMViewModelBase. Omit or pass null to use UMVVMViewModelBase.
	@return newly created view model object.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static UBlueprint* CreateViewModel(const FString& ViewModelName, const FString& PackagePath, UClass* ParentClass = nullptr);

	/*
	Add a Field Notify property to an existing ViewModel.
	The ViewModel is compiled automatically when it is next added to a widget or used in a binding.

	@param ViewModel - Blueprint ViewModel to add the property to, e.g. one created with CreateViewModel. Must be a Blueprint Class
		whose parent class derives from UMVVMViewModelBase; other Blueprints, such as Widget Blueprints or macro libraries, are rejected.
	@param PropertyName - Desired name of the new property
	@param PropertyType - Desired type of the new property: a basic type (bool, byte, int, int64, float, double, name, string, text);
		the name or object path of a BlueprintType enum, struct or class, such as "ESlateVisibility", "/Game/UI/E_Team.E_Team",
		"Vector" or "Actor" (a class gives an object reference); or a type worded as the Blueprint editor words it, such as
		"EMyEnum Enum", "Actor Object Reference", "Actor Class Reference" or "Array of Integer".
	@param DefaultValue - If a default property is desired, string representation of the value, as a pin of the type accepts it
		(e.g. "42", "true", an enumerator name such as "Visible", or "(X=1.0,Y=2.0,Z=3.0)"). A value the type cannot take is rejected.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void AddViewModelProperty(UBlueprint* ViewModel, const FString& PropertyName, const FString& PropertyType, const FString& DefaultValue);

	/*
	List all ViewModel under the search path

	@param SearchPath - Mount point search path for ViewModel assets
	@return the ViewModel classes that match the path filter. For Blueprint ViewModels this is the generated class (never the SKEL_ class).
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static TArray<UClass*> ListViewModels(const FString& SearchPath);

	/*
	List all view models used by a widget Blueprint, including the ones inherited from a parent Widget Blueprint

	@param WidgetBlueprint - Blueprint to get the view models from
	@return All the view model classes used by the Blueprint: its own ones first, then the inherited ones. Each can be used
		as a binding context (e.g. SourceContext of CreateViewBinding). A class is listed once even if several ViewModels
		use it; as a binding context it resolves to the first of them, preferring the Blueprint's own ViewModels.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static TArray<UClass*> ListWidgetViewModels(UWidgetBlueprint* WidgetBlueprint);

	/*
	List the ViewModels a WidgetBlueprint can bind to: its own, then the ones its parent WidgetBlueprints declare. Unlike
	ListWidgetViewModels, this includes inherited ViewModels and reports their names. Doesn't modify any WidgetBlueprint.

	@param WidgetBlueprint - WidgetBlueprint to use
	@return A description of each ViewModel, the WidgetBlueprint's own first, then the nearest parent's
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static TArray<FMVVMViewModelDescription> ListWidgetViewModelsInHierarchy(UWidgetBlueprint* WidgetBlueprint);

	/*
	Adds a ViewModel to the WidgetBlueprint

	@param WidgetBlueprint - Blueprint to use
	@param ViewModelClass - View model class to use, e.g. from ListViewModels. Must implement INotifyFieldValueChanged and must not be
		a widget or UI Component; widget classes such as Image or Widget Blueprint classes are rejected.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void AddViewModelToWidget(UWidgetBlueprint* WidgetBlueprint, UClass* ViewModelClass);

	/*
	List all view bindings on the WidgetBlueprint (including possible conversion functions).

	@param WidgetBlueprint - WidgetBlueprint to use
	@return A description of every view binding on the Blueprint
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static TArray<FMVVMViewBindingDescription> ListWidgetViewBindings(UWidgetBlueprint* WidgetBlueprint);

	/*
	List the view bindings a WidgetBlueprint inherits from its parent WidgetBlueprints. ListWidgetViewBindings lists only
	the WidgetBlueprint's own. Inherited bindings are read-only in the child: edit them on their DeclaringWidgetBlueprint,
	whose widgets and ViewModels their paths refer to. Doesn't modify any WidgetBlueprint.

	@param WidgetBlueprint - WidgetBlueprint to use
	@return A description of every inherited binding, the nearest parent's first, each with bIsInherited set
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static TArray<FMVVMViewBindingDescription> ListInheritedWidgetViewBindings(UWidgetBlueprint* WidgetBlueprint);

	/*
	Removes View Binding on the WidgetBlueprint

	@param WidgetBlueprint - WidgetBlueprint to use
	@param BindingID - The guid of the binding to remove
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void RemoveWidgetViewBinding(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID);

	/*
	Changes the enabled and compile flag for an existing widget view binding.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param BindingID - The guid of the binding to change
	@param bEnabled - Whether the binding is enabled or disabled by default. The instance may enable the binding at runtime.
	@param bCompile - If false then the binding is visible in the editor, but is not compiled and cannot be used at runtime.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void SetWidgetViewBindingEnabled(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, bool bEnabled = true, bool bCompile = true);

	/*
	Sets the binding mode (OneTimeToDestination/OneWayToDestination/TwoWay/OneWayToSource) for an existing view binding.
	Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param BindingID - The guid of the binding to change
	@param Mode - New binding mode to apply
	@return true if the mode was applied, false if in PIE, if the MVVM subsystem isn't loaded, or if the
		widget blueprint, view, or binding could not be resolved
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static bool SetBindingMode(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, EMVVMBindingMode Mode);

	/*
	Duplicates an existing view binding as the editor's Duplicate does: the copy keeps the source, destination, mode and
	conversion functions with their argument literals, paths and split pins, which recreating the binding from
	ListWidgetViewBindings would lose. Then recompiles the WidgetBlueprint; a failed compile keeps the copy, use
	CompileMVVMBlueprint to read the errors. Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param BindingID - The guid of the binding to copy
	@return the copy's guid, or an invalid guid if the binding wasn't found
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static FGuid DuplicateWidgetViewBinding(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID);

	/*
	Overrides when an existing view binding runs (Immediate, Delayed, Tick or Auto) instead of the view's default, then
	recompiles the WidgetBlueprint. Refused when the project's MVVM settings (AllowedExecutionMode) don't allow Mode, and
	during PIE. ListWidgetViewBindings reports the override in bOverrideExecutionMode and ExecutionMode.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param BindingID - The guid of the binding to change
	@param Mode - Execution mode to use for this binding
	@return true if the mode was applied
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static bool SetBindingExecutionMode(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, EMVVMExecutionMode Mode);

	/*
	Removes a binding's execution mode override, so it uses the view's default again, then recompiles the WidgetBlueprint.
	Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param BindingID - The guid of the binding to change
	@return true if the binding was found
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static bool ResetBindingExecutionMode(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID);

	/*
	Splits a struct input pin of a binding's conversion function into one pin per member (e.g. "InVector" into "InVector_X"
	and "InVector_Y"), as the editor's Split Struct Pin does, so each member can take its own literal or path. Then recompiles
	the WidgetBlueprint. Refused, naming the reason, when the pin can't be split (not a struct, bound to a path, already split).

	@param WidgetBlueprint - WidgetBlueprint to use
	@param BindingID - The guid of the binding
	@param ArgumentName - ArgumentName from ListWidgetViewBindings
	@param bSourceToDestination - True for the source-to-destination conversion, false for destination-to-source
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void SplitConversionFunctionArgumentPin(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, const FString& ArgumentName, bool bSourceToDestination = true);

	/*
	Recombines a split struct input pin of a binding's conversion function into one input, then recompiles the WidgetBlueprint.
	ArgumentName is any member of the split pin as ListWidgetViewBindings lists it, e.g. "InVector_X" to recombine "InVector".
	Refused, naming the reason, when the pin isn't a member of a split pin.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void RecombineConversionFunctionArgumentPin(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, const FString& ArgumentName, bool bSourceToDestination = true);

	/*
	Removes an orphaned input of a binding's conversion function (bIsOrphaned in ListWidgetViewBindings: the function no
	longer has that input), then recompiles the WidgetBlueprint. Refused, naming the reason, when the pin isn't orphaned.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void ResetOrphanedConversionFunctionArgumentPin(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, const FString& ArgumentName, bool bSourceToDestination = true);

	/*
	Sets a literal value on an input pin of a binding's conversion function, then recompiles the WidgetBlueprint.
	A pin bound to a property path must be cleared first with ClearConversionFunctionArgumentPath. If the recompile fails
	the value is kept; use CompileMVVMBlueprint to read the errors. Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param BindingID - The guid of the binding to change
	@param ArgumentName - ArgumentName from ListWidgetViewBindings. Edits to split struct sub-pins (e.g. "InVector_X") may be lost on reload.
	@param Value - "true"/"false" for bool, a decimal integer for byte/int/int64, a number for float, any text for name/string,
		an enumerator name for an enum (e.g. "Hidden" or "ESlateVisibility::Hidden"; a refusal lists the valid ones), the text form
		for a struct (e.g. "(X=192,Y=24)" for a Vector2D). Empty resets to default. Text, object and class pins can't be set.
	@param bSourceToDestination - True for the source-to-destination conversion, false for destination-to-source
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void SetConversionFunctionArgumentLiteral(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, const FString& ArgumentName, const FString& Value, bool bSourceToDestination = true);

	/*
	Binds an input pin of a binding's conversion function to a property path, so the conversion function reads that property's
	value, then recompiles the WidgetBlueprint. CreateViewBinding with a ConversionName feeds the source to one input (see
	CreateViewBinding); use this to feed the conversion function's other inputs, e.g. a second
	ViewModel property. The binding updates when an input's path notifies: its deepest FieldNotify field and every field before it
	(in VM.Child.Field, Child too) must be FieldNotify. Any other input doesn't start an update and is only read when one happens.
	Refused, keeping the pin's current value or path, when the path's type doesn't fit the pin.
	Such a refusal still leaves the WidgetBlueprint needing a compile and adds an undo step that changes nothing. When the pin held
	a literal, the refusal re-saves the conversion function's other pins from its graph, as saving the WidgetBlueprint does, so
	another pin whose saved path no longer connects (e.g. after its property changed type) becomes a literal. A pin linked to
	something other than a property path (e.g. a nested conversion function), or with saved inputs of one, or holding a saved one
	the graph doesn't link, is refused before any change, because a refusal couldn't restore it; clear it first (saved inputs of a
	nested conversion function only go with a new literal). So is a binding whose conversion function is no longer valid (e.g.
	deleted). A ViewModel the path reads that has uncompiled changes is compiled first; if that breaks the pin's current path (e.g.
	renames or retypes its property), a refused path can't restore it, so compile changed ViewModels first.
	ClearConversionFunctionArgumentPath turns the pin back into a literal. If the recompile fails the path is kept; use
	CompileMVVMBlueprint to read the errors. Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param BindingID - The guid of the binding to change
	@param ArgumentName - ArgumentName of one of the binding's SourceToDestinationConversion Sources (DestinationToSourceConversion
		when bSourceToDestination is false) from ListWidgetViewBindings. A member of a split struct pin is 'Pin_Member', e.g.
		InVector_X; edits to it may be lost on reload. A '.' separates the names of a nested pin id, e.g. Value.A, as
		ListWidgetViewBindings and ClearConversionFunctionArgumentPath write and read them.
	@param PropertyPath - Property to read. Contains a dot '.' separated path to the field (path.subfield)
	@param Context - Object that contains the property.
		Can be the following:
		- UWidget: property is from a widget in this widget blueprint's widgettree. The widget must be a variable of the widget
		  blueprint (Is Variable, or used by another binding).
		- UClass: property is from a widget blueprint's ViewModel
		- Omitted or null: property is from the widget blueprint itself, as of its last compile
	@param bSourceToDestination - True for the source-to-destination conversion, false for destination-to-source
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void SetConversionFunctionArgumentPath(
		UWidgetBlueprint* WidgetBlueprint,
		const FGuid& BindingID,
		const FString& ArgumentName,
		const FString& PropertyPath,
		UObject* Context = nullptr,
		bool bSourceToDestination = true);

	/*
	Removes the property path bound to an input pin of a binding's conversion function, resetting the pin to its default
	literal, then recompiles the WidgetBlueprint. It also removes a saved path the graph doesn't link (e.g. a nested conversion
	function it couldn't rebuild), which SetConversionFunctionArgumentPath refuses to replace; saved inputs of such a function stay.
	A binding whose conversion function is no longer valid (e.g. deleted) is refused. The compiler does not warn if the cleared pin
	carried the binding's source value. If the recompile fails the edit is kept; use CompileMVVMBlueprint to read the errors. Not
	supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param BindingID - The guid of the binding to change
	@param ArgumentName - ArgumentName from ListWidgetViewBindings
	@param bSourceToDestination - True for the source-to-destination conversion, false for destination-to-source
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void ClearConversionFunctionArgumentPath(UWidgetBlueprint* WidgetBlueprint, const FGuid& BindingID, const FString& ArgumentName, bool bSourceToDestination = true);

	/*
	Lists the bindable property paths available on a widget (binding source/destination candidates).
	Names aren't filtered by direction -- a read-only property can't be used as a destination and a
	write-only one can't be used as a source; CreateViewBinding reports that mismatch if it's tried.

	@param WidgetBlueprint - WidgetBlueprint the widget belongs to
	@param Widget - Widget to enumerate bindable properties on
	@return the property names on Widget usable as a view binding source or destination
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static TArray<FString> ListBindableWidgetProperties(UWidgetBlueprint* WidgetBlueprint, UWidget* Widget);

	/*
	Lists every field on TargetClass valid as an MVVM binding source or destination.

	@param TargetClass - ViewModel (or any UClass) to enumerate bindable fields on.
	@param AccessorClass - Class the fields would be accessed from. Private fields are listed only when AccessorClass is TargetClass,
		protected fields only when AccessorClass is TargetClass or a subclass of it. For properties, private/protected means a
		BlueprintPrivate/BlueprintProtected variable. C++ private/protected properties (bIsPrivate/bIsProtected) are listed for
		any AccessorClass, because their Blueprint visibility is what bindings use. For functions, it means C++ private/protected,
		unless the function has AllowPrivateAccess. Omit or pass null to list only fields that aren't private or protected.
	@return the bindable fields found, led by their total count.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static FMVVMBindableFieldListResult ListClassBindableFields(UClass* TargetClass, UClass* AccessorClass = nullptr);

	/*
	Resolves PropertyPath against Context and describes that single field. Unlike
	ListClassBindableFields, this doesn't filter private/protected fields by an accessor class -- CreateViewBinding
	can bind those fields too, so we don't hide them. bIsPrivate/bIsProtected on the result say whether the field
	is C++ private/protected.

	@param WidgetBlueprint - WidgetBlueprint the property path is resolved within.
	@param PropertyPath - Dot '.' separated path to the reflected property (path.SubField). Not case-sensitive.
	@param Context - Object that contains the property. Can be the following:
		- UWidget: property is from a widget in the widget blueprint's widgettree
		- UClass: property is from a widget blueprint's ViewModel
		- Omitted or null: property is from the widget blueprint itself
	@return the resolved field (0 or 1 entries). If the path doesn't
		resolve, ErrorMessage carries why -- not treated as a script error.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static FMVVMBindableFieldListResult ListPropertyPathBindableFields(UWidgetBlueprint* WidgetBlueprint, const FString& PropertyPath, UObject* Context = nullptr);

	/*
	Creates a View Binding from the SourceProperty to the Destination property.
	If ConversionName is given, that conversion function is used, even if the property types already match (e.g. to format a FText).
	With ConversionName, the source feeds the conversion function's first input without a default that takes the source, else
	its first input that takes it, as the Widget Blueprint editor connects them: an input the source converts to only through a
	Blueprint autocast (e.g. an int32 source on a float input, as for Conv_DoubleToText's Value or Conv_SetScalarParameter's
	Value) is used after one that takes it as is. Check with ListWidgetViewBindings or ListBindingConversionOptions'
	ExpectedArgumentName which ArgumentName holds the source before setting the other inputs with SetConversionFunctionArgumentPath
	or SetConversionFunctionArgumentLiteral. Only that input is tried: a later one that would take the source isn't.
	Otherwise, if there is a type mismatch, an existing conversion function will try to be used. That inference needs a property
	destination: a destination that is a setter function gets a conversion function only when ConversionName names it. If no
	conversion function is given or found and the types don't match, no binding is created and the error names both types;
	see ListBindingConversionOptions. The types are checked from the source to the destination, the direction the binding is
	created in, even when SetBindingMode is to make it OneWayToSource afterwards: for data that flows from DestinationPropertyPath
	to SourcePropertyPath, swap the two paths (and their contexts) instead.

	Without ConversionName, the editor's UMVVMEditorSubsystem::TryAutoConvertBinding infers the conversion for a property
	destination, with the MVVM runtime type rules only (no autocasts). With the project's AllowedList conversion filter it doesn't
	find a conversion function whose input takes a base class of the source, because
	UE::MVVM::ConversionFunctionLibrary::FCollection::GetFunctions tests the arguments against the source in the reverse
	direction (an engine issue); pass the conversion as ConversionName instead, for which this tool tests the source against the
	inputs itself.

	Property paths resolve against each segment's declared type, so a field that only exists on a subclass of an intermediate
	object's declared type won't resolve. Bind to the intermediate object and cast inside a conversion function instead.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param SourcePropertyPath - Property to read data from. Contains a dot '.' separated path to the reflected property (path.SubField). Not case-sensitive.
		The field can be a getter function (e.g. a ViewModel's FieldNotify getter); its return type is then the source type, and
		ConversionName can convert it. Without ConversionName, a conversion is only inferred from a property source.
	@param DestinationPropertyPath - Property to write data to. Contains a dot '.' separated path to the field (path.subfield). The
		field can be a setter function with one argument (e.g. a Blueprint function on the widget blueprint, or a widget's SetText);
		its argument's type is then the destination type.
	@param SourceContext - Source object that contains the source property.
		Can be the following:
		- UWidget: source property is from a widget in the widget blueprint's widgettree
		- UClass: source property is from a widget blueprint's ViewModel
		- Omitted or null: source property is from the widget blueprint itself
	@param DestinationContext - Destination object that contains the destination property.
		Can be the following:
		- UWidget: destination property is from a widget in the widget blueprint's widgettree
		- UClass: destination property is from a widget blueprint's ViewModel
		- Omitted or null: destination property is from the widget blueprint itself
	@param ConversionName - Optional parameter, name of a conversion function to use. If none is provided, one will be inferred if the types don't match
		and the destination is a property. See ListConversionFunctions.
		If the given conversion function doesn't exist or can't convert between the two properties (to a setter's argument type
		for a setter destination), no binding is created. Neither is one whose input the graph can't connect the source to (e.g. an
		array source and a node's input of its element type), nor, for a setter, a node whose result doesn't fit its argument, or a
		conversion with an MVVMBindToDestination input, which reads the destination's current value (e.g. Conv_SetScalarParameter
		for SetBrush); bind the property (e.g. Brush) instead.
	@return Valid FGuid if the binding was created, otherwise returns an invalid zero-guid
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static FGuid CreateViewBinding(UWidgetBlueprint* WidgetBlueprint, const FString& SourcePropertyPath, const FString& DestinationPropertyPath, UObject* SourceContext = nullptr, UObject* DestinationContext = nullptr, FName ConversionName = NAME_None);

	/*
	List Available Conversion functions for a WidgetBlueprint that bind a Source Property to a Destination Property
	Includes Pure and Const functions on the WidgetBlueprint itself once it has been compiled.
	@param WidgetBlueprint - WidgetBlueprint to use
	@return the FMVVMViewConversionFunctionDescription for available conversion functions.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static TArray<FMVVMViewConversionFunctionDescription> ListConversionFunctions(UWidgetBlueprint* WidgetBlueprint);

	/*
	Reports whether SourcePropertyPath and DestinationPropertyPath bind directly, and/or which conversion
	functions bridge them. Parameters mirror CreateViewBinding's Source-/Destination-prefixed parameters.
	A function-backed field is compared by the type it binds: a setter's argument (e.g. bool for CheckBox.SetIsChecked) or
	a getter's return value. A getter source lists the ConversionOptions a property of its return type would, since
	CreateViewBinding's ConversionName converts that value. No ConversionOptions are listed for a setter destination; if
	such a pair doesn't bind directly, ErrorMessage says so and names the type the setter takes.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param SourcePropertyPath - Property path to the candidate source field.
	@param DestinationPropertyPath - Property path to the candidate destination field.
	@param SourceContext - Object containing the candidate source property. Same contract as CreateViewBinding's SourceContext;
		omitted or null means the widget blueprint itself.
	@param DestinationContext - Object containing the candidate destination property. Same contract as CreateViewBinding's
		DestinationContext; omitted or null means the widget blueprint itself.
	@return whether the two fields bind directly, and/or which conversion functions (if any) bridge them.
		Use each option's Name, not DisplayName, as CreateViewBinding's ConversionName.
		If either path can't be used, ErrorMessage says which one and why; this is not raised as a script error. That
		includes the checks CreateViewBinding applies, such as fields the project doesn't allow for MVVM bindings.
		An empty ErrorMessage with bDirectlyCompatible false and no options means the two fields can't be bound.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static FMVVMBindingConversionResult ListBindingConversionOptions(UWidgetBlueprint* WidgetBlueprint, const FString& SourcePropertyPath, const FString& DestinationPropertyPath, UObject* SourceContext = nullptr, UObject* DestinationContext = nullptr);

	/*
	Returns the MVVM View configuration.

	@param WidgetBlueprint - WidgetBlueprint to read configuration from.
	@return the current view configuration
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static FMVVMViewConfig GetWidgetViewConfig(UWidgetBlueprint* WidgetBlueprint);

	/*
	Writes the MVVM View configuration on the WidgetBlueprint's View.
	Every value in Configuration is written, so the whole configuration is replaced, not merged. To change a single value,
	read the current configuration with GetWidgetViewConfig, change that value and pass the result.
	bInitializeBindingsOnConstruct is forced to false when bInitializeSourcesOnConstruct is false.

	@param WidgetBlueprint - WidgetBlueprint to write configuration to.
	@param Configuration - New view configuration. Replaces the current one.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void SetWidgetViewConfig(UWidgetBlueprint* WidgetBlueprint, const FMVVMViewConfig& Configuration);

	/*
	List all event bindings currently configured on the WidgetBlueprint's View, along with their context information.
	@param WidgetBlueprint - WidgetBlueprint to use
	@return the descriptions for each existing event binding.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static TArray<FMVVMViewEventBindingDescription> ListWidgetViewEventBindings(UWidgetBlueprint* WidgetBlueprint);


	/*
	Creates a View Event Binding from the EventProperty to the Destination property.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param EventPropertyPath - Event property to listen to. Contains a dot '.' separated path to the reflected property (path.SubField). Not case-sensitive.
	@param DestinationPropertyPath - Property modify when event is triggered. Contains a dot '.' separated path to the field (path.subfield)
	@param EventContext - Event object that contains the source property.
		Can be the following:
		- UWidget: source property is from a widget in the widget blueprint's widgettree
		- UClass: source property is from a widget blueprint's ViewModel
		- Omitted or null: source property is from the widget blueprint itself (e.g. its OnVisibilityChanged)
	@param DestinationContext - Destination object that contains the destination property.
		Can be the following:
		- UWidget: destination property is from a widget in the widget blueprint's widgettree
		- UClass: destination property is from a widget blueprint's ViewModel
		- Omitted or null: destination property is from the widget blueprint itself
	@return Valid UMVVMBlueprintViewEvent* if the event was created
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable), Category = "MVVM")
	static UMVVMBlueprintViewEvent* CreateViewEventBinding(UWidgetBlueprint* WidgetBlueprint, const FString& EventPropertyPath, const FString& DestinationPropertyPath, UObject* EventContext = nullptr, UObject* DestinationContext = nullptr);

	/*
	List Available Event Properties for a WidgetBlueprint (i.e. a Multicast Delegate), including the ones of ViewModels
	inherited from a parent Widget Blueprint
	@param WidgetBlueprint - WidgetBlueprint to use
	@return the FString property path for the event property. Its ViewModel is passed to CreateViewEventBinding by class,
		which resolves to the first ViewModel of that class, preferring the Blueprint's own ViewModels.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable), Category = "MVVM")
	static TArray<FString> ListWidgetViewEvents(UWidgetBlueprint* WidgetBlueprint);

	/*
	Sets a literal value on an input pin of an event binding, then recompiles the WidgetBlueprint if the edit changed it.
	A pin bound to a property path is refused. If the recompile fails the value is kept; use CompileMVVMBlueprint to
	read the errors. Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param Event - Event binding to change, from ListWidgetViewEventBindings
	@param ArgumentName - ArgumentName from ListWidgetViewEventBindings
	@param Value - Literal value, in the forms SetConversionFunctionArgumentLiteral takes (e.g. "true", "42", "0.5", "Collapsed",
		"(X=192,Y=24)"); empty resets the pin to its default
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void SetEventBindingArgumentLiteral(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewEvent* Event, const FString& ArgumentName, const FString& Value);

	/* SplitConversionFunctionArgumentPin for an input pin of an event binding (Event from ListWidgetViewEventBindings). */
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void SplitEventBindingArgumentPin(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewEvent* Event, const FString& ArgumentName);

	/* RecombineConversionFunctionArgumentPin for an input pin of an event binding. */
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void RecombineEventBindingArgumentPin(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewEvent* Event, const FString& ArgumentName);

	/* ResetOrphanedConversionFunctionArgumentPin for an input pin of an event binding. */
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void ResetOrphanedEventBindingArgumentPin(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewEvent* Event, const FString& ArgumentName);

	/*
	Removes an event binding (Event from ListWidgetViewEventBindings) from the WidgetBlueprint's view, then recompiles the
	WidgetBlueprint. Not supported during PIE.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void RemoveViewEventBinding(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewEvent* Event);

	/*
	Compiles a Widget Blueprint or a ViewModel Blueprint and returns its compile errors and warnings, each prefixed with
	"Error: " or "Warning: ". Use it after AddViewModelProperty, which doesn't compile the ViewModel, and to read the errors
	of an edit whose recompile failed. Not supported during PIE unless UMG.Editor.LiveEditInPIE is on, nor while Blueprint
	execution is paused at a breakpoint.

	@param Blueprint - Widget Blueprint, or Blueprint whose class derives from MVVMViewModelBase
	@return the compile errors and warnings; empty when it compiled cleanly
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static TArray<FString> CompileMVVMBlueprint(UBlueprint* Blueprint);

	/*
	Binds an input pin of an event binding to a property path, so the event sends that property's value, then recompiles the
	WidgetBlueprint. An event binding can't forward the source event's own parameters; to send a value the event carries, bind
	the argument to the widget property that holds it when the event fires (e.g. a text box's Text for its committed text).
	Refused, keeping the pin's current value or path, when the path's type doesn't fit the pin. When the pin held a literal, the
	refusal re-saves the event's other pins from its graph, as saving the WidgetBlueprint does, so another pin whose saved path
	no longer connects becomes a literal. A pin whose own saved path no longer connects (e.g. after its property changed type) is
	refused before any change, because a refusal would lose that path; set its literal first. A ViewModel the path reads that has
	uncompiled changes is compiled first; if that breaks the pin's current path (e.g. renames or retypes its property), a refused
	path can't restore it, so compile changed ViewModels first. If the recompile fails the path is kept; use CompileMVVMBlueprint
	to read the errors. Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param Event - Event binding to change, from ListWidgetViewEventBindings
	@param ArgumentName - ArgumentName from ListWidgetViewEventBindings. A member of a split struct pin is 'Pin_Member', e.g. Translation_X.
	@param PropertyPath - Property to send. Contains a dot '.' separated path to the field (path.subfield)
	@param Context - Object that contains the property.
		Can be the following:
		- UWidget: property is from a widget in this widget blueprint's widgettree. The widget must be a variable of the widget
		  blueprint (Is Variable, or used by another binding).
		- UClass: property is from a widget blueprint's ViewModel
		- Omitted or null: property is from the widget blueprint itself, as of its last compile
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void SetEventBindingArgumentPath(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewEvent* Event, const FString& ArgumentName, const FString& PropertyPath, UObject* Context = nullptr);

	/*
	Adds a Viewmodel Extension to an empty panel and sets its Entry Widget Class and Entry Viewmodel, like the Details panel's
	"Add Viewmodel Extension". At runtime the panel then creates an EntryWidgetClass widget per ViewModel in an array and
	assigns each ViewModel to the entry's EntryViewModelName ViewModel. Compiles the entry Widget Blueprint first if it has
	uncompiled changes, but not the WidgetBlueprint. To finish it, compile, bind the array of ViewModels to
	"<PanelWidgetName>_Viewmodel_Extension.BP_SetItems" with CreateViewBinding (destination context omitted), then compile
	again; until that binding exists the compile warns. Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param PanelWidgetName - A panel in the widget tree that can have several children, has none, and has no Viewmodel
		Extension yet. Its class must be allowed by the project's MVVM settings (e.g. VerticalBox, HorizontalBox, WrapBox).
	@param EntryWidgetClass - Generated class of a Widget Blueprint that isn't abstract or deprecated, to create per item
	@param EntryViewModelName - A ViewModel of the entry Widget Blueprint itself (not an inherited one; ListWidgetViewModels lists both).
		It must be settable at runtime: Creation Type Manual, the default of AddViewModelToWidget, or Create Public Setter on.
		The entry gets it only if the entry Widget Blueprint has a view at runtime: a binding, an event, a condition, or Create
		View Without Bindings.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void AddPanelViewModelExtension(UWidgetBlueprint* WidgetBlueprint, FName PanelWidgetName, UClass* EntryWidgetClass, FName EntryViewModelName);

	/*
	Adds a Viewmodel Extension to a list view (ListView, TileView or TreeView) and sets its Entry Viewmodel, like the Details
	panel's "Add Viewmodel Extension". At runtime each entry the list view generates gets its list item assigned to the entry's
	EntryViewModelName ViewModel. Compiles the entry Widget Blueprint first if it has uncompiled changes, but not the
	WidgetBlueprint. To finish it, bind the array of ViewModels to the list view's BP_SetListItems with CreateViewBinding,
	then compile; until that binding exists the compile warns, or fails if the list view isn't a variable of the widget
	blueprint. Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param ListViewWidgetName - A list view in the widget tree with its Entry Widget Class set and no Viewmodel Extension yet.
		Its class must be allowed by the project's MVVM settings.
	@param EntryViewModelName - A ViewModel of the list view's Entry Widget Class Widget Blueprint itself (not an inherited one).
		It must be settable at runtime: Creation Type Manual, the default of AddViewModelToWidget, or Create Public Setter on.
		The entry gets it only if the entry Widget Blueprint has a view at runtime: a binding, an event, a condition, or Create
		View Without Bindings.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void AddListViewViewModelExtension(UWidgetBlueprint* WidgetBlueprint, FName ListViewWidgetName, FName EntryViewModelName);

	/*
	List the Viewmodel Extensions of the panels and list views in the WidgetBlueprint's widget tree.
	@param WidgetBlueprint - WidgetBlueprint to use
	@return the description of each Viewmodel Extension.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static TArray<FMVVMViewModelExtensionDescription> ListWidgetViewModelExtensions(UWidgetBlueprint* WidgetBlueprint);

	/*
	Adds a condition to the WidgetBlueprint's View: when the source value changes and compares true against Value (Value to
	MaxValue for a Between operation), the destination is called or set. The widget blueprint is then compiled; compile
	errors do not fail the call and are reported in the condition's CompileErrors. Not supported during PIE.

	Values are compared as 32-bit floats. A destination function is called with default parameter values, and a destination
	property is set to its type's default value, not to the source value.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param SourcePropertyPath - Property or getter to compare. Contains a dot '.' separated path to the field (path.SubField). Must be a bool, uint8 (not an enum), int32, int64, float or double. Not case-sensitive.
	@param DestinationPropertyPath - Function to call or property to set when the condition is true. Contains a dot '.' separated path to the field (path.SubField)
	@param Operation - Comparison of the source value against Value
	@param Value - Value the source is compared against; the lower bound of a Between operation
	@param SourceContext - Object that contains the source property.
		Can be the following:
		- UClass: source property is from a widget blueprint's ViewModel
		- Omitted or null: source property is from the widget blueprint itself
	@param DestinationContext - Object that contains the destination.
		Can be the following:
		- UWidget: destination is on a widget in the widget blueprint's widgettree
		- UClass: destination is on a widget blueprint's ViewModel
		- Omitted or null: destination is on the widget blueprint itself
	@param MaxValue - Upper bound of a Between operation
	@return The new condition
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static UMVVMBlueprintViewCondition* AddViewCondition(UWidgetBlueprint* WidgetBlueprint, const FString& SourcePropertyPath, const FString& DestinationPropertyPath, EMVVMConditionOperation Operation, float Value, UObject* SourceContext = nullptr, UObject* DestinationContext = nullptr, float MaxValue = 0.0f);

	/*
	List all conditions on the WidgetBlueprint's View.

	@param WidgetBlueprint - WidgetBlueprint to use
	@return A description of every condition on the Blueprint
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static TArray<FMVVMViewConditionDescription> ListViewConditions(UWidgetBlueprint* WidgetBlueprint);

	/*
	Sets the comparison of an existing condition, then compiles the widget blueprint; compile errors do not fail the call
	and are reported in the condition's CompileErrors. Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param Condition - Condition to change
	@param Operation - New comparison of the source value against Value
	@param Value - New value the source is compared against; the lower bound of a Between operation
	@param MaxValue - New upper bound of a Between operation
	@return true if the operation was applied, false on failure
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static bool SetViewConditionOperation(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewCondition* Condition, EMVVMConditionOperation Operation, float Value, float MaxValue = 0.0f);

	/*
	Sets a literal value on an input pin of a condition's destination function, then recompiles the WidgetBlueprint if the
	edit changed it. A pin bound to a property path is refused; remove the path with ClearViewConditionArgumentPath first. If
	the recompile fails the value is kept; use CompileMVVMBlueprint to read the errors. Only bool, int, float, name and
	string pins take a literal; bind other pins with SetViewConditionArgumentPath. Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param Condition - Condition to change, from ListViewConditions
	@param ArgumentName - ArgumentName from ListViewConditions
	@param Value - Literal value (e.g. "true", "42", "0.5"); empty resets the pin to its default
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void SetViewConditionArgumentLiteral(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewCondition* Condition, const FString& ArgumentName, const FString& Value);

	/*
	Binds an input pin of a condition's destination function to a property path, so the destination is called with that
	property's value, then recompiles the WidgetBlueprint. Object pins are set this way, e.g. PlayAnimation's InAnimation to
	the name of one of the widget blueprint's animations, with Context omitted. Refused, keeping the pin's current value or
	path, when the path's type doesn't fit the pin; if the pin held a literal, the refusal also turns the condition's other
	pins whose saved path no longer connects into literals. Refused before any change when the pin's own saved path no longer
	connects; remove it with ClearViewConditionArgumentPath first. Compile changed ViewModels first: a refusal can't restore a
	current path that compiling them breaks. If the recompile fails the path is kept; use CompileMVVMBlueprint to read the
	errors. Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param Condition - Condition to change, from ListViewConditions
	@param ArgumentName - ArgumentName from ListViewConditions. A member of a split struct pin is 'Pin_Member', e.g. Translation_X.
	@param PropertyPath - Property to pass. Contains a dot '.' separated path to the field (path.subfield)
	@param Context - Object that contains the property.
		Can be the following:
		- UWidget: property is from a widget in this widget blueprint's widgettree. The widget must be a variable of the widget
		  blueprint (Is Variable, or used by another binding).
		- UClass: property is from a widget blueprint's ViewModel
		- Omitted or null: property is from the widget blueprint itself, as of its last compile
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void SetViewConditionArgumentPath(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewCondition* Condition, const FString& ArgumentName, const FString& PropertyPath, UObject* Context = nullptr);

	/*
	Removes the property path bound to an input pin of a condition's destination function, including a saved path that no
	longer connects, then recompiles the WidgetBlueprint. Raises if the pin has no path. If the recompile fails the edit is
	kept; use CompileMVVMBlueprint to read the errors. Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param Condition - Condition to change, from ListViewConditions
	@param ArgumentName - ArgumentName from ListViewConditions
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void ClearViewConditionArgumentPath(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewCondition* Condition, const FString& ArgumentName);

	/*
	Removes a condition from the WidgetBlueprint's View. Not supported during PIE.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param Condition - Condition to remove
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static void RemoveViewCondition(UWidgetBlueprint* WidgetBlueprint, UMVVMBlueprintViewCondition* Condition);

	/*
	Turns the View Bindings design-time preview on or off for a WidgetBlueprint, exactly like the
	eye toggle on the View Bindings panel toolbar. The WidgetBlueprint's designer must be open for
	the canvas to update; the state is stored either way. No-ops while the per-user Enable
	Design-Time View Model Preview editor preference is off.

	@param WidgetBlueprint - WidgetBlueprint to use
	@param bActive - True to enable the design-time preview, false to disable it.
	@return True if the preview state matches bActive after the call.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Write"), Category = "MVVM")
	static bool SetWidgetPreviewActive(UWidgetBlueprint* WidgetBlueprint, bool bActive);

	/*
	Reads the View Bindings design-time preview toggle state for a WidgetBlueprint.

	@param WidgetBlueprint - WidgetBlueprint to use
	@return True when the design-time preview is active.
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static bool GetWidgetPreviewActive(UWidgetBlueprint* WidgetBlueprint);

	/*
	Exports a property value from the live design-time preview widget of an open WidgetBlueprint
	designer. Use after SetWidgetPreviewActive to assert what the binding preview wrote to the canvas.

	@param WidgetBlueprint - WidgetBlueprint whose designer is open
	@param WidgetName - Name of the widget in the tree to read from; None reads from the preview UUserWidget itself.
	@param PropertyName - Name of the property to export.
	@return The property value as exported text; empty on failure (a script error is raised).
	*/
	UFUNCTION(BlueprintCallable, meta = (Experimental, AICallable, AIAccessMode = "Read"), Category = "MVVM")
	static FString ReadPreviewWidgetProperty(UWidgetBlueprint* WidgetBlueprint, FName WidgetName, FName PropertyName);

	//~ Begin UToolsetDefinition
	// Hides CreateViewModel (authors a new asset) when the host is restricted.
	virtual TArray<FName> GetToolsToHide_Implementation(const TScriptInterface<IToolsetPermissionProvider>& Provider) const override;
	//~ End UToolsetDefinition

private:
	/*
	Resolves FieldType/FunctionArgumentType/FunctionReturnType by re-finding the field via
	BindingHelper::FindFieldByName(OwningClass, FieldName). Use the FMVVMConstFieldVariant overload
	instead when the field is already resolved (e.g. a struct-nested property path leaf, whose owner
	isn't a UClass).
	*/
	static FMVVMBindableFieldDescription DescribeBindableField(UClass* OwningClass, FName FieldName, bool bIsReadable, bool bIsWritable, bool bHasNotify);

	// Same as above, computed directly from an already-resolved Field. Works whether Field's owner
	// is a UClass or a UScriptStruct.
	static FMVVMBindableFieldDescription DescribeBindableField(const UE::MVVM::FMVVMConstFieldVariant& Field, bool bIsReadable, bool bIsWritable, bool bHasNotify);
};
