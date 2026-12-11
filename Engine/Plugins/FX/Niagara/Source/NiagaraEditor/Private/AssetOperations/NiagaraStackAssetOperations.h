// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetOperations/NiagaraScriptCallHandles.h"
#include "AssetOperations/NiagaraStackHandle.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Delegates/Delegate.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "NiagaraTypes.h"
#include "NiagaraVariant.h"
#include "UObject/NameTypes.h"

class FText;
class UObject;
class UNiagaraDataInterface;
class UNiagaraGraph;
class UNiagaraNode;
class UNiagaraNodeOutput;
class UNiagaraScript;
class UNiagaraSystem;
enum class ENiagaraScriptUsage : uint8;
struct FConstStructView;
struct FNiagaraEmitterHandle;
struct FNiagaraVariable;
struct FNiagaraVariableMetaData;
struct FVersionedNiagaraEmitter;

namespace UE::Niagara::AssetOperations
{
	DECLARE_MULTICAST_DELEGATE_TwoParams(FOnModuleEnabledChanged, UNiagaraSystem&, const FNiagaraModuleHandle&);
	DECLARE_MULTICAST_DELEGATE_ThreeParams(FOnModuleRemoved, UNiagaraSystem&, const FNiagaraModuleHandle&, const TArray<UObject*>&);
	DECLARE_MULTICAST_DELEGATE_TwoParams(FOnModuleAdded, UNiagaraSystem&, const FNiagaraModuleHandle&);
	DECLARE_MULTICAST_DELEGATE_TwoParams(FOnSetParametersEntryAdded, UNiagaraSystem&, const FNiagaraModuleHandle&);
	DECLARE_MULTICAST_DELEGATE_ThreeParams(FOnParameterUsersRemoved, UNiagaraSystem&, const FNiagaraEmitterHandle&, const TArray<FNiagaraVariable>&);
	DECLARE_MULTICAST_DELEGATE_TwoParams(FOnDataInterfacesRemoved, const UNiagaraGraph&, const TArray<UNiagaraDataInterface*>&);
	DECLARE_MULTICAST_DELEGATE_TwoParams(FOnInputValueChanged, UNiagaraSystem&, const FNiagaraScriptCallInputHandle&);

	/**
	 * Broadcasts after applying the enabled state, including repeated values, within the operation's transaction scope. Every delegate here
	 * gives the system that has the module: a handle names no system, so a listener compares both.
	 */
	FOnModuleEnabledChanged& OnModuleEnabledChanged();

	/** Broadcasts after removal and layout, within the transaction scope, with the handle the module had before it was removed. The payload contains removed parameter DIs. */
	FOnModuleRemoved& OnModuleRemoved();

	/** Broadcasts after AddModule or AddSetParametersModule placed the module and laid out its graph, within the transaction scope. */
	FOnModuleAdded& OnModuleAdded();

	/** Broadcasts after AddSetParametersEntry added the entry to the module and set up its input, within the transaction scope. */
	FOnSetParametersEntryAdded& OnSetParametersEntryAdded();

	/** Broadcasts within the transaction scope with the emitter handle given to RemoveUnreferencedParameterUsers and the parameters it cleared. */
	FOnParameterUsersRemoved& OnParameterUsersRemoved();

	/** Broadcasts after recursive input removal with a non-empty list of removed DIs. */
	FOnDataInterfacesRemoved& OnDataInterfacesRemoved();

	/**
	 * Broadcasts after SetLocalInputValue, SetObjectInputValue, ResetInput or ResetInputToBase changed the value of an input, within the
	 * transaction scope, with the system that has the input's call. A handle names no system, so a listener compares both.
	 */
	FOnInputValueChanged& OnInputValueChanged();

	/** The system's own stacks: spawn, then update. */
	TArray<FNiagaraStackHandle> GetSystemStacks(const UNiagaraSystem& System);

	/**
	 * The stacks of one of the system's emitters: emitter spawn, emitter update, particle spawn, particle update, then each event handler and
	 * each simulation stage in the order the emitter holds them. Empty when the handle is not one of the system's emitters, or is a
	 * lightweight emitter.
	 */
	TArray<FNiagaraStackHandle> GetEmitterStacks(const UNiagaraSystem& System, const FNiagaraEmitterHandle& EmitterHandle);

	/** The modules of a stack in execution order. Empty for an invalid handle and for a stack System does not have. */
	TArray<FNiagaraModuleHandle> GetModules(UNiagaraSystem& System, const FNiagaraStackHandle& Stack);

