// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetOperations/NiagaraScriptCallHandles.h"
#include "AssetOperations/NiagaraStackHandle.h"
#include "EditApi/NiagaraEditApiCompilationTypes.h"
#include "EditApi/NiagaraEditApiLiteral.h"
#include "EditApi/NiagaraEditApiTypes.h"
#include "Misc/Guid.h"
#include "NiagaraEmitterHandle.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/ObjectPtr.h"

#include "NiagaraEditApiStacks.generated.h"

class UNiagaraScript;
class UNiagaraSystem;

/** A version of a script, read from get_script_versions or a module's or dynamic input's script_version. Empty selects the script's exposed version. */
USTRUCT(meta = (PythonType, ScriptName = "NiagaraScriptVersionId"))
struct FNiagaraApiScriptVersionId
{
	GENERATED_BODY()

	FNiagaraApiScriptVersionId() = default;
	explicit FNiagaraApiScriptVersionId(const FGuid& InValue) : Value(InValue) {}
	const FGuid& GetGuid() const { return Value; }

	bool operator==(const FNiagaraApiScriptVersionId& Other) const { return Value == Other.Value; }
	friend uint32 GetTypeHash(const FNiagaraApiScriptVersionId& Id) { return GetTypeHash(Id.Value); }

private:
	UPROPERTY(meta = (ScriptNoExport))
	FGuid Value;
};

/** Python compares ids by value, so an id matches the one a record lists. */
template<>
struct TStructOpsTypeTraits<FNiagaraApiScriptVersionId> : public TStructOpsTypeTraitsBase2<FNiagaraApiScriptVersionId>
{
	enum { WithIdenticalViaEquality = true };
};

/** One version of a module script, as it was when read. */
USTRUCT(meta = (PythonType, ScriptName = "NiagaraScriptVersionInfo"))
struct FNiagaraApiScriptVersion
{
	GENERATED_BODY()

	/** Pass it to add_module to call this version. */
	UPROPERTY(meta = (PythonReadOnly))
	FNiagaraApiScriptVersionId Id;

	/** Changes when the version breaks the modules calling the one before. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 MajorVersion = 0;

	UPROPERTY(meta = (PythonReadOnly))
	int32 MinorVersion = 0;

	/** The version add_module calls when given an empty version. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bExposed = false;

	/** False when the script's author hid this version from version selection; prefer visible versions. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bVisibleInVersionSelector = true;

	/** What the script's author said changed in this version; often empty. */
	UPROPERTY(meta = (PythonReadOnly))
	FString ChangeDescription;
};

/** What get_module_data reads of one module in a stack, as it was when read; read it again after an edit. */
USTRUCT(meta = (PythonType, ScriptName = "NiagaraModuleData"))
struct FNiagaraApiModuleData
{
	GENERATED_BODY()

	/** Its place in the stack's execution order, counting disabled modules, from 0. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 Index = INDEX_NONE;

	/** The module script it calls; None for Set Parameters. */
	UPROPERTY(meta = (PythonReadOnly))
	TObjectPtr<UNiagaraScript> Script = nullptr;

	/** The version of Script it calls; empty for Set Parameters and for a script without versions. */
	UPROPERTY(meta = (PythonReadOnly))
	FNiagaraApiScriptVersionId ScriptVersion;

	/** False when any of its nodes is disabled, which for only some of them only a graph edit outside the stack leaves; set_module_enabled sets them all. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bEnabled = true;

	/** Comes from the emitter's parent, so only the parent can move or remove it. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bInherited = false;

	/** The parameters a Set Parameters module writes, in order; empty for other modules. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FNiagaraApiVariableDescriptor> Targets;
};

/** What get_dynamic_input_data reads of one dynamic input, as it was when read; read it again after an edit. */
USTRUCT(meta = (PythonType, ScriptName = "NiagaraDynamicInputData"))
struct FNiagaraApiDynamicInputData
{
	GENERATED_BODY()

	/** The dynamic input script it calls; None when that script is missing. */
	UPROPERTY(meta = (PythonReadOnly))
	TObjectPtr<UNiagaraScript> Script = nullptr;

	/** The version of Script it calls; empty for a script without versions. */
	UPROPERTY(meta = (PythonReadOnly))
	FNiagaraApiScriptVersionId ScriptVersion;

