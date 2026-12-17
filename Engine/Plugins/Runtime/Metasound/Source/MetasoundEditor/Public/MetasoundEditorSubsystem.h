// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AssetRegistry/AssetData.h"
#include "Containers/ArrayView.h"
#include "EditorSubsystem.h"
#include "Framework/MultiBox/MultiBoxExtender.h"
#include "MetasoundBuilderBase.h"
#include "MetasoundDocumentInterface.h"
#include "MetasoundEditorDataTypes.h"
#include "MetasoundEditorGraphTypes.h"
#include "MetasoundEditorInterfaceTypes.h"
#include "MetasoundEditorNodeClassTypes.h"
#include "MetasoundFrontendDocument.h"
#include "Misc/Optional.h"
#include "UObject/ScriptInterface.h"

#include "MetasoundEditorSubsystem.generated.h"

#define UE_API METASOUNDEDITOR_API


// Forward Declarations
class UMetaSoundBuilderBase;
class UMetaSoundEditorBuilderListener;
class UMetasoundEditorGraphMember;
class UMetasoundEditorGraphMemberDefaultLiteral;
class UMetasoundGeneratorHandle;
class UMetaSoundPatch;
class UMetaSoundSource;
class USoundWave;

struct FMetaSoundPageSettings;

enum class EMetaSoundOutputAudioFormat : uint8;


/** The subsystem in charge of editor MetaSound functionality */
UCLASS(MinimalAPI, meta = (DisplayName = "MetaSound Editor Subsystem"))
class UMetaSoundEditorSubsystem : public UEditorSubsystem
{
	GENERATED_BODY()

public:
	struct FInitAssetArgs
	{
		// (Optional) Template to apply to newly initialized asset
		TInstancedStruct<FMetaSoundFrontendDocumentTemplate> Template;

		// Currently selected objects in the focused ContentBrowser.
		TArray<UObject*> SelectedObjects;
	};

	// Binds literal editor Metadata to the given member.  If the literal already exists, adds literal
	// reference to given member (asserts that existing literal is of similar subclass provided).  If 
	// it does not exist, or an optional template object is provided, metadata is generated then bound.
	// Returns true if new literal metadata was generated, false if not. Asserts if bind failed.
	UE_API bool BindMemberMetadata(
		FMetaSoundFrontendDocumentBuilder& Builder,
		UMetasoundEditorGraphMember& InMember,
		TSubclassOf<UMetasoundEditorGraphMemberDefaultLiteral> LiteralClass,
		UMetasoundEditorGraphMemberDefaultLiteral* TemplateObject = nullptr);

	// Build the given builder to a MetaSound asset
	// @param Author - Sets the author on the given builder's document.
	// @param AssetName - Name of the asset to build.
	// @param PackagePath - Path of package to build asset to.
	// @param TemplateSoundWave - SoundWave settings such as attenuation, modulation, and sound class will be copied from the optional TemplateSoundWave.
	// For preset builders, TemplateSoundWave will override the template values from the referenced asset.
	UFUNCTION(BlueprintCallable, Category = "Audio|MetaSound|Builder|Editor", meta = (WorldContext = "Parent", ExpandEnumAsExecs = "OutResult"))
	UE_API UPARAM(DisplayName = "MetaSound Asset") TScriptInterface<IMetaSoundDocumentInterface> BuildToAsset(
		UPARAM(DisplayName = "Builder") UMetaSoundBuilderBase* InBuilder,
		const FString& Author,
		const FString& AssetName,
		const FString& PackagePath,
		EMetaSoundBuilderResult& OutResult,
		UPARAM(DisplayName = "Template SoundWave") const USoundWave* TemplateSoundWave = nullptr);

	UE_DEPRECATED(5.8, "Functionality is now private")
	UE_API UMetasoundEditorGraphMemberDefaultLiteral* CreateMemberMetadata(FMetaSoundFrontendDocumentBuilder& Builder, FName InMemberName, TSubclassOf<UMetasoundEditorGraphMemberDefaultLiteral> LiteralClass) const;

	// Returns a builder for the given MetaSound asset. Returns null if provided a transient MetaSound. For finding builders for transient
	// MetaSounds, use the UMetaSoundBuilderSubsystem's API (FindPatchBuilder, FindSourceBuilder, FindBuilderByName etc.)
	// Edits apply to the asset directly; save it to keep them.
	UFUNCTION(BlueprintCallable, Category = "Audio|MetaSound|Builder|Editor", meta = (DisplayName = "Find Or Begin Building MetaSound Asset", ExpandEnumAsExecs = "OutResult"))
	UE_API UPARAM(DisplayName = "Builder") UMetaSoundBuilderBase* FindOrBeginBuilding(TScriptInterface<IMetaSoundDocumentInterface> MetaSound, EMetaSoundBuilderResult& OutResult) const;
	
	// Find graph input metadata (which includes editor only range information for floats) for a given input. If the metadata does not exist, create it. 
	UFUNCTION(BlueprintCallable, Category = "Audio|MetaSound|Builder", meta = (ExpandEnumAsExecs = "OutResult"))
	UE_API UPARAM(DisplayName = "Input Metadata") UMetaSoundFrontendMemberMetadata* FindOrCreateGraphInputMetadata(UPARAM(DisplayName = "Builder") UMetaSoundBuilderBase* InBuilder, FName InputName, EMetaSoundBuilderResult& OutResult);

	
	// Returns the corresponding literal class for a given type
	UE_API TSubclassOf<UMetasoundEditorGraphMemberDefaultLiteral> GetLiteralClassForType(FName TypeName) const;

	// Get the build page 
	UFUNCTION(BlueprintCallable, Category = "Audio|MetaSound|Builder|Editor")
	UE_API FName GetBuildPage(UMetaSoundBuilderBase* Builder) const;

	// Sets the visual location to InLocation of a given node InNode of a given builder's document.
	UFUNCTION(BlueprintCallable, Category = "Audio|MetaSound|Builder|Editor", meta = (ExpandEnumAsExecs = "OutResult"))
	UE_API void SetNodeLocation(
		UPARAM(DisplayName = "Builder") UMetaSoundBuilderBase* InBuilder,
		UPARAM(DisplayName = "Node Handle") const FMetaSoundNodeHandle& InNode,
		UPARAM(DisplayName = "Location") const FVector2D& InLocation,
		EMetaSoundBuilderResult& OutResult);

	// Initialize the UObject asset with optional initialization arguments to be applied.
	// Clears the existing MetaSound document (for the case of duplicated assets).
	UE_API void InitAsset(UObject& InNewMetaSound, FInitAssetArgs InitAssetArgs = { });

