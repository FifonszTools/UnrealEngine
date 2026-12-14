// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#include "Engine/EngineTypes.h"
#include "ToolsetRegistry/ToolsetDefinition.h"

#include "ActorToolset.generated.h"

class UBlueprint;
class UMaterialInterface;
class UPrimitiveComponent;
struct FSubobjectData;
struct FSubobjectDataHandle;
class USubobjectDataSubsystem;

/** What collision queries test against for one primitive component, as returned by UActorToolset::GetPhysicsBodies. */
USTRUCT(meta = (PythonType))
struct FComponentPhysicsBody
{
	GENERATED_BODY()

	/** The component this entry describes. */
	UPROPERTY(meta = (PythonReadOnly))
	TObjectPtr<UPrimitiveComponent> Component = nullptr;

	/** False when the component has nothing in the physics scene, so no trace, sweep or overlap can hit it. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bHasPhysicsBody = false;

	/**
	 * The world space bounds of all the component's bodies together, which can differ from the bounds of what is drawn.
	 * Unset when the component has no body, or none with a shape.
	 */
	UPROPERTY(meta = (PythonReadOnly))
	TOptional<FBox> BodyBounds;

	/**
	 * NoCollision means no query can hit the component, even when it has a body:
	 * in an editor world a mesh with collision disabled keeps a body that ignores every channel.
	 */
	UPROPERTY(meta = (PythonReadOnly))
	TEnumAsByte<ECollisionEnabled::Type> CollisionEnabled = ECollisionEnabled::NoCollision;

	/** The component's response to the Visibility channel, which LevelToolset.TraceWorld and SweepWorld use by default. */
	UPROPERTY(meta = (PythonReadOnly))
	TEnumAsByte<ECollisionResponse> VisibilityResponse = ECR_Ignore;
};

/**
 * Provides tools for inspecting and modifying actors, including their transforms, labels,
 * parent-child relationships, and components.
 */
