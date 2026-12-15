// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Misc/Guid.h"
#include "NiagaraCommon.h"
#include "NiagaraParameterMapHistoryFwd.h"
#include "NiagaraTypes.h"
#include "UObject/NameTypes.h"

#define UE_API NIAGARAEDITOR_API

class UClass;
class UEdGraph;
class UEdGraphNode;
class UEdGraphPin;
class UNiagaraGraph;
class UNiagaraNode;
class UNiagaraNodeCustomCode;
class UNiagaraNodeFunctionCall;
class UNiagaraNodeOutput;
class UNiagaraNodeWithDynamicPins;
class UNiagaraScript;
class UNiagaraScriptVariable;
class UNiagaraSystem;
enum EEdGraphPinDirection : int;
struct FNiagaraTypeDefinition;
struct FNiagaraVariable;

/**
 * The node kinds a translation of a graph handles specially. Naming them here rather than casting at the call site covers
 * the classes declared in NiagaraEditor's private headers, and spares the rest a StaticClass export apiece.
 */
enum class ENiagaraAuthoringNodeKind : uint8
{
	Other,
	Convert,
	Select,
	StaticSwitch,
	ParameterMapGet,
	ParameterMapSet,
	/** Reported ahead of ParameterMapSet, which it derives from, so a loop is never translated as a plain map write. */
	ParameterMapFor,
	If,
	/** Reported ahead of FunctionCall, which it derives from, so a caller can treat the two separately in any order. */
	CustomHlsl,
	FunctionCall,
	/** Passes its single input through to its single output. */
	Reroute,
	/** A usage selector that is neither a select nor a static switch: it picks an input by the script group it is compiled into. */
	UsageSelector,
};

/** One connection of a convert node, flattened out of the node's own connection type. */
struct FNiagaraAuthoringConvertConnection
{
	FGuid SourcePinId;
	TArray<FName> SourcePath;
	FGuid DestinationPinId;
	TArray<FName> DestinationPath;
};

/** The option layout a select or static switch node presents for one of its output pins. */
struct FNiagaraAuthoringSelectorOptions
{
	TArray<UEdGraphPin*> OptionPins;

	/** Null on a static switch that branches on InputParameterName rather than on a wired pin. */
	UEdGraphPin* SelectorPin = nullptr;

	/** The selector value each option answers to, in the same order as OptionPins. */
	TArray<int32> OptionValues;

	FNiagaraTypeDefinition SelectorType;

	/** The module input a static switch branches on when it has no selector pin. */
	FName InputParameterName;

	/** Set when a static switch is driven by a compile time constant, so there is no module input to branch on at all. */
	FName SwitchConstant;
	/** Set when a static switch takes its value from a wired pin rather than from the module input. */
	bool bSelectorExposedAsPin = false;
};

/**
 * The graph and stack authoring surface for tools that build Niagara stacks and module graphs from a text description, or
 * read them back into one, and so drive editor operations no other module outside Niagara needs. Keeping it here means that
 * dependency is one reviewable list rather than exports spread through the public headers, and that it is not API licensees
 * build against. Most of it forwards to FNiagaraEditorUtilities, FNiagaraEditorModule or FNiagaraStackGraphUtilities; the
 * rest reads or builds nodes whose classes are private to NiagaraEditor.
 */
namespace FNiagaraGraphAuthoringUtilities
{
	/** Loads the plugin assets of a class that the add menus offer, so generation sees modules that were never opened. */
	UE_API void PreloadSelectablePluginAssetsByClass(UClass* InClass);

	/** Drops the cached script asset data, which still describes the signature a regenerated module had before it changed. */
	UE_API void InvalidateCachedScriptAssetData();

	/** Re-resolves every script that calls into the given script, so callers pick up its regenerated signature. */
	UE_API void RefreshAllScriptsFromExternalChanges(UNiagaraScript& OriginatingScript, UNiagaraGraph& OriginatingGraph);

	/**
	 * Collects the parameter map histories for one usage of a module graph. BuildParameterMaps is not used because it
	 * hardcodes the compilation filter, which folds every static switch to its unset default and so hides the branches
	 * a translation keeps as inputs; driving the output node directly sees the whole graph.
	 */
	UE_API void BuildParameterMapHistories(UNiagaraNodeOutput& OutputNode, ENiagaraScriptUsage Usage, TArray<FNiagaraParameterMapHistory>& OutHistories);

	/**
	 * Removes emitters the way the editor does: the overview nodes, and the handle view models and sequencer tracks that
	 * a raw handle removal would leave pointing at deleted data.
	 */
	UE_API void RemoveEmittersFromSystem(UNiagaraSystem& System, const TSet<FGuid>& EmitterHandleIds);

	UE_API void RelayoutGraph(UEdGraph& Graph);

	UE_API void NotifyGraphNeedsRecompile(UNiagaraGraph& Graph);

	/** Returns the module nodes feeding the output node in the order they execute. */
	UE_API void GetOrderedModuleNodes(UNiagaraNodeOutput& OutputNode, TArray<UNiagaraNodeFunctionCall*>& OutModuleNodes);

	UE_API bool RemoveModuleFromStack(UNiagaraScript& OwningScript, UNiagaraNodeFunctionCall& ModuleNode);