	UE_DEPRECATED(5.8, "Use overload that is passed optional initialization arguments. Call SetSoundWaveSettingsFromTemplate directly if desired.")
	UE_API void InitAsset(UObject& InNewMetaSound, UObject* InReferencedMetaSound = nullptr, const bool bClearDocument = false);

	// Prompts for a save location (starting from InBasePackageName, made unique) and creates a MetaSound Source asset intended as a preset of InTemplate.
	// Cooked templates cannot be duplicated, so the asset is created empty from the factory; call InitPresetAsset afterwards to configure it from the template.
	// Returns null when the user cancels the dialog or creation fails.
	UE_INTERNAL UE_API UMetaSoundSource* CreateSourcePresetAssetWithDialog(const FString& InBasePackageName, UMetaSoundSource& InTemplate) const;

	UE_INTERNAL UE_API void InitPresetAsset(UObject& InPreset, UObject& InParent);

	// Returns whether or not a page with the given name both exists and is set as
	// a valid, cooked target for the currently set audition platform in editor.
	UE_API bool IsPageAuditionPlatformCookTarget(FName InPageName) const;
	UE_API bool IsPageAuditionPlatformCookTarget(const FGuid& InPageID) const;

	// Add a builder listener for a builder which is used to add and remove custom editor builder delegates.
	UFUNCTION(BlueprintCallable, Category = "Audio|MetaSound|Builder|Editor", meta = (ExpandEnumAsExecs = "OutResult"))
	UE_API UPARAM(DisplayName = "Builder Listener") UMetaSoundEditorBuilderListener* AddBuilderDelegateListener(UMetaSoundBuilderBase* InBuilder, EMetaSoundBuilderResult& OutResult);
	
	// Wraps RegisterGraphWithFrontend logic in Frontend with any additional logic required to refresh editor & respective editor object state.
	// @param InMetaSound - MetaSound to register
	// @param bInForceSynchronize - Forces the synchronize flag for all open graphs being registered by this call (all referenced graphs and
	// referencing graphs open in editors)
	UE_API void RegisterGraphWithFrontend(UObject& InMetaSound, bool bInForceViewSynchronization = false) const;

	// Highest registered version of a class, loading and registering its asset first if needed.
	// Unset when no class has that name, or only a deprecated one does.
	UE_API TOptional<FMetasoundFrontendClass> FindOrRegisterHighestClass(const FMetasoundFrontendClassName& InClassName) const;

	// Register toolbar extender that will be displayed in the MetaSound Asset Editor.
	UE_API void RegisterToolbarExtender(TSharedRef<FExtender> InExtender);

	// If the given page name is implemented on the provided builder, sets the focused (and build) page of
	// the provided builder to the associated page and sets the audition page to
	// the provided name. If the given builder has an asset editor open, optionally opens or brings
	// that editor's associated PageID into user focus.
	UFUNCTION(BlueprintCallable, BlueprintPure=false, Category = "Audio|MetaSound|Builder|Editor", meta = (ExpandEnumAsExecs = "OutResult"))
	UE_API void SetFocusedPage(UMetaSoundBuilderBase* Builder, FName PageName, bool bOpenEditor, EMetaSoundBuilderResult& OutResult) const;

	// If the given page name is implemented on the provided builder, sets the build page.
	// This page will be the page that graph operations (ex. node add)
	// will be applied to by default if a page name is not specified.
	UFUNCTION(BlueprintCallable, BlueprintPure=false, Category = "Audio|MetaSound|Builder|Editor", meta = (ExpandEnumAsExecs = "OutResult"))
	UE_API void SetBuildPage(UMetaSoundBuilderBase* Builder, FName PageName, EMetaSoundBuilderResult& OutResult) const;