	/** The input whose value it is, on a module or on another dynamic input; empty when that call's script no longer declares the input. */
	UPROPERTY(meta = (PythonReadOnly))
	FNiagaraScriptCallInputHandle Target;
};

/** One parameter a Set Parameters module writes and the value it sets it to; pass a list of them to add_set_parameters. */
USTRUCT(meta = (PythonType, ScriptName = "NiagaraAssignmentEntry"))
struct FNiagaraApiAssignmentEntry
{
	GENERATED_BODY()

	/** The parameter by its full name, such as Particles.Color, and its type. */
	UPROPERTY(meta = (PythonReadWrite))
	FNiagaraApiVariableDescriptor Target;

	/** Must have exactly Target's type. Object literals are not supported. */
	UPROPERTY(meta = (PythonReadWrite))
	FNiagaraApiLiteral Value;
};

/** What get_input_data reads of one input of a module or dynamic input, as it was when read; read it again after an edit. */
USTRUCT(meta = (PythonType, ScriptName = "NiagaraInputData"))
struct FNiagaraApiInputData
{
	GENERATED_BODY()

	/** As the called script declares it, without its Module namespace; for a Set Parameters module, the parameter it writes. */
	UPROPERTY(meta = (PythonReadOnly))
	FName Name;

	/** Can be static; the value it holds and the literal set_input_value takes never are. */
	UPROPERTY(meta = (PythonReadOnly))
	FNiagaraApiTypeDescriptor Type;

	/** Setting a static switch can change which of the call's other inputs are used. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bStaticSwitch = false;

	/** The value it holds now, as the native input operations read it: its mode, and the constant, object, data interface, expression HLSL or dynamic input call the mode names. The data interface is a copy, so editing it changes nothing the system holds. */
	UPROPERTY(meta = (PythonReadOnly))
	FNiagaraScriptCallInputValue Value;

	/** The parameter it reads; set only when the value's mode is Linked. */
	UPROPERTY(meta = (PythonReadOnly))
	FNiagaraApiVariableDescriptor LinkedParameter;

	/** The kind of call it is an input of, so which of owner_module and owner_dynamic_input is set. */
	UPROPERTY(meta = (PythonReadOnly))
	ENiagaraScriptCallKind OwnerKind = ENiagaraScriptCallKind::Module;

	/** The module it is an input of; set only when owner_kind is Module. */
	UPROPERTY(meta = (PythonReadOnly))
	FNiagaraModuleHandle OwnerModule;

	/** The dynamic input it is an input of, whose data's target is the input one step up; set only when owner_kind is DynamicInput. */
	UPROPERTY(meta = (PythonReadOnly))
	FNiagaraDynamicInputHandle OwnerDynamicInput;

	/** Differs from the default the called script declares, so reset_input would change it. Always false for an input its script gives no default. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bCanReset = false;

	/** Differs from the parent emitter's value, so reset_input_to_base would change it. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bCanResetToBase = false;
};

/**
 * Module stacks, the modules and dynamic inputs in them and their inputs: read a stack's modules in order, add a module asset, scratch pad or
 * Set Parameters module at an exact place, enable, disable or remove a module, follow dynamic inputs, and read, set or reset inputs. A stack is
 * named by a handle read from get_system_stacks or get_emitter_stacks, a module by a handle read from get_modules or returned by the call that
 * added it, and an input by a handle read from get_inputs; an emitter is addressed by its handle, one of
 * system.get_editor_property("emitter_handles"). A handle identifies and holds no data, and names no system, so every call takes the system.
 *
 * A dynamic input is the value of an input of another call, a module or a dynamic input, and is named by a dynamic input handle. An input's
 * value names the dynamic input that supplies it (value.dynamic_input), an input's data names the call it belongs to (owner_kind with
 * owner_module or owner_dynamic_input), and a dynamic input's data names the input it supplies (target), so a chain is walked both ways. Module
 * handles and dynamic input handles are both script call handles, which the input calls take, so a dynamic input's own inputs are listed, read,
 * set and reset like a module's, to any depth. A module or dynamic input handle names its call for as long as the call is placed in its stack,
 * and an input handle its input for as long as the call is placed and its script declares the input. What the get_x_data calls return is a
 * reading: read it again after an edit. Inputs are data, so
 * one a static switch currently culls is listed and can be set like any other. An input's value is a constant, an object or a copy of a data
 * interface set with set_input_value, an HLSL expression set with set_input_expression, a new dynamic input placed with set_dynamic_input, or a
 * link to one of get_linkable_parameters set with set_input_link. A failure raises and leaves the asset unchanged. An edit is one undo step and
 * has the system recompile; it does not wait for the compile.
 */
UCLASS()
class UNiagaraEditApiStacks : public UObject
{
	GENERATED_BODY()

public:
	/** System Spawn, then System Update. */
	UFUNCTION(meta = (PythonCallable))
	TArray<FNiagaraStackHandle> GetSystemStacks(const UNiagaraSystem* System) const;