	/** BaseEmitter is selected by the caller; an empty context treats modules as non-inherited. False for a module System does not have. */
	bool CanMoveAndDeleteModule(UNiagaraSystem& System, const FNiagaraModuleHandle& Module, FVersionedNiagaraEmitter BaseEmitter);

	/** Changes nothing for a module System does not have. */
	void SetModuleEnabled(UNiagaraSystem& System, const FNiagaraModuleHandle& Module, bool bEnabled, bool bShouldTransact = true);

	/**
	 * Removes a module from the script that runs it. Removing a Set Parameters module also clears what read its targets downstream, as
	 * RemoveUnreferencedParameterUsers does, and running instances are reset. Successful removal publishes OnModuleRemoved. False, with nothing
	 * changed, for a module System does not have.
	 */
	bool RemoveModule(UNiagaraSystem& System, const FNiagaraModuleHandle& Module, bool bShouldTransact = true);

	/**
	 * For each parameter no graph references any more, clears what reads it outside the graphs: renderer and simulation stage bindings and, for a
	 * User parameter, data interface user parameter bindings and the exposed parameter. Emitter and Particles parameters are looked up in the
	 * EmitterHandle's graph and cleared from that emitter; User and System parameters in the system's and every emitter's graph and
	 * cleared from all of them; other namespaces are left alone. StackContext parameters, as a Set Parameters module in a simulation stage writes
	 * them, are read in StackContextNamespace, the namespace of the stage they run in. Publishes OnParameterUsersRemoved and returns true when
	 * it clears any.
	 */
	bool RemoveUnreferencedParameterUsers(UNiagaraSystem& System, const FNiagaraEmitterHandle& EmitterHandle, TConstArrayView<FNiagaraVariable> Parameters, TOptional<FName> StackContextNamespace = TOptional<FName>(), bool bShouldTransact = true);

	/**
	 * The output node of one of the system's stacks: a system stack with an empty EmitterHandle, else that emitter's, with UsageId telling
	 * event handler and simulation stage stacks apart. The handle is matched to the system's by id, so a copy read earlier still names the
	 * emitter. Null when there is no such stack, as for a lightweight emitter or a handle of another system.
	 */
	UNiagaraNodeOutput* FindStackOutputNode(UNiagaraSystem& System, const FNiagaraEmitterHandle& EmitterHandle, ENiagaraScriptUsage Usage, FGuid UsageId);

	/** The emitter whose stacks hold Node, an empty handle for the system's own stacks. False for a node in no stack of the system. */
	bool FindStackEmitterHandle(const UNiagaraSystem& System, const UNiagaraNode& Node, FNiagaraEmitterHandle& OutEmitterHandle);

	/** How AddModule places a module, beyond its stack and index. */
	struct FAddModuleOptions
	{
		/** The script version to call; invalid selects the exposed version, as the stack's add menu does. */
		FGuid Version;

		/**
		 * Moves the module to the nearest index that satisfies its dependencies, as the add menu does when appending. Needs the system open in an
		 * editor, whose view of the system lists the stack's modules for FNiagaraStackGraphUtilities::DependencyUtilities::FindBestIndexForModuleInStack.
		 */
		bool bFixupIndexForDependencies = false;

		/** Has the system recompile; an editor that compiles on its own setting, as the stack does, passes false. */
		bool bRequestCompile = true;

		/** The call's name; empty derives it from the script's, as the add menu does. Made unique among the graph's calls. */
		FString CallName;

		/** The call node's id, set before its inputs are; invalid gives it a new one. Must not be one the stack's graph already has. */
		FGuid NodeId;
	};

	/**
	 * Whether AddModule would add ModuleScript to the stack at Index, and if not, why: the script must be a module asset, one of the system's
	 * scratch pads or one of the target emitter's, its Version must exist and support the stack's usage, and Index must be in [0, the stack's
	 * module count] or INDEX_NONE, and a valid NodeId must not be one the stack's graph already has.
	 */
	bool CanAddModule(UNiagaraSystem& System, const FNiagaraStackHandle& Stack, const UNiagaraScript& ModuleScript, int32 Index, FText& OutReason, const FGuid& Version = FGuid(), const FGuid& NodeId = FGuid());

	/**
	 * Adds a call to ModuleScript to the stack at Index in module order, INDEX_NONE appending, and unless told not to, has the system recompile. Broadcasts
	 * OnModuleAdded. Invalid, with nothing changed, when CanAddModule refuses it. The module's inputs are given their script defaults before
	 * the graph is laid out, the compile requested and OnModuleAdded broadcast.
	 */
	FNiagaraModuleHandle AddModule(UNiagaraSystem& System, const FNiagaraStackHandle& Stack, UNiagaraScript& ModuleScript, int32 Index, const FAddModuleOptions& Options = FAddModuleOptions(), bool bShouldTransact = true);

