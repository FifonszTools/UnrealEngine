// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AutoRTFM/Defines.h"
#include "BPVerseInteropBindingRules.h"
#include "CoreMinimal.h"

class FProperty;

class UFunction;
class UObject;

namespace uLang
{
class CDefinition;
class CFunction;
class CSourceProject;
class CTypeBase;
}

/**
 * Reflection-driven access to UE types from Verse.
 *
 * Any UE module can be brought into Verse scope with `using { /Script/<Module> }`, and any content directory with
 * `using { /<Root>/<Dir> }`. Nothing is declared ahead of time: when the compiler looks a name up in one of those
 * scopes and misses, the definition is built on the spot from the module's UCLASS/USTRUCT/UFUNCTION/UPROPERTY data,
 * or the Blueprint asset of that name is loaded and its generated class bound the same way.
 *
 *   using { /Script/Engine }
 *   using { /Game/Blueprints }
 *
 *   cube_actor := class(actor):
 *       Mesh : static_mesh_component = static_mesh_component{}
 *       Flip(Target:BP_Flip_Actor):void = Target.Flip(Self, 1)
 *
 * A reflected type is bound to the existing UClass or UScriptStruct, so no C++ glue is generated for it: the Solaris
 * backend resolves members by their UE names and calls UFunctions with the standard UE calling convention, exactly
 * like Blueprint does. Native types take their UE object name in Verse spelling (`Actor` -> `actor`,
 * `StaticMeshComponent` -> `static_mesh_component`, `ECollisionChannel` -> `e_collision_channel`), which keeps UHT's
 * per-module uniqueness; a Blueprint class takes its asset name as is; functions, properties and enumerators keep
 * their UE names. `UBlueprintFunctionLibrary` classes become modules of static functions. A UEnum is a Verse enum
 * bound to it, with Blueprint's view of the enumerators (no hidden entries, no `_MAX`) and the UEnum's own values;
 * `int32` and `int64` storage is converted at the boundary, Verse keeping a byte.
 *
 * A function's inputs are its Verse parameters. Its return value and its output parameters (non-const references,
 * `UPARAM(ref)` ones included) are its results, return value first: one result is returned as is, several as a
 * `tuple`. So `void GetActorBounds(bool, FVector& Origin, FVector& Extent, bool)` is `GetActorBounds(..):tuple(vector, vector)`
 * and `void Increment(UPARAM(ref) int32& Value)` is `Increment(Value:int32_t):int32_t`. A pure function whose bool return
 * value guards its outputs is `<decides>` with the outputs as results, Blueprint's success pin as Verse failure:
 * `bool LinePlaneIntersection(.., float& T, FVector& Point)` is `LinePlaneIntersection(..)<decides>:tuple(float32_t, vector)`.
 *
 * What is exposed mirrors what Blueprint sees: BlueprintCallable/BlueprintPure functions and Blueprint events, and
 * BlueprintVisible/Edit properties. Members whose types Verse cannot represent yet are skipped. Since definitions
 * exist only for the names the source reaches, the cost scales with what the Verse code touches and never with the
 * size of Engine.
 *
 * A Blueprint class Verse binds to is not watched. The provider records, per asset it binds, the Verse packages that
 * imported it and a token for the state it bound against, and the next Verse build compares the tokens and rebuilds
 * the packages whose view of the asset changed. A Blueprint that loads before a Verse class it references exists gets a placeholder for it
 * (FLinkerLoad::TryCreatePlaceholderClassImport); the next Verse build reinstances the placeholder onto the real
 * class, and the provider resolves the placeholder to the class's definition meanwhile.
 */
namespace Verse::ScriptReflection
{
	/**
	 * Whether a definition is a UE type the binding exposed, while `verse.UObjectBinding` is on. The Verse path registry
	 * records no edge to such a type: it holds Verse accessibility, which a UE type does not have. Always false in a build
	 * without the Verse compiler, which materializes nothing.
	 */
	AUTORTFM_DISABLE bool IsBoundUObjectType(const uLang::CDefinition& Definition);

#if WITH_VERSE_COMPILER
	AUTORTFM_DISABLE_BEGIN

	/** Installs the compiler hooks the reflection binding uses. Called from the Solaris module's startup and shutdown. */
	void Startup();
	void Shutdown();

	/**
	 * Whether a Blueprint or asset has changed since Verse code bound to it. Until the next build rebuilds the Verse
	 * packages that import it, that code runs against the state it was built for.
	 */
	bool HasStaleBindings();

	/**
	 * Adds one empty External package per loaded UE module (`Script/<Module>` at `/Script/<Module>`) and per mounted
	 * content root (`Content/<Root>` at `/<Root>`) to the project, plus an umbrella package that depends on all of them,
	 * and makes every source package that imports a module or a content path depend on the package it names and on
	 * the umbrella. Must be called after all source packages have been added to the project. Returns the Verse package
	 * names added; the caller must register them with the runtime's compiled package registry before building, as with
	 * any other external package. Adds nothing while Verse UObject binding is off.
	 */
	TArray<FName> AddScriptPackagesToProject(uLang::CSourceProject& SourceProject);

	/**
	 * The UE object a definition materialized from reflection stands for: the UClass or UScriptStruct of a class, the
	 * UEnum of an enum, the UClass whose static functions a module exposes, or the asset a content directory's data
	 * definition stands for (a value asset, e.g. a static mesh). Null for any other definition, including
	 * everything declared in generated or hand-written Verse.
	 */
	UObject* FindReflectedObject(const uLang::CDefinition& Definition);

	/** Name of the synthesized Verse package for a UE module, e.g. "Script/Engine". */
	FString GetPackageName(FName ModuleName);

	/** Verse path of the synthesized package for a UE module, e.g. "/Script/Engine". */
	FString GetVersePath(FName ModuleName);

	/**
	 * The delegate operation a reflected function stands for, if it is one (Verse::BPVerseInterop::EDelegateOperation:
	 * the extension methods of a dynamic delegate type). Such a function has no UFunction of its own.
	 */
	TOptional<BPVerseInterop::EDelegateOperation> FindDelegateOperation(const uLang::CFunction& Function);

	/** The Verse type a UE property is declared as, by the same rules that declared it; null when it has none or no build is in progress. */
	const uLang::CTypeBase* GetVerseType(const FProperty& Property);

	AUTORTFM_DISABLE_END
#endif // WITH_VERSE_COMPILER
}