	/** Emitter Spawn, Emitter Update, Particle Spawn and Particle Update, then each event handler's and simulation stage's in order. Refused for a lightweight emitter, which has none. */
	UFUNCTION(meta = (PythonCallable))
	TArray<FNiagaraStackHandle> GetEmitterStacks(const UNiagaraSystem* System, const FNiagaraEmitterHandle& EmitterHandle) const;

	/** In execution order, counting disabled and inherited modules. */
	UFUNCTION(meta = (PythonCallable))
	TArray<FNiagaraModuleHandle> GetModules(const UNiagaraSystem* System, const FNiagaraStackHandle& Stack) const;

	/** The module's place in its stack, the script it calls and its state. Refused once the module has left the stack. */
	UFUNCTION(meta = (PythonCallable))
	FNiagaraApiModuleData GetModuleData(const UNiagaraSystem* System, const FNiagaraModuleHandle& Module) const;

	/** Every version of Script, lowest first, including hidden ones; empty for a script without versions. */
	UFUNCTION(meta = (PythonCallable))
	TArray<FNiagaraApiScriptVersion> GetScriptVersions(const UNiagaraScript* Script) const;

	/**
	 * Adds a call to Script, a module asset or one of the system's or the emitter's scratch pads, at Index in execution order, -1 appending, with
	 * its inputs set to the defaults the script declares for them. Returns the new module's handle. Version, one of get_script_versions, selects
	 * the script version, empty the exposed one. Refused when the script does not support the stack, or a simulation stage could not write a code
	 * module's outputs.
	 */
	UFUNCTION(meta = (PythonCallable, CPP_Default_Version = "()"))
	FNiagaraModuleHandle AddModule(UNiagaraSystem* System, const FNiagaraStackHandle& Stack, UNiagaraScript* Script, int32 Index, const FNiagaraApiScriptVersionId& Version, bool bShouldTransact = true);

	/**
	 * Adds a Set Parameters module, the one whose data has no script, writing each of Entries at Index in execution order, -1 appending, and
	 * returns the new module's handle. Refused with no entries, a parameter written twice, a value not of its parameter's type, or a value the
	 * module cannot be added holding, such as an object.
	 */
	UFUNCTION(meta = (PythonCallable))
	FNiagaraModuleHandle AddSetParameters(UNiagaraSystem* System, const FNiagaraStackHandle& Stack, const TArray<FNiagaraApiAssignmentEntry>& Entries, int32 Index, bool bShouldTransact = true);

	/**
	 * Has a Set Parameters module, one whose data has no script, also write Entry after its other entries. Refused for another module, an
	 * inherited one, a parameter it writes already, or a value not of the parameter's type or one the module cannot hold, such as an object.
	 */
	UFUNCTION(meta = (PythonCallable))
	void AddSetParametersEntry(UNiagaraSystem* System, const FNiagaraModuleHandle& Module, const FNiagaraApiAssignmentEntry& Entry, bool bShouldTransact = true);

	/**
	 * Stops a Set Parameters module writing Target, one of its targets, removing the value it set, and when nothing else writes Target clears
	 * what read it, as remove_module does. Removing the last entry leaves an empty module. Refused for another module, an inherited one, or a
	 * target it does not write with that type.
	 */
	UFUNCTION(meta = (PythonCallable))
	void RemoveSetParametersEntry(UNiagaraSystem* System, const FNiagaraModuleHandle& Module, const FNiagaraApiVariableDescriptor& Target, bool bShouldTransact = true);

	/** Enables or disables the whole module, including its input nodes. */
	UFUNCTION(meta = (PythonCallable))
	void SetModuleEnabled(UNiagaraSystem* System, const FNiagaraModuleHandle& Module, bool bEnabled, bool bShouldTransact = true);

	/** Removes the module and what only it used, such as its data interfaces; the script it called is kept. Refused for an inherited module. */
	UFUNCTION(meta = (PythonCallable))
	void RemoveModule(UNiagaraSystem* System, const FNiagaraModuleHandle& Module, bool bShouldTransact = true);