	/** One parameter a Set Parameters module writes, and the value it writes to it. */
	struct FSetParametersEntry
	{
		/** The parameter by its full name, such as Particles.Color; whether the stack may write its namespace is left to the compile. */
		FNiagaraVariableBase Target;

		/**
		 * Bytes laid out as the target type's struct, or a data interface of the target's class, which is copied. Unset takes the default the
		 * stack's add menu gives the target. Object values are not supported.
		 */
		FNiagaraVariant Value;
	};

	/** How AddSetParametersModule places a module, beyond its stack, entries and index. */
	struct FAddSetParametersModuleOptions
	{
		/** Has the system recompile; an editor that compiles on its own setting, as the stack does, passes false. */
		bool bRequestCompile = true;

		/** As FAddModuleOptions::CallName; empty names it as the add menu does. */
		FString CallName;

		/** As FAddModuleOptions::NodeId. */
		FGuid NodeId;
	};

	/**
	 * Whether AddSetParametersModule would add a module writing Entries to the stack at Index, and if not, why: each target needs a namespaced
	 * name no other entry has and a concrete type, a value must be of its target's type and one the module can hold, and Index must be in
	 * [0, the stack's module count] or INDEX_NONE. No entries is allowed, as the add menu makes an empty module to fill in. A valid NodeId must not be one the stack's graph already has.
	 */
	bool CanAddSetParametersModule(UNiagaraSystem& System, const FNiagaraStackHandle& Stack, TConstArrayView<FSetParametersEntry> Entries, int32 Index, FText& OutReason, const FGuid& NodeId = FGuid());

	/**
	 * Adds a Set Parameters module writing Entries to the stack at Index in module order, INDEX_NONE appending, and unless told not to, has the
	 * system recompile. Broadcasts OnModuleAdded. Invalid, with nothing changed, when CanAddSetParametersModule refuses it.
	 */
	FNiagaraModuleHandle AddSetParametersModule(UNiagaraSystem& System, const FNiagaraStackHandle& Stack, TConstArrayView<FSetParametersEntry> Entries, int32 Index, const FAddSetParametersModuleOptions& Options = FAddSetParametersModuleOptions(), bool bShouldTransact = true);

	/** How AddSetParametersEntry adds an entry, beyond its module and entry. */
	struct FAddSetParametersEntryOptions
	{
		/** Has the system recompile; an editor that compiles on its own setting, as the stack does, passes false. */
		bool bRequestCompile = true;
	};

	/**
	 * Whether AddSetParametersEntry would have Module also write Entry, and if not, why: Module must be a Set Parameters module in a stack of System and
	 * not write the target already, and the entry must be one CanAddSetParametersModule accepts.
	 */
	bool CanAddSetParametersEntry(UNiagaraSystem& System, const FNiagaraModuleHandle& Module, const FSetParametersEntry& Entry, FText& OutReason);

	/** Has Module also write Entry, after its other entries, and unless told not to, has the system recompile. False, with nothing changed, when CanAddSetParametersEntry refuses it. */
	bool AddSetParametersEntry(UNiagaraSystem& System, const FNiagaraModuleHandle& Module, const FSetParametersEntry& Entry, const FAddSetParametersEntryOptions& Options = FAddSetParametersEntryOptions(), bool bShouldTransact = true);

	/** Whether RemoveSetParametersEntry would remove Target from Module, and if not, why: Module must be a Set Parameters module in a stack of System and write Target, by name and type. */
	bool CanRemoveSetParametersEntry(UNiagaraSystem& System, const FNiagaraModuleHandle& Module, const FNiagaraVariableBase& Target, FText& OutReason);

	/**
	 * Stops Module writing Target, removing its input's value with it, and when nothing else writes Target clears what read it, as RemoveUnreferencedParameterUsers does; OutClearedUsers
	 * says whether that cleared any. Running instances are reset. False, with nothing changed, when CanRemoveSetParametersEntry refuses it. Removing the last entry leaves an empty module.
	 */
	bool RemoveSetParametersEntry(UNiagaraSystem& System, const FNiagaraModuleHandle& Module, const FNiagaraVariableBase& Target, bool bShouldTransact = true, bool* OutClearedUsers = nullptr);

	/**
	 * The inputs the called script declares, its static switches included. An input a static switch currently culls is listed too: it keeps its
	 * value while culled. Empty when System does not have the call. Every operation below looks its input's call up in System the same way, and
	 * refuses, with nothing changed, an input whose call System does not have.
	 */
	TArray<FNiagaraScriptCallInputHandle> GetInputs(UNiagaraSystem& System, const FNiagaraScriptCallHandle& ScriptCall);