	/**
	 * Returns every registered node class at its highest version, sorted by class name. Deprecated classes and
	 * classes the editor hides are left out. Asset MetaSounds are listed whether loaded or not.
	 *
	 * The session's first call completes late, once the asset scan settles. Await it or check is_complete. Fails in
	 * restricted (preset-only) mode.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Discovery")
	static UE_API UMetaSoundNodeClassListAsyncResult* GetAllNodeClasses();

	/**
	 * Returns the node classes GetAllNodeClasses lists that match Pattern, best first. Same input, same order.
	 *
	 * Every term must match the class name, display name, description, keywords or category. An exact name ranks
	 * first. Ties rank UE before Experimental, then sort by class name. Completes late and fails as
	 * GetAllNodeClasses does. Poll the result's is_complete property, or bind on_completed.
	 *
	 * @param Pattern Whitespace-separated terms. Empty matches all.
	 * @param Inputs Keep classes with these input types. Entries AND; "|" ORs within one, e.g. ["Audio", "Float|Int32"].
	 *               Exact, case-insensitive: "Float" misses "Float:Array".
	 * @param Outputs Same, for outputs.
	 * @param bIncludeNonAddable Include classes whose bIsAddable is false.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Discovery")
	static UE_API UMetaSoundNodeClassListAsyncResult* FindNodeClasses(
		const FString& Pattern,
		const TArray<FString>& Inputs,
		const TArray<FString>& Outputs,
		bool bIncludeNonAddable = false);

	/**
	 * A registered class's default pins, without adding a node. Resolves the highest version. Raises
	 * when no class has that name, and in restricted (preset-only) mode.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Discovery")
	static UE_API FMetaSoundNodeClassPins DescribeNodeClass(const FMetasoundFrontendClassName& ClassName);

	/**
	 * Returns the data types a graph input, output or variable can use, sorted by name. Array types are not listed.
	 * Check bHasArrayType instead.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Discovery")
	static UE_API TArray<FMetaSoundDataTypeInfo> GetGraphMemberDataTypes();

	/**
	 * The widgets a graph input of DataTypeName can show on its node: what FMetaSoundFloatSettings::Widget or
	 * SetGraphInputBoolWidget takes. Empty for a type with no widget, such as Int32 or Trigger. Raises if DataTypeName
	 * isn't a graph member type.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Discovery")
	static UE_API TArray<FName> GetGraphInputWidgetNames(FName DataTypeName);

	/** The scales a float input's widget can show: what FMetaSoundFloatSettings::WidgetUnit takes. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Discovery")
	static UE_API TArray<FName> GetWidgetUnitNames();

	/**
	 * Returns one registered data type. Array types and types that only node pins use are accepted. Raises on an
	 * unknown name.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Discovery")
	static UE_API FMetaSoundDataTypeInfo GetDataTypeInfo(FName DataTypeName);

	/**
	 * Returns every registered interface at its highest version, sorted by name. Deprecated interfaces are listed too.
	 * Their UClassOptions mark them not modifiable.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Discovery")
	static UE_API TArray<FMetasoundFrontendVersion> GetAllInterfaces();

	/** Returns the highest registered version of one interface. Raises on an unknown name. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Discovery")
	static UE_API FMetaSoundInterfaceInfo GetInterfaceInfo(FName InterfaceName);

	// If the given PageID is implemented on the provided builder, sets the focused page of
	// the provided builder to the associated page and sets the audition target page to
	// the provided ID. If the given builder has an asset editor open, optionally opens or brings
	// that editor's associated PageID into user focus. Returns whether or not the audition page
	// was set to the provided focus page.
	UE_API bool SetFocusedPage(UMetaSoundBuilderBase& Builder, const FGuid& InPageID, bool bOpenEditor, bool bPostTransaction = true) const;

	// Unregisters toolbar extender that is displayed in the MetaSound Asset Editor.
	UE_API bool UnregisterToolbarExtender(TSharedRef<FExtender> InExtender);

	// Get the default author for a MetaSound asset
	UE_API const FString GetDefaultAuthor();

	// Returns all currently toolbar extenders registered to be displayed within the MetaSound Asset Editor.
	UE_API const TArray<TSharedRef<FExtender>>& GetToolbarExtenders() const;

	// Copy over sound wave settings such as attenuation, modulation, and sound class from the template sound wave to the MetaSound
	UE_API void SetSoundWaveSettingsFromTemplate(USoundWave& NewMetasound, const USoundWave& TemplateSoundWave) const;

	// Assigns the sound waves to the MetaSound's WaveAsset array graph input (or the first wave to a single WaveAsset input), found by type rather than name.
	// Returns false when the view is empty, the graph exposes neither input type, or setting the input default fails.
	UE_INTERNAL UE_API bool SetWaveAssetInputDefault(UMetaSoundSource& InMetaSound, TConstArrayView<USoundWave*> InSoundWaves) const;

	/**
	 * Returns a generator handle for the MetaSound the editor preview voice is playing, for example to read its CPU
	 * usage (GetCPUCoreUtilization) or watch its outputs. Returns None when nothing is previewing, the preview isn't a
	 * MetaSound, or the MetaSound is in a folder the current user can't see. The handle follows the preview voice into
	 * later previews, so get a new one for each preview and keep it while polling. ApplyParameterPack on the handle
	 * doesn't check names or types the way AudioPreviewSubsystem's SetPreview*Parameter functions do.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Preview")
	UE_API UMetasoundGeneratorHandle* GetPreviewMetaSoundGeneratorHandle() const;

	/**
	 * Previews MetaSound through its open MetaSound editor, from StartTime seconds in, as the editor's Play does: with the
	 * editor's audition page and platform, live graph edits, and the editor's meters and live values. Raises if no editor is
	 * open for it (open one with AssetEditorSubsystem first), if its graph has errors, or if StartTime is negative. A
	 * StartTime above zero needs the MetaSound to implement the Start Time interface. The editor's play time still counts
	 * from when the preview starts.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Preview")
	UE_API void PreviewMetaSoundInEditor(UMetaSoundSource* MetaSound, double StartTime = 0.0);

	/** Whether the editor is in restricted (preset-only) mode, where graph edits raise. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API bool IsRestrictedMode();

	/**
	 * Creates a MetaSound Source at PackagePath/AssetName, as the Content Browser's New MetaSound Source does. The asset
	 * isn't saved. PackagePath may be an internal or virtual path. Raises if the path is invalid, not writable or not
	 * allowed by the project, or an asset or map already exists there.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API UMetaSoundSource* CreateMetaSoundSource(const FString& PackagePath, const FString& AssetName);

	/** Creates a MetaSound Patch at PackagePath/AssetName, as CreateMetaSoundSource creates a Source. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API UMetaSoundPatch* CreateMetaSoundPatch(const FString& PackagePath, const FString& AssetName);

	/**
	 * Creates a preset of Parent at PackagePath/AssetName, as the Content Browser's Create MetaSound Preset does. A
	 * Source parent makes a Source preset and a Patch parent a Patch preset. The asset isn't saved. Raises if Parent is
	 * not a MetaSound Source or Patch asset with the Referenceable access flag, and where CreateMetaSoundSource raises.
	 * In restricted mode, also raises unless Parent's preset chain ends at a built-in MetaSound.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API UObject* CreateMetaSoundPreset(const FString& PackagePath, const FString& AssetName, UObject* Parent);

	/** The MetaSound a preset is made from. None when the MetaSound isn't a preset. Raises if the preset's parent is missing or not accessible. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API UObject* GetMetaSoundPresetParent(UObject* MetaSound);

	/**
	 * Removes the MetaSound's template, as the editor's Convert From Template does. The graph stays as it is, and script
	 * edits work on it afterwards. A preset uses a template, so this makes it standalone. Raises if the MetaSound has no
	 * template, its asset access locks it, or the editor is in restricted (preset-only) mode.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void ConvertFromTemplate(UObject* MetaSound);

	/** Graph inputs, in declaration order. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API TArray<FMetaSoundGraphMember> GetGraphInputs(UObject* MetaSound);

	/** Graph outputs, in declaration order. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API TArray<FMetaSoundGraphMember> GetGraphOutputs(UObject* MetaSound);

	/**
	 * Variables of PageName's graph. Variables belong to a page, unlike graph inputs and outputs. Raises if the
	 * MetaSound has no graph for PageName.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API TArray<FMetaSoundGraphMember> GetGraphVariables(UObject* MetaSound, FName PageName);

	/**
	 * Creates graph input InputName with the data type's default value, as the Members panel does. Its node is on
	 * every page but not on the canvas. Call AddGraphInputNode to place one. Returns the input as GetGraphInputs
	 * lists it. Raises if InputName is empty or has a character a member name can't use. Also raises if InputName
	 * or its namespace matches another input's name, or InputName matches another input's namespace. Raises if a
	 * graph member can't use DataTypeName.
	 *
	 * @param bIsConstructorInput True for an input read once, when the MetaSound is built. Raises if the data type
	 *                            has no constructor form.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundGraphMember CreateGraphInput(UObject* MetaSound, FName InputName, FName DataTypeName, bool bIsConstructorInput = false);

	/**
	 * Creates graph output OutputName, as the Members panel does. Its node is on every page with no location. Call
	 * AddGraphOutputNode or PlaceUnplacedNodes to put it on the canvas. Returns the output as GetGraphOutputs lists
	 * it. Raises if OutputName is empty or has a character a member name can't use. Also raises if OutputName or its
	 * namespace matches another output's name, or OutputName matches another output's namespace. Raises if a graph
	 * member can't use DataTypeName.
	 *
	 * @param bIsConstructorOutput True for an output written once, when the MetaSound is built. Raises if the data
	 *                             type has no constructor form.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundGraphMember CreateGraphOutput(UObject* MetaSound, FName OutputName, FName DataTypeName, bool bIsConstructorOutput = false);

	/**
	 * Removes graph input InputName, its nodes on every page and their edges, as the Members panel does. Raises if
	 * the MetaSound has no input InputName, or the input belongs to an interface.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void RemoveGraphInput(UObject* MetaSound, FName InputName);

	/**
	 * Removes graph output OutputName, its node on every page and the node's edges, as the Members panel does.
	 * Raises if the MetaSound has no output OutputName, or the output belongs to an interface.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void RemoveGraphOutput(UObject* MetaSound, FName OutputName);

	/**
	 * Creates variable VariableName on PageName's graph with the data type's default value, as the Members panel
	 * does. Returns the variable as GetGraphVariables lists it. Raises if the MetaSound has no graph for PageName.
	 * Raises if VariableName is empty or has a character a member name can't use. Also raises if VariableName or its
	 * namespace matches another variable's name on the page, or VariableName matches another variable's namespace.
	 * Raises if a graph member can't use DataTypeName.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundGraphMember CreateGraphVariable(UObject* MetaSound, FName PageName, FName VariableName, FName DataTypeName);

	/**
	 * Removes variable VariableName from PageName's graph, as the Members panel does. Also removes its Get,
	 * GetDelayed, Set and InitVariable nodes and their edges. Other pages keep their copy. Raises if the page has no
	 * variable VariableName.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void RemoveGraphVariable(UObject* MetaSound, FName PageName, FName VariableName);

	/**
	 * Renames VariableName on PageName's graph to NewName. Its Get and Set nodes and their edges stay. Raises if the page
	 * has no variable VariableName, or NewName is empty or has a character a member name can't use. Also raises if
	 * NewName or its namespace matches another variable's name, or NewName matches another variable's namespace.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphVariableName(UObject* MetaSound, FName PageName, FName VariableName, FName NewName);

	/**
	 * VariableName's default on PageName's graph, in the text SetGraphVariableDefault takes. Empty for a type with
	 * no default, such as Trigger. A default stored with no value reads as the data type's default, which is what plays.
	 * Raises if the page has no variable VariableName.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FString GetGraphVariableDefault(UObject* MetaSound, FName PageName, FName VariableName);

	/**
	 * Stores Value as VariableName's default on PageName's graph, and as its Set node's Value, as the Members panel
	 * does. Raises if the page has no variable VariableName, or Value can't be read as the variable's data type.
	 * Also raises on a value for a data type that takes none, such as Trigger. Raises on an enum value the enum
	 * doesn't define.
	 *
	 * @param Value In the format FMetaSoundGraphInputPageDefault::Value uses. Empty stores an empty string on a String
	 *              variable and no object on an object variable. It raises on other types that take a value.
	 *              An enum takes an entry name from GetDataTypeInfo or its integer value.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphVariableDefault(UObject* MetaSound, FName PageName, FName VariableName, const FString& Value);

	/**
	 * Shows DisplayName in place of VariableName on PageName's graph, as the Members panel does. Empty shows the name.
	 * Raises if the page has no variable VariableName.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphVariableDisplayName(UObject* MetaSound, FName PageName, FName VariableName, const FText& DisplayName);

	/** Sets VariableName's description on PageName's graph, as the Members panel does. Raises if the page has no variable VariableName. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphVariableDescription(UObject* MetaSound, FName PageName, FName VariableName, const FText& Description);

	/**
	 * Changes VariableName on PageName's graph to DataTypeName, as the Members panel's type picker does. Stops the
	 * editor preview. The variable's Get and Set nodes keep their refs and canvas places, but lose every edge, because
	 * an edge needs matching types. The default resets to the new type's default. Raises if the page has no variable
	 * VariableName, or DataTypeName isn't a graph member type.
	 *
	 * @param DataTypeName A name GetGraphMemberDataTypes lists, or "<Name>:Array" for one whose bHasArrayType is set.
	 * @return The variable after the change, and the edges it lost. Reconnect them through conversion nodes if needed.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundDataTypeChange SetGraphVariableDataType(UObject* MetaSound, FName PageName, FName VariableName, FName DataTypeName);

	/**
	 * Pages the MetaSound has a graph for, in project page order. A graph whose page was removed from the
	 * project settings is left out. Independent of the pages input defaults are stored on.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API TArray<FName> GetGraphPageNames(UObject* MetaSound);

	/** What other graphs show for MetaSound used as a node. Works on a preset. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundAssetMetadata GetMetaSoundMetadata(UObject* MetaSound);

	/**
	 * Sets MetaSound's node title in other graphs, as its details panel does. Empty shows the asset name. Works on a
	 * preset. Raises on a MetaSound locked as externally referenceable.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetMetaSoundDisplayName(UObject* MetaSound, const FText& DisplayName);

	/**
	 * Sets MetaSound's node tooltip in other graphs, as its details panel does. Works on a preset. Raises on a
	 * MetaSound locked as externally referenceable.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetMetaSoundDescription(UObject* MetaSound, const FText& Description);

	/** Sets MetaSound's author, as its details panel does. Works on a preset. Raises on a MetaSound locked as externally referenceable. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetMetaSoundAuthor(UObject* MetaSound, const FString& Author);

	/**
	 * Replaces MetaSound's node menu search terms, as its details panel does. Works on a preset. Raises on a MetaSound
	 * locked as externally referenceable.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetMetaSoundKeywords(UObject* MetaSound, const TArray<FText>& Keywords);

	/**
	 * Sets MetaSound's node menu path, outermost first, as its details panel does. Empty lists it at the top. Works on
	 * a preset. Raises on a MetaSound locked as externally referenceable.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetMetaSoundCategoryHierarchy(UObject* MetaSound, const TArray<FText>& CategoryHierarchy);

	/**
	 * Replaces MetaSound's access flags, as its details panel does. Only Deprecated and Referenceable can be set;
	 * repeats are ignored. A new Source isn't Referenceable, so it can't be a preset parent until this adds the flag.
	 * Works on a preset. Raises on any other flag and on a MetaSound locked as externally referenceable.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetMetaSoundAccessFlags(UObject* MetaSound, const TArray<EMetasoundFrontendClassAccessFlags>& AccessFlags);

	/** Interfaces MetaSound declares, sorted by name. Works on a preset. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API TArray<FMetasoundFrontendVersion> GetMetaSoundInterfaces(UObject* MetaSound);

	/**
	 * Declares the highest version of InterfaceName and creates its inputs and outputs, as the interface panel does.
	 * Output nodes have no location. Call AddGraphOutputNode or PlaceUnplacedNodes to put them on the canvas, and
	 * AddGraphInputNode to place an input. Raises if InterfaceName is unknown or declared already. Raises if the
	 * MetaSound's class can't add it, or it is experimental and experimental classes are hidden. Raises if a graph
	 * input or output has an interface member's name. Raises on a preset or a MetaSound locked as externally
	 * referenceable.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void AddMetaSoundInterface(UObject* MetaSound, FName InterfaceName);

	/**
	 * Removes interface InterfaceName with its inputs, outputs, their nodes and edges, as the interface panel does.
	 * Raises if the MetaSound doesn't declare it, or its class can't remove it. Raises on a preset or a MetaSound
	 * locked as externally referenceable.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void RemoveMetaSoundInterface(UObject* MetaSound, FName InterfaceName);

	/** Output format of a MetaSound Source. Works on a preset. Raises on a Patch. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API EMetaSoundOutputAudioFormat GetMetaSoundOutputFormat(UObject* MetaSound);

	/**
	 * Sets a MetaSound Source's output format, as its details panel does. Swaps the output format interface and its
	 * outputs, and sets the channel count. Stops the open editor's preview. Setting the current format does nothing.
	 * Raises on a Patch, a preset or a Source locked as externally referenceable. Raises if a graph output has a name
	 * the new format declares.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetMetaSoundOutputFormat(UObject* MetaSound, EMetaSoundOutputAudioFormat OutputFormat);

	/** Defaults InputName stores, one per page, in project page order. Raises if the input doesn't exist. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API TArray<FMetaSoundGraphInputPageDefault> GetGraphInputPageDefaults(UObject* MetaSound, FName InputName);

	/**
	 * Stores Value as InputName's default on PageName, adding the page default if absent. On a preset, the input then
	 * overrides its parent's value, as the details panel does. Raises if the input or page doesn't exist, or Value
	 * can't be read as the input's data type. On a preset, raises where SetGraphInputOverridesDefault raises.
	 *
	 * @param Value As FMetaSoundGraphInputPageDefault::Value reads back. Empty stores no value, so the data type's default plays.
	 *              An enum takes an entry name from GetDataTypeInfo or its integer value.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphInputPageDefault(UObject* MetaSound, FName PageName, FName InputName, const FString& Value);

	/**
	 * Removes InputName's default on PageName, so the page falls back to another. Raises if the input or page
	 * doesn't exist, PageName is Default, or the input stores no default there. On a preset, raises unless the input
	 * overrides its parent's value.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void RemoveGraphInputPageDefault(UObject* MetaSound, FName PageName, FName InputName);

	/**
	 * Sets whether a preset's input keeps its own value or follows the parent's, as the details panel's Override
	 * Inherited Default does. False resets to the parent's value on every page. True keeps the current value. Setting
	 * the current state does nothing. Raises if the MetaSound isn't a preset, or the input doesn't exist. Also raises
	 * on a Trigger input, an input that stores no default, and an interface input. Raises on False if the preset's
	 * parent is missing, has the wrong class, or lacks the Referenceable flag while
	 * au.MetaSound.EnforcePresetParentReferenceable is on.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphInputOverridesDefault(UObject* MetaSound, FName InputName, bool bOverridesDefault);

	/**
	 * Changes graph input InputName to DataTypeName, as the Members panel's type picker does. Stops the editor preview
	 * and drops the input's page defaults. The input loses its edges on every page, because an edge needs matching
	 * types. A constructor input becomes a reference input if DataTypeName can't be a constructor. Raises if the input
	 * doesn't exist, belongs to an interface, or DataTypeName isn't a graph member type.
	 *
	 * @param DataTypeName A name GetGraphMemberDataTypes lists, or "<Name>:Array" for one whose bHasArrayType is set.
	 * @return The input after the change, and the edges it lost. Reconnect them through conversion nodes if needed.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundDataTypeChange SetGraphInputDataType(UObject* MetaSound, FName InputName, FName DataTypeName);

	/**
	 * Changes graph output OutputName to DataTypeName, as the Members panel's type picker does. Stops the editor
	 * preview. The output loses its edges on every page, because an edge needs matching types. A constructor output
	 * becomes a reference output if DataTypeName can't be a constructor. Raises if the output doesn't exist, belongs
	 * to an interface, or DataTypeName isn't a graph member type.
	 *
	 * @param DataTypeName A name GetGraphMemberDataTypes lists, or "<Name>:Array" for one whose bHasArrayType is set.
	 * @return The output after the change, and the edges it lost. Reconnect them through conversion nodes if needed.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundDataTypeChange SetGraphOutputDataType(UObject* MetaSound, FName OutputName, FName DataTypeName);

	/**
	 * Renames graph input InputName to NewName on every page, as the Members panel does. Stops the editor preview.
	 * Its nodes, edges and defaults stay. Renaming to the current name does nothing. Raises if the input doesn't exist
	 * or belongs to an interface. Raises if NewName is empty, has a character a member name can't use, or differs from
	 * InputName only in case. Also raises if NewName or its namespace matches another input's name, or NewName matches
	 * another input's namespace.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphInputName(UObject* MetaSound, FName InputName, FName NewName);

	/**
	 * Renames graph output OutputName to NewName on every page, as the Members panel does. Its node and edges stay.
	 * Renaming to the current name does nothing. Raises if the output doesn't exist or belongs to an interface. Raises
	 * if NewName is empty, has a character a member name can't use, or differs from OutputName only in case. Also
	 * raises if NewName or its namespace matches another output's name, or NewName matches another output's namespace.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphOutputName(UObject* MetaSound, FName OutputName, FName NewName);

	/**
	 * Sets whether graph input InputName is read once, when the MetaSound is built, as the Members panel's Constructor
	 * Pin does. Stops the editor preview. Setting the current state does nothing. Raises if the input doesn't exist or
	 * belongs to an interface. Raises on True if the input's data type has no constructor form.
	 *
	 * @return The edges False dropped, one entry per page. A constructor node input can't read a reference input.
	 *         So False drops those edges, including ones from the input's canvas nodes. True drops nothing.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API TArray<FMetaSoundPageEdges> SetGraphInputIsConstructor(UObject* MetaSound, FName InputName, bool bIsConstructor);

	/**
	 * Sets whether graph output OutputName is written once, when the MetaSound is built, as the Members panel's
	 * Constructor Pin does. Stops the editor preview. Setting the current state does nothing. Raises if the output
	 * doesn't exist or belongs to an interface. Raises on True if the output's data type has no constructor form.
	 *
	 * @return The edges True dropped, one entry per page. A constructor output can't read a node output that isn't a
	 *         constructor, so that edge goes. False drops nothing.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API TArray<FMetaSoundPageEdges> SetGraphOutputIsConstructor(UObject* MetaSound, FName OutputName, bool bIsConstructor);

	/**
	 * Shows DisplayName in place of InputName, on the canvas and on this MetaSound's node in other graphs, as the
	 * Members panel does. Empty shows the name. Raises if the input doesn't exist or belongs to an interface.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphInputDisplayName(UObject* MetaSound, FName InputName, const FText& DisplayName);

	/**
	 * Sets InputName's pin tooltip on this MetaSound's node in other graphs, as the Members panel does. Raises if the
	 * input doesn't exist or belongs to an interface.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphInputDescription(UObject* MetaSound, FName InputName, const FText& Description);

	/**
	 * Orders InputName's pin on this MetaSound's node in other graphs, as the Members panel does. Higher sorts lower.
	 * Works on an interface input. Raises if the input doesn't exist.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphInputSortOrder(UObject* MetaSound, FName InputName, int32 SortOrder);

	/**
	 * Puts InputName's pin under the advanced arrow on this MetaSound's node in other graphs, as the Members panel's
	 * Is Advanced Pin does. Raises if the input doesn't exist or belongs to an interface.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphInputAdvancedDisplay(UObject* MetaSound, FName InputName, bool bIsAdvancedDisplay);

	/**
	 * How the editor shows float graph input InputName: its range, clamp and input node widget. Range is the one the
	 * editor shows: if the Default page's default is outside it, the editor's own rule widens it. Before the editor
	 * first stores settings, the widget comes from the editor setting Default Input Widget Type, or is None on a
	 * preset. Raises if the input doesn't exist, or its data type doesn't take a float default.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundFloatSettings GetGraphInputFloatSettings(UObject* MetaSound, FName InputName);

	/**
	 * Stores Settings for float graph input InputName. Only the editor reads them: the details panel and the input
	 * node's widget. Works on an interface input. Never changes a default. If the Default page's default is outside
	 * Range, the editor's own rule widens Range to cover it, as when it opens the input. With linear output, a Volume
	 * widget takes Range from VolumeDecibelRange, as the details panel does. Here -160 dB maps to 0, where the panel
	 * stores 1e-8.
	 *
	 * Raises if the input doesn't exist, or its data type doesn't take a float default. Raises if a name is unknown,
	 * or a range doesn't fit in a float or has an X above its Y. Raises if a Frequency widget's Range starts below 1.
	 * Raises if a Volume widget's dB range is outside its limits, -160 to 770. Neither raises when the widget, unit and
	 * range are the ones Get returned. With linear output, raises if Range is neither the one VolumeDecibelRange gives
	 * nor the one Get returned.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphInputFloatSettings(UObject* MetaSound, FName InputName, const FMetaSoundFloatSettings& Settings);

	/**
	 * Control on bool graph input InputName's node: None or Button. Raises if the input doesn't exist, or its data
	 * type doesn't take a bool default. Raises on a Trigger, which has no widget.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FName GetGraphInputBoolWidget(UObject* MetaSound, FName InputName);

	/**
	 * Sets the control on bool graph input InputName's node. The canvas draws a Button only while the editor setting
	 * Use Audio Material Widgets is on. Raises if the input doesn't exist, its data type doesn't take a bool default,
	 * or it's a Trigger. Raises if Widget isn't None or Button.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphInputBoolWidget(UObject* MetaSound, FName InputName, FName Widget);

	/**
	 * Shows DisplayName in place of OutputName, on the canvas and on this MetaSound's node in other graphs, as the
	 * Members panel does. Empty shows the name. Raises if the output doesn't exist or belongs to an interface.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphOutputDisplayName(UObject* MetaSound, FName OutputName, const FText& DisplayName);

	/**
	 * Sets OutputName's pin tooltip on this MetaSound's node in other graphs, as the Members panel does. Raises if the
	 * output doesn't exist or belongs to an interface.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphOutputDescription(UObject* MetaSound, FName OutputName, const FText& Description);

	/**
	 * Orders OutputName's pin on this MetaSound's node in other graphs, as the Members panel does. Higher sorts lower.
	 * Works on an interface output. Raises if the output doesn't exist.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphOutputSortOrder(UObject* MetaSound, FName OutputName, int32 SortOrder);

	/**
	 * Puts OutputName's pin under the advanced arrow on this MetaSound's node in other graphs, as the Members panel's
	 * Is Advanced Pin does. Raises if the output doesn't exist or belongs to an interface.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphOutputAdvancedDisplay(UObject* MetaSound, FName OutputName, bool bIsAdvancedDisplay);

	/**
	 * The default each graph input plays when the game targets TargetPage on Platform, resolved as the editor's
	 * input details do: TargetPage, then each earlier project page, then Default. A page is skipped when the input
	 * stores no default on it, or Platform can't target it and it's excluded from cook. PageName on each entry is
	 * the page the value came from. A literal set on a graph input node isn't reflected here.
	 *
	 * @param TargetPage A page declared in the project settings.
	 * @param Platform   A platform name, as the editor's audition platform list shows it. Editor skips no page.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API TArray<FMetaSoundGraphInputPageDefault> ResolveGraphInputDefaults(UObject* MetaSound, FName TargetPage, FName Platform);

	/**
	 * Adds a graph for PageName, copied from the last graph in the MetaSound's graph list, as every page needs the
	 * interface's input and output nodes. The last graph isn't necessarily the one added most recently: removing a page
	 * moves the last graph into the removed one's slot. Raises if the page isn't declared in the project settings or the
	 * MetaSound already has a graph for it.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void AddGraphPage(UObject* MetaSound, FName PageName);

	/** Removes PageName's graph. Raises if PageName is Default or the MetaSound has no graph for it. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void RemoveGraphPage(UObject* MetaSound, FName PageName);

	/**
	 * Gives a location to PageName's nodes that have none, as a block below everything already placed.
	 * The editor doesn't draw a node without a location. CreateGraphInput, CreateGraphOutput, AddMetaSoundInterface
	 * and RemoveGraphOutputNode leave member nodes without one, so call this once the script's edits are done. Placed
	 * nodes don't move; with none placed, the whole page is arranged. It also places an output taken off the canvas.
	 * Raises if the MetaSound has no graph for PageName.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void PlaceUnplacedNodes(UObject* MetaSound, FName PageName);

	/**
	 * Rearranges every node on PageName by connection depth, discarding the current arrangement, and refits
	 * comment boxes around their members. Like PlaceUnplacedNodes, draws outputs deleted from the canvas again.
	 * Raises as PlaceUnplacedNodes does.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void ArrangeMetaSound(UObject* MetaSound, FName PageName);

	/** Nodes on PageName, sorted by Ref. Raises if the MetaSound has no graph for PageName. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API TArray<FMetaSoundNodeInstance> GetNodes(UObject* MetaSound, FName PageName);

	/**
	 * Node's pins, with the values it stores and which pins have edges. Raises if the MetaSound has no graph for
	 * PageName or Node names no node there.
	 *
	 * @param Node A Ref or NodeID from GetNodes, or a graph input or output name.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundNodeInstancePins GetNodePins(UObject* MetaSound, FName PageName, const FString& Node);

	/**
	 * Edges on PageName, in document order. An edge whose node or pin is missing is listed with its Problem set.
	 * Raises if the MetaSound has no graph for PageName.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API TArray<FMetaSoundGraphEdge> GetEdges(UObject* MetaSound, FName PageName);

	/**
	 * Adds a node of ClassName's highest registered version to PageName, with a canvas position below the placed
	 * nodes. Other nodes without a position keep none. Raises if the MetaSound has no graph for PageName, or no class
	 * the editor's add menu offers has that name. Also raises if the class's MetaSound asset is this MetaSound or
	 * references it.
	 *
	 * @param ClassName As GetAllNodeClasses lists it, with bIsAddable set.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundNodeInstance AddNode(UObject* MetaSound, FName PageName, const FMetasoundFrontendClassName& ClassName);

	/**
	 * Adds a node that reads the value VariableName's Set node wrote earlier in the same block. Gives it a canvas
	 * position below the placed nodes. Raises if the MetaSound has no graph for PageName or the
	 * page has no such variable.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundNodeInstance AddVariableGetNode(UObject* MetaSound, FName PageName, FName VariableName);

	/**
	 * Adds a node that reads VariableName's value from the previous block, so it can feed the variable's own Set node.
	 * Gives it a canvas position below the placed nodes. Raises if the MetaSound has no graph for PageName or the page
	 * has no such variable.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundNodeInstance AddVariableGetDelayedNode(UObject* MetaSound, FName PageName, FName VariableName);

	/**
	 * Adds the node that writes VariableName, with a canvas position below the placed nodes. Raises if the MetaSound
	 * has no graph for PageName or the page has no such variable. Also raises if the variable has a Set node already.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundNodeInstance AddVariableSetNode(UObject* MetaSound, FName PageName, FName VariableName);

	/**
	 * Adds a node that shows the existing graph input InputName on the canvas. Dragging the input from the Members
	 * panel does the same. Doesn't create the input. Connect from this node, not from the input's own node, which the
	 * editor doesn't draw. Each call adds another node, with a canvas position below the placed nodes. Raises if the
	 * MetaSound has no graph for PageName or no graph input named InputName.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundNodeInstance AddGraphInputNode(UObject* MetaSound, FName PageName, FName InputName);

	/**
	 * Adds graph output OutputName's node to PageName's canvas. An output has one node per page, always in the graph.
	 * The node is unplaced after CreateGraphOutput, AddMetaSoundInterface and RemoveGraphOutputNode. PlaceUnplacedNodes
	 * and ArrangeMetaSound place it too. Doesn't create the output. Gives the node a new canvas position below the
	 * placed nodes. Raises if the MetaSound has no graph for PageName or no graph output named OutputName. Also raises
	 * if the output's node is placed already.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundNodeInstance AddGraphOutputNode(UObject* MetaSound, FName PageName, FName OutputName);

	/**
	 * Removes graph output OutputName's node from PageName's canvas, with its edges there, as deleting it on the canvas
	 * does. The output and its node stay in the graph, because every page needs the node. GetNodes still lists the
	 * node, with bHasLocation False. AddGraphOutputNode, PlaceUnplacedNodes and ArrangeMetaSound place it again. Raises
	 * if the MetaSound has no graph for PageName or no graph output named OutputName. Also raises if the node is
	 * unplaced already, or an interface requires the output.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void RemoveGraphOutputNode(UObject* MetaSound, FName PageName, FName OutputName);

	/**
	 * Removes Node and its edges from PageName. Raises if the MetaSound has no graph for PageName or Node names no
	 * node there. Also raises on a graph input's, output's or variable's own node, which goes with its member. Call
	 * RemoveGraphOutputNode to take an output's node off the canvas.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void RemoveNode(UObject* MetaSound, FName PageName, const FString& Node);

	/**
	 * Updates each of Nodes on PageName to the newest class version the editor offers. Update Node Class on the canvas
	 * does the same. Edges and pin values carry over by pin name. A MetaSound asset's node takes the asset's current
	 * interface, even at the same version. Skips any other node, such as a native node already at its newest version.
	 * Returns the refs of the nodes it updated. One undo reverts the whole call. Raises if the MetaSound has no graph
	 * for PageName, or a node in Nodes names no node there. Also raises if the MetaSound is externally referenceable.
	 *
	 * @param Nodes Refs or NodeIDs from GetNodes, or graph input or output names.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API TArray<FString> UpdateNodeClasses(UObject* MetaSound, FName PageName, const TArray<FString>& Nodes);

	/**
	 * Moves Node to Location on PageName's canvas, as dragging it there does. Moves only a node the canvas draws, one
	 * GetNodes lists with bHasLocation True. Raises if the MetaSound has no graph for PageName or Node names no node
	 * there. Raises on a graph input's own node, which the editor doesn't draw. Move its canvas input node instead.
	 * Raises on a graph output's node with no location on the page. Call AddGraphOutputNode first. Raises on any other
	 * node with no location. Call PlaceUnplacedNodes first. Raises if X or Y isn't finite or is outside int32.
	 *
	 * @param Node A Ref or NodeID from GetNodes, or a graph input or output name.
	 * @param Location Canvas position, as GetNodes' Location reads back.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void MoveNode(UObject* MetaSound, FName PageName, const FString& Node, FVector2D Location);

	/**
	 * Connects FromNode's output FromPin to ToNode's input ToPin on PageName, replacing the input's existing edge.
	 * Raises if a node or pin is missing or the pins differ in data type. Also raises if a constructor input would
	 * read a non-constructor output, or the edge would make a loop. Also raises if FromNode is a graph input's own
	 * node. Connect from a node AddGraphInputNode returns instead.
	 *
	 * @param FromPin Must name an output, even on a node with one. Raises if empty, listing the node's outputs.
	 * @param ToPin Must name an input, even on a node with one. Raises if empty, listing the node's inputs.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void ConnectNodes(UObject* MetaSound, FName PageName, const FString& FromNode, FName FromPin, const FString& ToNode, FName ToPin);

	/**
	 * Removes the edge into ToNode's input ToPin on PageName. An input has at most one edge. Raises if the node or
	 * pin is missing, or no edge connects the input.
	 *
	 * @param ToPin Must name an input, even on a node with one. Raises if empty, listing the node's inputs.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void DisconnectNodes(UObject* MetaSound, FName PageName, const FString& ToNode, FName ToPin);

	/**
	 * Stores Value as Node's input PinName on PageName. An edge into the input overrides it. Raises if the node or
	 * input is missing, or Value can't be read as the input's data type. Also raises on a data type that takes no
	 * value, such as Audio. Raises on an enum value the enum doesn't define.
	 *
	 * Raises on an input that takes an array value (an array type, or a type such as WaveTable) on a node that isn't a
	 * graph member, since the MetaSound editor can't edit that value.
	 * Connect a graph variable's Get node or a graph input, or a constructor graph input for a constructor pin, and set its default.
	 *
	 * @param PinName Must name an input, even on a node with one. Raises if empty, listing the node's inputs.
	 * @param Value As FMetaSoundNodeInstancePin::Value reads back. Empty stores an empty string on a String input and raises on others.
	 *              An enum takes an entry name from GetDataTypeInfo or its integer value.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetNodeInputDefault(UObject* MetaSound, FName PageName, const FString& Node, FName PinName, const FString& Value);

	/**
	 * Removes the value Node stores for its input PinName on PageName, so the class default applies. Raises if the
	 * node or input is missing, or the node stores no value for the input.
	 *
	 * @param PinName Must name an input, even on a node with one. Raises if empty, listing the node's inputs.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void RemoveNodeInputDefault(UObject* MetaSound, FName PageName, const FString& Node, FName PinName);

	/**
	 * Shows only Node's connected pins on PageName's canvas, or all of them again, as the node's Hide Unconnected Pins
	 * command does. Raises if the node is missing or isn't a class node, such as a graph input, output or variable node.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetNodeUnconnectedPinsHidden(UObject* MetaSound, FName PageName, const FString& Node, bool bUnconnectedPinsHidden);

	/**
	 * Sets Node's comment bubble text on PageName. As on the canvas, text shows the bubble and empty text hides it.
	 * Raises if the node is missing, or is a graph input's own node, which the editor doesn't draw.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetNodeComment(UObject* MetaSound, FName PageName, const FString& Node, const FString& Comment);

	/**
	 * Shows or hides Node's comment bubble on PageName, keeping its text. Raises as SetNodeComment does.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetNodeCommentVisible(UObject* MetaSound, FName PageName, const FString& Node, bool bCommentVisible);

	/** Comment boxes on PageName, sorted by CommentID. Raises if the MetaSound has no graph for PageName. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API TArray<FMetaSoundGraphComment> GetGraphComments(UObject* MetaSound, FName PageName);

	/**
	 * Adds a comment box to PageName. Its color, font size and movement take the editor's defaults for a new box.
	 * Raises if the MetaSound has no graph for PageName, or Size is under 30 in either axis, the smallest box the canvas allows.
	 *
	 * @param Position Canvas position of the top-left corner, rounded to whole units.
	 * @param Size Width and height, rounded to whole units.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API FMetaSoundGraphComment AddGraphComment(UObject* MetaSound, FName PageName, const FString& Text, const FVector2D& Position, const FVector2D& Size);

	/** Removes a comment box from PageName. The nodes inside it stay. Raises if the page has no such box. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void RemoveGraphComment(UObject* MetaSound, FName PageName, const FGuid& CommentID);

	/** Raises if the page has no such comment box. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphCommentText(UObject* MetaSound, FName PageName, const FGuid& CommentID, const FString& Text);

	/**
	 * Moves a comment box. The nodes inside it stay where they are. Raises if the page has no such box.
	 *
	 * @param Position Canvas position of the top-left corner, rounded to whole units.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphCommentPosition(UObject* MetaSound, FName PageName, const FGuid& CommentID, const FVector2D& Position);

	/**
	 * Raises if the page has no such comment box, or Size is under 30 in either axis.
	 *
	 * @param Size Width and height, rounded to whole units.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphCommentSize(UObject* MetaSound, FName PageName, const FGuid& CommentID, const FVector2D& Size);

	/** Raises if the page has no such comment box. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphCommentColor(UObject* MetaSound, FName PageName, const FGuid& CommentID, const FLinearColor& Color);

	/** Raises if the page has no such comment box or FontSize is outside 1 to 1000, the details panel's range. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphCommentFontSize(UObject* MetaSound, FName PageName, const FGuid& CommentID, int32 FontSize);

	/**
	 * Sets whether moving the comment box on the canvas moves the nodes inside it. Raises if the page has no such box.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphCommentGroupMovement(UObject* MetaSound, FName PageName, const FGuid& CommentID, bool bGroupMovement);

	/** Sets whether the bubble shown zoomed out takes the box's color. Raises if the page has no such comment box. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|MetaSound|Asset")
	static UE_API void SetGraphCommentColorBubble(UObject* MetaSound, FName PageName, const FGuid& CommentID, bool bColorBubble);

	static UE_API UMetaSoundEditorSubsystem& GetChecked();
	static UE_API const UMetaSoundEditorSubsystem& GetConstChecked();

private:
	UE_API UMetasoundEditorGraphMemberDefaultLiteral* CreateMemberMetadata(FMetaSoundFrontendDocumentBuilder& Builder, TSubclassOf<UMetasoundEditorGraphMemberDefaultLiteral> LiteralClass) const;

	UE_API bool SetFocusedPageInternal(FName PageName, const FGuid& InPageID, UMetaSoundBuilderBase& Builder, bool bOpenEditor, bool bPostTransaction, bool bSetAuditionPage = true) const;


	// Editor Toolbar Extenders
	TArray<TSharedRef<FExtender>> EditorToolbarExtenders;
};

#undef UE_API