	/**
	 * Moves the module within its stack so it runs at Index in execution order, -1 last; the modules in between shift by one. It keeps its
	 * handle, inputs and values. Refused for an Index outside the stack, and for an inherited module, whose place a merge from its parent restores.
	 */
	UFUNCTION(meta = (PythonCallable))
	void MoveModule(UNiagaraSystem* System, const FNiagaraModuleHandle& Module, int32 Index, bool bShouldTransact = true);

	/**
	 * Every input the called script declares, a module's or a dynamic input's, its static switches included; for a Set Parameters module, one
	 * per parameter it writes. An input whose value cannot be read, such as a switch left on the call by an older version of its script, is
	 * left out.
	 */
	UFUNCTION(meta = (PythonCallable))
	TArray<FNiagaraScriptCallInputHandle> GetInputs(const UNiagaraSystem* System, const FNiagaraScriptCallHandle& ScriptCall) const;

	/** The input's name and type, the value it holds now, the call it belongs to and whether a reset would change it. */
	UFUNCTION(meta = (PythonCallable))
	FNiagaraApiInputData GetInputData(const UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input) const;

	/** The script a dynamic input calls, its version and the input whose value it is. Refused once the dynamic input is no longer placed. */
	UFUNCTION(meta = (PythonCallable))
	FNiagaraApiDynamicInputData GetDynamicInputData(const UNiagaraSystem* System, const FNiagaraDynamicInputHandle& DynamicInput) const;

	/**
	 * The constant, object or data interface the input holds, as the literal set_input_value takes. A data interface comes as a copy the system
	 * does not hold: edit it, then pass it to set_input_value. Refused for any other value mode, which get_input_data reports.
	 */
	UFUNCTION(meta = (PythonCallable))
	FNiagaraApiLiteral GetInputValue(const UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input) const;

	/**
	 * Sets the input to Value, a literal of the input's type without its static flag, in place of whatever it held. An object input takes an
	 * object literal of its class, or of None. A data interface input takes a data interface literal of its class, which is copied, so later edits
	 * to that data interface reach the input only when it is set again.
	 */
	UFUNCTION(meta = (PythonCallable))
	void SetInputValue(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, const FNiagaraApiLiteral& Value, bool bShouldTransact = true);

	/**
	 * Makes the HLSL Expression the input's value in place of whatever it held. The text is not checked: the next compile reports its errors.
	 * Refused when the editor's settings disallow custom HLSL, and for a static switch, an object or a data interface input.
	 */
	UFUNCTION(meta = (PythonCallable))
	void SetInputExpression(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, const FString& Expression, bool bShouldTransact = true);

	/**
	 * Places a call to Script, a dynamic input asset or one of the system's or the emitter's scratch pads, as the input's value in place of whatever
	 * it held, with its inputs set to the defaults the script declares, and returns its handle. Version, one of get_script_versions, selects the
	 * script version, empty the exposed one. Refused for a static switch and when the value Script returns is not of a type the input takes.
	 */
	UFUNCTION(meta = (PythonCallable, CPP_Default_Version = "()"))
	FNiagaraDynamicInputHandle SetDynamicInput(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, UNiagaraScript* Script, const FNiagaraApiScriptVersionId& Version, bool bShouldTransact = true);

	/**
	 * The parameters the input can read, each of a type it takes: engine constants, the system's user parameters, what the stacks that have run by
	 * the time its module does write, and parameter collections. Empty for a static switch.
	 */
	UFUNCTION(meta = (PythonCallable))
	TArray<FNiagaraApiVariableDescriptor> GetLinkableParameters(const UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input) const;

	/**
	 * Has the input read Parameter in place of whatever it held; like a parameter dropped on the stack input, it need not be one of
	 * get_linkable_parameters. Linking it to the parameter its script reads by default leaves it on that default. Refused for a static switch and
	 * for a parameter whose type the input cannot take.
	 */
	UFUNCTION(meta = (PythonCallable))
	void SetInputLink(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, const FNiagaraApiVariableDescriptor& Parameter, bool bShouldTransact = true);

	/** Returns the input to the default the called script declares, not to the parent emitter's value. Changes nothing when can_reset is false. */
	UFUNCTION(meta = (PythonCallable))
	void ResetInput(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, bool bShouldTransact = true);

	/** Returns the input of an inherited emitter's module to the parent emitter's value. Changes nothing when can_reset_to_base is false. */
	UFUNCTION(meta = (PythonCallable))
	void ResetInputToBase(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, bool bShouldTransact = true);
};