	/**
	 * The metadata of an input of a script call. An input of a Set Parameters module has none of its own, so it takes the engine constant's
	 * or that of the parameter definition its system subscribes to, or its emitter when the emitter is edited as an asset. Any other input takes
	 * it from the called script. Unset when there is none.
	 */
	TOptional<FNiagaraVariableMetaData> GetInputMetaData(UNiagaraSystem& System, const FNiagaraScriptCallInputHandle& Input);

	/**
	 * The value an input has now: what the stack sets on it, else its rapid iteration parameter, else the default its called script declares.
	 * Changes nothing. A Dynamic value names its dynamic input call, a script call whose inputs the operations here take like a module's.
	 * Unset when System does not have the input's call and when the called script no longer declares the input.
	 */
	TOptional<FNiagaraScriptCallInputValue> GetInputValue(const UNiagaraSystem& System, const FNiagaraScriptCallInputHandle& Input);

	/**
	 * The input whose value a dynamic input call is, on the module or the dynamic input that calls it. With AsDynamicInput and AsModule on
	 * that input's call it walks a chain of dynamic inputs back up. Invalid for a dynamic input System does not have, and when the calling
	 * script no longer declares that input.
	 */
	FNiagaraScriptCallInputHandle GetDynamicInputTarget(const UNiagaraSystem& System, const FNiagaraDynamicInputHandle& DynamicInput);

	/** Whether a call is a module or a dynamic input, read from how it is wired into its graph. Unset when System does not have the call. */
	TOptional<ENiagaraScriptCallKind> GetScriptCallKind(const UNiagaraSystem& System, const FNiagaraScriptCallHandle& ScriptCall);

	/** The call as a module. Invalid when it is a dynamic input, and when System does not have it. */
	FNiagaraModuleHandle AsModule(const UNiagaraSystem& System, const FNiagaraScriptCallHandle& ScriptCall);

	/** The call as a dynamic input. Invalid when it is a module, and when System does not have it. */
	FNiagaraDynamicInputHandle AsDynamicInput(const UNiagaraSystem& System, const FNiagaraScriptCallHandle& ScriptCall);

	/**
	 * Sets a local value on an input of a script call, replacing its current source and relayouting structural changes. Compilation is caller
	 * controlled. False, with nothing changed, when the called script no longer declares the input, when Value is not of the input type's struct,
	 * or when the input cannot hold a local value.
	 */
	bool SetLocalInputValue(UNiagaraSystem& System, const FNiagaraScriptCallInputHandle& Input, FConstStructView Value, bool bShouldTransact = true);

	/**
	 * Assigns Object, or none when null, to an input of an object type. The owning system's compiled scripts take it at once; compilation is
	 * caller controlled. False, with nothing changed, when the called script no longer declares the input, when the type is a data interface or
	 * not an object type, or when Object is not of the input's class.
	 */
	bool SetObjectInputValue(UNiagaraSystem& System, const FNiagaraScriptCallInputHandle& Input, UObject* Object, bool bShouldTransact = true);

	/** Whether an input differs from the default its called script declares, so ResetInput would change it. Changes nothing. */
	bool CanResetInput(UNiagaraSystem& System, const FNiagaraScriptCallInputHandle& Input);

	/**
	 * Returns an input to the default its called script declares: a local default is set as SetLocalInputValue sets it, an object default is
	 * assigned to the input's override, and any other default takes over once the override is removed. This is not a reset to the parent
	 * emitter's value. An object default reaches the owning system's compiled scripts at once; compilation is caller controlled. False, with
	 * nothing changed, when CanResetInput is false.
	 */
	bool ResetInput(UNiagaraSystem& System, const FNiagaraScriptCallInputHandle& Input, bool bShouldTransact = true);

	/**
	 * Whether ResetInputToBase would change an input of a module in an inherited emitter: the module is in a stack the parent's merges into, and
	 * the input differs from the parent emitter's. False for a dynamic input's inputs and for system stacks. Changes nothing.
	 */
	bool CanResetInputToBase(UNiagaraSystem& System, const FNiagaraScriptCallInputHandle& Input);

	/**
	 * Returns a module input of an inherited emitter to the parent emitter's value, including any dynamic input or data interface the parent
	 * gives it, and gives every script compiled from the stack the rapid iteration parameters the reset added or removed. Compilation is caller
	 * controlled. False, with nothing changed, when CanResetInputToBase is false.
	 */
	bool ResetInputToBase(UNiagaraSystem& System, const FNiagaraScriptCallInputHandle& Input, bool bShouldTransact = true);
}
