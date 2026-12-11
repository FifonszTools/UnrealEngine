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

	/** The value it holds now, as the native input operations read it: its mode, and the constant, object, expression HLSL or dynamic input call the mode names. */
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
 * one a static switch currently culls is listed and can be set like any other. An input value that is neither a constant nor an object is
 * reported by its mode, with the parameter a link reads and the HLSL of an expression; a link, a dynamic input or a data interface can be
 * replaced or reset here, not authored. A failure raises and leaves the asset unchanged. An edit is one undo step and has the system recompile;
 * it does not wait for the compile.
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

	/** The constant or object the input holds, as the literal set_input_value takes. Refused for any other value mode, which get_input_data reports. */
	UFUNCTION(meta = (PythonCallable))
	FNiagaraApiLiteral GetInputValue(const UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input) const;

	/**
	 * Sets the input to Value, a literal of the input's type without its static flag, in place of whatever it held. An object input takes an
	 * object literal of its class, or of None. Refused for a data interface input.
	 */
	UFUNCTION(meta = (PythonCallable))
	void SetInputValue(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, const FNiagaraApiLiteral& Value, bool bShouldTransact = true);

	/** Returns the input to the default the called script declares, not to the parent emitter's value. Changes nothing when can_reset is false. */
	UFUNCTION(meta = (PythonCallable))
	void ResetInput(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, bool bShouldTransact = true);

	/** Returns the input of an inherited emitter's module to the parent emitter's value. Changes nothing when can_reset_to_base is false. */
	UFUNCTION(meta = (PythonCallable))
	void ResetInputToBase(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, bool bShouldTransact = true);
};