	/** Removes the nodes that supplied an overridden module input, leaving the override pin itself for the caller. */
	UE_API void RemoveNodesForStackFunctionInputOverridePin(UEdGraphPin& StackFunctionInputOverridePin);

	UE_API FNiagaraVariable CreateRapidIterationParameter(const FString& UniqueEmitterName, ENiagaraScriptUsage ScriptUsage, const FName& AliasedInputName, const FNiagaraTypeDefinition& InputType);

	UE_API ENiagaraAuthoringNodeKind GetNodeKind(const UEdGraphNode& Node);

	UE_API void GetConvertConnections(const UNiagaraNode& ConvertNode, TArray<FNiagaraAuthoringConvertConnection>& OutConnections);

	/**
	 * Recovers the option layout a select or static switch presents for one of its output pins, which is knowledge of
	 * how AllocateDefaultPins arranges the node rather than anything a translation should be rederiving. A layout that
	 * does not line up returns false rather than guessing, so the caller can report the node instead of miswiring it.
	 * A usage selector gives one option per script group, valued by the Script.Context static switch value of that group.
	 */
	UE_API bool GetSelectorOptions(const UNiagaraNode& SelectorNode, const UEdGraphPin& OutputPin, FNiagaraAuthoringSelectorOptions& OutOptions);

	UE_API UNiagaraNodeWithDynamicPins* CreateParameterMapGetNode(UNiagaraGraph& Graph);

	UE_API UNiagaraNodeWithDynamicPins* CreateParameterMapSetNode(UNiagaraGraph& Graph);

	/** Returns the input pin holding the default value a parameter map get falls back to for one of its output pins. */
	UE_API UEdGraphPin* GetParameterMapGetDefaultPin(const UNiagaraNode& GetNode, const UEdGraphPin& OutputPin);

	/** Adds a typed pin to a node that takes them, which is how a generated node gets the pins its signature calls for. */
	UE_API UEdGraphPin* AddTypedPin(UNiagaraNodeWithDynamicPins& Node, EEdGraphPinDirection Direction, const FNiagaraTypeDefinition& Type, FName PinName);

	/** True for the trailing pin a dynamic pin node offers to add through, which carries no value of its own. */
	UE_API bool IsAddPin(const UEdGraphPin* Pin);

	/**
	 * Offers a UNiagaraNodeCustomHlsl subclass in the graph add menu. Registered by whoever can author the node's body
	 * rather than found by walking subclasses, so a node is only offered while the plugin that compiles it is loaded.
	 */
	UE_API void RegisterCustomCodeNodeClass(UClass& NodeClass);
	UE_API void UnregisterCustomCodeNodeClass(UClass& NodeClass);

	/** The registered classes that are still live, so a caller never sees one whose module unloaded without unregistering. */
	TArray<UClass*> GetCustomCodeNodeClasses();
	/** Fills the selector part of the options for a static switch (its type, the module input or constant it branches on, whether a pin sets it) without needing one of its output pins. False for any other node. */
	UE_API bool GetStaticSwitchSelector(const UEdGraphNode& Node, FNiagaraAuthoringSelectorOptions& OutOptions);
	/**
	 * Creates a static switch of the selector type (bool, int or an enum) on a module input, or on a compile time constant
	 * when SwitchConstant is set, with one output per Outputs entry. GetSelectorOptions then gives its option pins.
	 */
	UE_API UNiagaraNode* CreateStaticSwitchNode(UNiagaraGraph& Graph, FName InputParameterName, const FNiagaraTypeDefinition& SelectorType, FName SwitchConstant, const TArray<FNiagaraVariable>& Outputs, int32 NumIntegerOptions = 2, bool bExposeAsPin = false);
	/** The hlsl body of a custom code node: what was written for hand written hlsl, the last compiled output for any other language. */
	UE_API const FString& GetCustomHlsl(const UNiagaraNodeCustomCode& Node);
	UE_API void SetCustomHlsl(UNiagaraNodeCustomCode& Node, const FString& Hlsl);
	/** Names a function call node as the stack shows it. The graph keeps names unique, so the result can carry a number. */
	UE_API void SetFunctionCallName(UNiagaraNodeFunctionCall& Node, const FString& Name);
	/** The graph's script variable for a parameter, added when the graph has none (a parameter only written by a map set pin added in code has none). */
	UE_API UNiagaraScriptVariable* FindOrAddScriptVariable(UNiagaraGraph& Graph, const FNiagaraVariable& Parameter);
	/** The hlsl format of one output of an op node ({0}, {1}... stand for the inputs), and how it picks a numeric output type. */
	UE_API bool GetOpHlsl(FName OpName, int32 OutputIndex, int32 NumInputs, FString& OutHlsl, ENiagaraNumericOutputTypeSelectionMode& OutNumericMode);
	/** The hlsl format of every output of every op. */
	UE_API void GetAllOpHlsl(TArray<FString>& OutHlsl);
	/** The value of a static op (Logic OR (Static), ...) for static input values, as the compiler resolves it. False for an op with no static form. */
	UE_API bool EvaluateStaticOp(FName OpName, const TArray<int32>& InputValues, int32& OutValue);
}

#undef UE_API