UCLASS(BlueprintType, MinimalAPI)
class UActorToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	/**
	 * Returns the actor's human friendly name as it appears in the editor.
	 * @param Actor The actor to query.
	 * @return The label for the actor.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ActorToolset")
	static FString GetLabel(AActor* Actor);

	/**
	 * Sets the human-friendly name of the actor, without surrounding whitespace. Raises if the label is
	 * empty, "None", or too long.
	 * @param Actor The actor to modify.
	 * @param Label The new name for the actor.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"), Category = "ActorToolset")
	static void SetLabel(AActor* Actor, const FString& Label);

	/**
	 * Returns the list of Actor tags on an actor.
	 * @param Actor The actor to query.
	 * @return The Actor tags on the actor as strings.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ActorToolset")
	static TArray<FString> GetTags(AActor* Actor);

	/**
	 * Returns whether an actor has a specific Actor tag.
	 * @param Actor The actor to query.
	 * @param Tag The Actor tag to check for.
	 * @return True if the actor has the Actor tag, False otherwise.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ActorToolset")
	static bool HasTag(AActor* Actor, const FString& Tag);

	/**
	 * Adds an Actor tag to an actor.
	 * @param Actor The actor to modify.
	 * @param Tag The Actor tag to add.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"), Category = "ActorToolset")
	static void AddTag(AActor* Actor, const FString& Tag);

	/**
	 * Removes an Actor tag from an actor.
	 * @param Actor The actor to modify.
	 * @param Tag The Actor tag to remove.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"), Category = "ActorToolset")
	static void RemoveTag(AActor* Actor, const FString& Tag);

	/**
	 * Returns the position, rotation, and scale of an actor.
	 * @param Actor The actor to query.
	 * @return The world space actor transform. For an actor in a blueprint, its default root
	 *         component transform instead.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ActorToolset")
	static FTransform GetActorTransform(AActor* Actor);

	/**
	 * Returns whether the editor prevents an actor from being moved: its Lock Actor Movement setting is on, or it is
	 * locked by something else such as a level instance that is not being edited. SetActorTransform,
	 * SetComponentTransform and LookAt raise for such an actor.
	 * @param Actor The actor to query.
	 * @return True if the actor is locked against movement.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read", PythonCallable), Category = "ActorToolset")
	static bool IsMovementLocked(AActor* Actor);

	/**
	 * Locks an actor against movement in the editor, or unlocks it: the Lock Actor Movement setting.
	 * Raises if the actor stays locked after unlocking because something else locks it, such as a level
	 * instance, HLOD or data layer actor, and leaves it as it was.
	 * @param Actor The actor to lock or unlock. Must be in a level, not a blueprint's defaults.
	 * @param bLocked True to lock the actor, false to unlock it.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write", PythonCallable), Category = "ActorToolset")
	static void SetMovementLocked(AActor* Actor, bool bLocked);

	/**
	 * Returns what collision queries test against for each primitive component of an actor: whether it has a physics body,
	 * where that body is, whether its collision is enabled, and its response to the Visibility channel.
	 * Call it when a trace or sweep misses an actor it should hit.
	 * @param Actor The actor to query.
	 * @return One entry per primitive component, empty when the actor has none.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read", PythonCallable), Category = "ActorToolset")
	static TArray<FComponentPhysicsBody> GetPhysicsBodies(AActor* Actor);

	/**
	 * Updates the position, rotation, and/or scale of an actor. Anything not provided keeps its
	 * current value.
	 * @param Actor The actor to modify.
	 * @param Translation The new position, or unset to keep the current one.
	 * @param Rotation The new rotation, or unset to keep the current one.
	 * @param Scale The new scale, or unset to keep the current one.
	 * @param bWorldSpace True means the values are in world space. False means relative to parent.
	 *        Has no effect on actors in blueprints, which only have a default relative transform.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"), Category = "ActorToolset")
	static void SetActorTransform(
		AActor* Actor, TOptional<FVector> Translation, TOptional<FRotator> Rotation, TOptional<FVector> Scale,
		bool bWorldSpace = true);

	/**
	 * Returns the position, rotation, and scale of a scene component.
	 * @param Component The component to query. Can be the actor's root component or any other
	 *        component in its hierarchy.
	 * @return The world space component transform. For a component in a blueprint, the transform
	 *         relative to the actor.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ActorToolset")
	static FTransform GetComponentTransform(USceneComponent* Component);

	/**
	 * Updates the position, rotation, and/or scale of a scene component. Anything not provided keeps
	 * its current value.
	 * @param Component The component to modify. Can be the actor's root component or any other
	 *        component in its hierarchy.
	 * @param Translation The new position, or unset to keep the current one.
	 * @param Rotation The new rotation, or unset to keep the current one.
	 * @param Scale The new scale, or unset to keep the current one.
	 * @param bWorldSpace True means the values are in world space, or for a blueprint's default
	 *        component, relative to the actor. False means relative to the component's immediate
	 *        attach parent, which may itself be offset from the actor's origin.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"), Category = "ActorToolset")
	static void SetComponentTransform(
		USceneComponent* Component, TOptional<FVector> Translation, TOptional<FRotator> Rotation,
		TOptional<FVector> Scale, bool bWorldSpace = true);

	/**
	 * Rotates an actor so its forward vector points at a world-space position.
	 * @param Actor The actor to rotate.
	 * @param Target The world-space position to face.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"), Category = "ActorToolset")
	static void LookAt(AActor* Actor, const FVector& Target);

	/**
	 * Returns the root component of an actor, if any.
	 * @param Actor The actor to query.
	 * @return The actor's root SceneComponent, or None if it has no root component.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ActorToolset")
	static USceneComponent* GetRootComponent(AActor* Actor);

	/**
	 * Returns the actor that owns the specified component.
	 * @param Component The component to query.
	 * @return The actor that owns this component.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ActorToolset")
	static AActor* GetComponentActor(UActorComponent* Component);

	/**
	 * Returns the parent component that this component is attached to, if any.
	 * @param Component The scene component to query.
	 * @return The parent SceneComponent if attached to one, otherwise None.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ActorToolset")
	static USceneComponent* GetParentComponent(USceneComponent* Component);

	/**
	 * Sets the parent for the specified scene component.
	 *
	 * For blueprint actors, passing a component as the parent of the root promotes it to the
	 * scene root, making the current root a child of it. If the current root is a
	 * DefaultSceneRoot, Unreal will automatically remove it.
	 *
	 * @param Component The scene component to modify.
	 * @param Parent The new parent component. None will detach the component from its current parent.
	 *     Raises if the reparent fails, for example if it would attach a component to itself or to one of its
	 *     own descendants.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"), Category = "ActorToolset")
	static void SetParentComponent(USceneComponent* Component, USceneComponent* Parent = nullptr);

	/**
	 * Returns the bounding box of an actor.
	 * @param Actor The actor to query.
	 * @return The world space bounding box for the actor.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ActorToolset")
	static FBox GetActorBounds(AActor* Actor);

	/**
	 * Returns the components that an actor contains.
	 * @param Actor The actor to query.
	 * @param ComponentType If set, will only return components of this type.
	 * @param bIncludeEditorOnly Whether to include editor-only components, such as sprites and arrows,
	 *        which the cooker leaves out of the game.
	 * @return The components in the actor.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read", PythonCallable), Category = "ActorToolset")
	static TArray<UActorComponent*> GetComponents(
		AActor* Actor, UClass* ComponentType = nullptr, bool bIncludeEditorOnly = true);

	/**
	 * Returns the materials a component draws with, including those its slots don't list, such as Nanite,
	 * landscape and overlay materials.
	 * @param Component The component to query.
	 * @return Its materials, without duplicates. Raises for a null component or a class default object.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read", PythonCallable), Category = "ActorToolset")
	static TArray<UMaterialInterface*> GetUsedMaterials(UPrimitiveComponent* Component);

	/**
	 * Adds a component to an actor instance or blueprint.
	 * @param Owner The actor blueprint, instance, or SceneComponent to add to.
	 * @param ComponentType The type of component to add.
	 * @param Name The name of the new component.
	 * @return The newly added actor component.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write", PythonCallable), Category = "ActorToolset")
	static UActorComponent* AddComponent(UObject* Owner, UClass* ComponentType, const FString& Name);

	/**
	 * Removes a component from an actor instance or blueprint. Raises, saying why, if the component can't be
	 * removed, as a blueprint's DefaultSceneRoot can't (see AddComponent for replacing it). If graph nodes
	 * still use a removed blueprint component, the blueprint fails to compile and the error names them and the
	 * compiler's messages; the component stays removed.
	 * @param Component The component to remove.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"), Category = "ActorToolset")
	static void RemoveComponent(UActorComponent* Component);

	/**
	 * Returns a human-readable text diff between two actors.
	 *
	 * Compares the actors' classes, top-level properties, and per-component class and top-level
	 * properties.
	 *
	 * @param OldActor The actor whose state is the old side of the diff.
	 * @param NewActor The actor whose state is the new side of the diff.
	 * @return A line diff string. Empty when the actors are identical.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ActorToolset")
	static FString Diff(AActor* OldActor, AActor* NewActor);

	/**
	 * Returns a JSON-safe canonical form of an actor (or a Blueprint's CDO) for diffing.
	 *
	 * Captures the actor's class, its top-level properties, and each component's class and
	 * top-level properties. References to the actor itself (path or label) are normalized to
	 * "<actor>", and for Blueprint CDOs the generated class path is normalized to "<class>" and
	 * the reported class becomes the parent native class, so two CDOs from structurally
	 * identical Blueprints produce identical output despite their unique generated-class paths.
	 *
	 * @param Actor The actor or Blueprint CDO to canonicalize.
	 * @return The canonical state, as a JSON formatted string.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read", PythonCallable), Category = "ActorToolset")
	static FString GetCanonicalActorState(AActor* Actor);

private:
	/** Context resolved from a component: its owning Blueprint (if any) and CDO/instance actor. */
	struct FBlueprintActorContext
	{
		UBlueprint* Blueprint = nullptr;
		AActor* Actor = nullptr;
	};

	/** Returns the USubobjectDataSubsystem engine subsystem. */
	static USubobjectDataSubsystem* Sds();

	/** Populates OutHandles with the subobject handles for an actor instance or Blueprint CDO. */
	static void GetSubobjectHandles(AActor* Actor, TArray<FSubobjectDataHandle>& OutHandles);

	/**
	 * Returns the Blueprint and CDO/instance actor that own Component, handling both scene
	 * instances and blueprints. For a scene instance component, the Blueprint is null and the
	 * actor is the owning actor. For a blueprint component, both the Blueprint and its CDO actor
	 * are returned.
	 */
	static FBlueprintActorContext GetBlueprintActorContext(UActorComponent* Component);

	/** Returns the CDO for a Blueprint, or nullptr if it has none. */
	static UObject* GetDefaultObjectForBlueprint(UBlueprint* Blueprint);

	/**
	 * Composes a blueprint component template's relative transform up through its attach chain,
	 * returning its transform relative to the actor.
	 *
	 * Component templates on a Blueprint's default object have no attach parent pointer set, so
	 * the component's own world transform can't be used for this - it just returns the same
	 * value as its relative transform. The attach chain has to be walked manually via
	 * GetParentComponent (which resolves parents through the SubobjectDataSubsystem instead).
	 */
	static FTransform ComponentTransformRelativeToActor(USceneComponent* Component);

	/** Returns why the editor will not delete the subobject, as the rest of a sentence about it. */
	static FString DescribeWhyNotDeletable(const FSubobjectData& Data, const UBlueprint* Blueprint);

	/**
	 * Returns a description of each node in Blueprint's graphs that a component deletion leaves broken: those
	 * fed by the component variable VariableName, and events bound to the component.
	 */
	static TArray<FString> FindNodesUsingComponent(UBlueprint* Blueprint, FName VariableName);

	friend class FActorToolsetSpec;
};
