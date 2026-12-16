// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "EditorSubsystem.h"
#include "Internationalization/Text.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "SubsonicEventCollectionEditorSubsystem.generated.h"

class UScriptStruct;
class USoundControlBusMix;
class USoundWave;

namespace UE::Subsonic
{
	class USubsonicEventCollection;

	USTRUCT(meta = (PythonType))
	struct FSubsonicActionTypeDescription
	{
		GENERATED_BODY()

		UPROPERTY(meta = (PythonReadOnly))
		TObjectPtr<UScriptStruct> Type;

		/** The name the Add Action menu shows, such as "Play Source". */
		UPROPERTY(meta = (PythonReadOnly))
		FText DisplayName;

		/** The Add Action menu group, such as "Generator Source". */
		UPROPERTY(meta = (PythonReadOnly))
		FString Category;
	};

	USTRUCT(meta = (PythonType))
	struct FSubsonicAudioHandleSlotDescription
	{
		GENERATED_BODY()

		/** The action member that addresses an audio object, such as "Handle". */
		UPROPERTY(meta = (PythonReadOnly))
		FName MemberPath;

		/** The kind of audio object it addresses, such as a Source. */
		UPROPERTY(meta = (PythonReadOnly))
		TObjectPtr<UScriptStruct> HandleType;

		/** The audio object's name. None until one is set with SetActionAudioHandle; the action does nothing without it. */
		UPROPERTY(meta = (PythonReadOnly))
		FName HandleName;
	};

	/** A parameter of a collection or an event. */
	USTRUCT(meta = (PythonType))
	struct FSubsonicParameterDescription
	{
		GENERATED_BODY()

		UPROPERTY(meta = (PythonReadOnly))
		FName Name;

		/** The value type; for an array or a set, the type of its elements. */
		UPROPERTY(meta = (PythonReadOnly))
		EPropertyBagPropertyType Type = EPropertyBagPropertyType::None;

		/** The path of the class an object type holds, or of the struct a Struct type holds. Empty for other types. */
		UPROPERTY(meta = (PythonReadOnly))
		FString TypeObject;

		/** None for a single value, else Array or Set. */
		UPROPERTY(meta = (PythonReadOnly))
		EPropertyBagContainerType ContainerType = EPropertyBagContainerType::None;

		/** The default value, exported as text in the format SetParameterValue imports. */
		UPROPERTY(meta = (PythonReadOnly))
		FString Value;

		/** A public parameter is set at runtime and ships; a private one is a constant the editor copies into what binds it. */
		UPROPERTY(meta = (PythonReadOnly))
		bool bIsPublic = false;

		/** Defined only by a parent collection, or by an inherited event, so it is read-only here. */
		UPROPERTY(meta = (PythonReadOnly))
		bool bIsInherited = false;

		/** The parent collection an inherited parameter comes from. Empty for a local one. */
		UPROPERTY(meta = (PythonReadOnly))
		FString InheritedFrom;
	};

	/** A binding an edit removed: one the parameter it named can no longer drive, or one a new binding supplies the value of. */
	USTRUCT(meta = (PythonType))
	struct FSubsonicRemovedBinding
	{
		GENERATED_BODY()

		/** The collection whose action held the binding: the edited one, or a loaded collection that inherits from it. */
		UPROPERTY(meta = (PythonReadOnly))
		TObjectPtr<USubsonicEventCollection> Collection;

		UPROPERTY(meta = (PythonReadOnly))
		FName EventName;

		UPROPERTY(meta = (PythonReadOnly))
		int32 ActionIndex = INDEX_NONE;

		UPROPERTY(meta = (PythonReadOnly))
		FName PropertyPath;

		UPROPERTY(meta = (PythonReadOnly))
		FName ParameterName;
	};

	/** Where a binding's parameter is found: on the action's event, on the collection or a parent collection, or nowhere. */
	UENUM(meta = (PythonType))
	enum class ESubsonicParameterLevel : uint8
	{
		None,
		Event,
		Collection
	};

	USTRUCT(meta = (PythonType))
	struct FSubsonicActionDescription
	{
		GENERATED_BODY()

		UPROPERTY(meta = (PythonReadOnly))
		TObjectPtr<UScriptStruct> Type;

		UPROPERTY(meta = (PythonReadOnly))
		FText DisplayName;

		UPROPERTY(meta = (PythonReadOnly))
		bool bIsEnabled = true;

		/**
		 * The action has no type: its type wasn't found when the collection loaded, or it was added empty.
		 * SetActionProperty, SetActionAudioHandle and the binding functions refuse it; SetAction
		 * replaces it, and the other functions move, copy, disable or remove it as any action. The engine doesn't keep a
		 * missing type's name; the load log names the asset.
		 */
		UPROPERTY(meta = (PythonReadOnly))
		bool bFailedToLoad = false;

		/** Editable properties, exported as text. A struct's text names its members, which SetActionProperty can address. */
		UPROPERTY(meta = (PythonReadOnly))
		TMap<FName, FString> Properties;

		/** Property path to the parameter it is bound to. */
		UPROPERTY(meta = (PythonReadOnly))
		TMap<FName, FName> Bindings;

		/** Property path to where the parameter of its binding is found. None when no parameter can drive it. */
		UPROPERTY(meta = (PythonReadOnly))
		TMap<FName, ESubsonicParameterLevel> BindingLevels;

		/** The audio objects the action addresses, such as the Source a Play Source plays on. */
		UPROPERTY(meta = (PythonReadOnly))
		TArray<FSubsonicAudioHandleSlotDescription> AudioHandles;

		/** An Activate Mix's instanced mix (see GetInstancedMix): its editable properties, such as MixStages, exported as text. Empty for any other action. */
		UPROPERTY(meta = (PythonReadOnly))
		TMap<FName, FString> InstancedMixProperties;
	};

	USTRUCT(meta = (PythonType))
	struct FSubsonicEventDescription
	{
		GENERATED_BODY()

		UPROPERTY(meta = (PythonReadOnly))
		FName Name;

		/** A private event runs only from this collection's own actions, not from Blueprint or code. */
		UPROPERTY(meta = (PythonReadOnly))
		bool bIsPublic = true;

		/** Defined only by a parent collection, so it is read-only here until overridden. */
		UPROPERTY(meta = (PythonReadOnly))
		bool bIsInherited = false;

		/** Defined locally and by a parent collection. */
		UPROPERTY(meta = (PythonReadOnly))
		bool bIsOverridden = false;

		/** The parent collection an inherited event comes from. Empty for a local event. */
		UPROPERTY(meta = (PythonReadOnly))
		FString InheritedFrom;

		UPROPERTY(meta = (PythonReadOnly))
		FText Description;

		/** The event's own parameters, sorted by name. */
		UPROPERTY(meta = (PythonReadOnly))
		TArray<FSubsonicParameterDescription> Parameters;

		UPROPERTY(meta = (PythonReadOnly))
		TArray<FSubsonicActionDescription> Actions;
	};

	/** An audio handle the collection shows, what the editor calls an audio object, such as a Source. */
	USTRUCT(meta = (PythonType))
	struct FSubsonicAudioHandleDescription
	{
		GENERATED_BODY()

		UPROPERTY(meta = (PythonReadOnly))
		FName Name;

		/** The kind of audio object, such as a Source. */
		UPROPERTY(meta = (PythonReadOnly))
		TObjectPtr<UScriptStruct> HandleType;

		UPROPERTY(meta = (PythonReadOnly))
		TArray<FName> Tags;

		UPROPERTY(meta = (PythonReadOnly))
		FText Description;

		/** This collection declares it, so it can rename it and edit its tags and description. */
		UPROPERTY(meta = (PythonReadOnly))
		bool bIsLocal = false;

		/** The parent collection that declares an inherited audio handle. Empty for a local one. */
		UPROPERTY(meta = (PythonReadOnly))
		FString DeclaredBy;
	};

	USTRUCT(meta = (PythonType))
	struct FSubsonicEventCollectionDescription
	{
		GENERATED_BODY()

		UPROPERTY(meta = (PythonReadOnly))
		FString Asset;

		/** Collections this one directly inherits events and parameters from. */
		UPROPERTY(meta = (PythonReadOnly))
		TArray<TObjectPtr<USubsonicEventCollection>> Parents;

		/** Local and inherited collection parameters, sorted by name. Audio handles are listed in AudioHandles. */
		UPROPERTY(meta = (PythonReadOnly))
		TArray<FSubsonicParameterDescription> Parameters;

		/** Local and inherited audio handles, what the editor calls audio objects, sorted by name. */
		UPROPERTY(meta = (PythonReadOnly))
		TArray<FSubsonicAudioHandleDescription> AudioHandles;

		/** Local and inherited events, sorted by name. */
		UPROPERTY(meta = (PythonReadOnly))
		TArray<FSubsonicEventDescription> Events;

		/** The event the Content Browser's play button plays, or None (see SetBrowserPreviewEvent). */
		UPROPERTY(meta = (PythonReadOnly))
		FName BrowserPreviewEvent;

		/** Whether the Content Browser preview stops by itself after BrowserPreviewTimeout seconds. */
		UPROPERTY(meta = (PythonReadOnly))
		bool bBrowserPreviewTimeoutEnabled = false;

		/** How long the Content Browser preview plays while bBrowserPreviewTimeoutEnabled is set; zero never stops it. */
		UPROPERTY(meta = (PythonReadOnly))
		float BrowserPreviewTimeout = 0.0f;
	};

	/** How serious a validation finding is. */
	UENUM(meta = (PythonType))
	enum class ESubsonicValidationSeverity : uint8
	{
		Info,
		Warning,
		Error
	};

	/** One validation finding on a collection, located by event, action and parameter where it has them. */
	USTRUCT(meta = (PythonType))
	struct FSubsonicValidationFinding
	{
		GENERATED_BODY()

		/** Only an Error fails the asset's data validation; the editor marks rows for Warnings and Errors, and drops Info. */
		UPROPERTY(meta = (PythonReadOnly))
		ESubsonicValidationSeverity Severity = ESubsonicValidationSeverity::Warning;

		UPROPERTY(meta = (PythonReadOnly))
		FText Message;

		/** None for a finding about the collection as a whole. */
		UPROPERTY(meta = (PythonReadOnly))
		FName EventName;

		/** The action's index within EventName, or -1 for a finding about the event or the collection. */
		UPROPERTY(meta = (PythonReadOnly))
		int32 ActionIndex = INDEX_NONE;

		UPROPERTY(meta = (PythonReadOnly))
		FName ParameterName;

		/** Names the check that made the finding, such as "StaleBinding", so a script can filter without matching messages. */
		UPROPERTY(meta = (PythonReadOnly))
		FName ProducerId;
	};

	/** A parameter a source parameter store can set: one of the sound's inputs or a built-in, not set yet. */
	USTRUCT(meta = (PythonType))
	struct FSubsonicSourceParameterCandidate
	{
		GENERATED_BODY()

		UPROPERTY(meta = (PythonReadOnly))
		FName Name;

		/** The menu group it is listed under, such as Default for a built-in. */
		UPROPERTY(meta = (PythonReadOnly))
		FName Group;

		UPROPERTY(meta = (PythonReadOnly))
		EPropertyBagPropertyType Type = EPropertyBagPropertyType::None;

		UPROPERTY(meta = (PythonReadOnly))
		EPropertyBagContainerType ContainerType = EPropertyBagContainerType::None;

		/** The path of the class an object type holds. Empty for other types. */
		UPROPERTY(meta = (PythonReadOnly))
		FString TypeObject;
	};

	/**
	 * Scriptable Subsonic Event Collection authoring. Each edit is one undoable transaction that updates loaded child
	 * collections and any open Event Collection Editor. Events are addressed by name and actions by their index within
	 * an event. Inherited events are read-only until overridden.
	 */
	UCLASS()
	class USubsonicEventCollectionEditorSubsystem : public UEditorSubsystem
	{
		GENERATED_BODY()

	public:
		/** Creates a new, empty Subsonic Event Collection at PackagePath/AssetName. PackagePath may be an internal or virtual path. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		USubsonicEventCollection* CreateEventCollection(const FString& PackagePath, const FString& AssetName);

		/** Describes the collection: its parents, and every local and inherited event with its actions. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		FSubsonicEventCollectionDescription DescribeEventCollection(USubsonicEventCollection* Collection);

		/** Adds an empty, public event. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void AddEvent(USubsonicEventCollection* Collection, FName EventName);

		/** Renames a local event. Blueprint nodes and child collections that refer to the old name are not updated. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void RenameEvent(USubsonicEventCollection* Collection, FName EventName, FName NewEventName);

		/** Removes a local event. Removing an override reverts the event to the inherited one. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void RemoveEvent(USubsonicEventCollection* Collection, FName EventName);

		/** Copies an inherited event into this collection so it can be edited here. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void OverrideInheritedEvent(USubsonicEventCollection* Collection, FName EventName);

		/** Sets whether a local event is public, so Blueprint and code can execute it, or private to this collection's actions. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetEventPublic(USubsonicEventCollection* Collection, FName EventName, bool bIsPublic);

		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetEventDescription(USubsonicEventCollection* Collection, FName EventName, const FText& Description);

		/** Returns the action types the Add Action menu offers, with the names and groups it shows them under. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FSubsonicActionTypeDescription> GetActionTypes();

		/**
		 * Adds a default action of ActionType to a local event at InsertIndex, or at the end when InsertIndex is -1, and returns its
		 * index. An action that addresses an audio object, such as Play Source, starts without one and does nothing until
		 * SetActionAudioHandle names it.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		int32 AddAction(USubsonicEventCollection* Collection, FName EventName, UScriptStruct* ActionType, int32 InsertIndex = -1);

		/**
		 * Returns a copy of an action of a local or inherited event, including its bindings. An instanced object it holds, such
		 * as an instanced mix, is the collection's own, not a copy; change it through SetAction, which copies it, or edit an
		 * instanced mix through GetInstancedMix.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		FInstancedStruct GetAction(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex);

		/**
		 * Replaces an action of a local event with Action, which may be of another action type. A Play Source's sounds are conformed as the editor does.
		 * Raises for a Single mode wave that Action changes when it is not an exact SoundWave, which a sound container doesn't hold, and for a MetaSound
		 * the action can't play, which SetMetaSound refuses, unless a binding of Action can supply the wave or the MetaSound.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetAction(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, const FInstancedStruct& Action);

		/**
		 * Sets one property of an action of a local event from text, in the format DescribeEventCollection exports. PropertyPath is
		 * dot-qualified and may index arrays, as in "MaxCount" or "Context.Sound.Container.SoundData[0].EntryData.Volume".
		 * To change which sound a Play Source or a Play Sound plays, use SetContainerSound and the other Sound functions; to
		 * change the audio object, SetActionAudioHandle.
		 * A path a binding supplies is refused, as is an entry's playback value while a binding supplies the entry's wave, which
		 * holds the entry's values at their defaults.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetActionProperty(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName PropertyPath, const FString& Value);

		/**
		 * Names the audio object an action addresses, such as the Source a Play Source plays on. A new name adds the object to
		 * the collection, and the name of an existing object of the same kind picks it; blank clears it.
		 * MemberPath picks the member when the action addresses more than one (see AudioHandles in DescribeEventCollection).
		 * The name is stored as a parameter name, so spaces and punctuation become underscores; AudioHandles shows it as stored.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetActionAudioHandle(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, const FString& HandleName, FName MemberPath = NAME_None);

		/** Returns the names of the collection's audio objects of HandleType, its own and inherited ones, so actions can share them. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FName> GetAudioHandleNames(USubsonicEventCollection* Collection, UScriptStruct* HandleType);

		/** Moves an action so it ends up at TargetIndex in TargetEventName, a local event that may be the one it is in. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void MoveAction(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName TargetEventName, int32 TargetIndex);

		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void RemoveAction(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex);

		/** Disabled actions are kept but skipped when the event executes. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetActionEnabled(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, bool bIsEnabled);

		// Structure

		/**
		 * Makes Collection inherit Parent's events and parameters, after its other parents. Refuses a parent that already
		 * inherits from Collection, which would form a cycle.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void AddParent(USubsonicEventCollection* Collection, USubsonicEventCollection* Parent);

		/**
		 * Stops Collection inheriting from Parent. An override of one of Parent's events becomes a plain local event.
		 * Bindings to Parent's parameters are kept, and ValidateEventCollection
		 * reports each one no other parameter can drive.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void RemoveParent(USubsonicEventCollection* Collection, USubsonicEventCollection* Parent);

		/**
		 * Returns the collections that directly inherit from Collection, sorted. Covers collections in the asset registry
		 * the editor keeps: saved ones, and ones edited since they loaded, but not transient ones.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FSoftObjectPath> GetChildren(USubsonicEventCollection* Collection);

		/**
		 * Copies EventName, a local or inherited event of Source, into Target as NewName and returns the name it got. Within one
		 * collection the copy keeps every binding. Into another collection, bindings to the event's own parameters stay and
		 * bindings to collection parameters are cleared, an audio object name Target
		 * holds as something else is renamed, and NewName can't be one of the copied audio object names. When NewName is None
		 * the copy keeps EventName, or takes EventName_N when that is taken.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		FName CopyEvent(USubsonicEventCollection* Source, FName EventName, USubsonicEventCollection* Target, FName NewName = NAME_None);

		/** Removes every action of a local event in one undoable edit. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void ClearActions(USubsonicEventCollection* Collection, FName EventName);

		/**
		 * Copies the actions at ActionIndices of SourceEventName, a local or inherited event of Source, into TargetEventName, a
		 * local event of Target, at TargetIndex or at the end when TargetIndex is -1. Bindings are kept; those no parameter of
		 * Target can drive are removed, logged as warnings and returned.
		 * An audio handle, what the editor calls an audio object, whose name Target holds as something else is renamed, and an
		 * instanced mix gets its own copy.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FSubsonicRemovedBinding> CopyActions(USubsonicEventCollection* Source, FName SourceEventName, const TArray<int32>& ActionIndices, USubsonicEventCollection* Target, FName TargetEventName, int32 TargetIndex = -1);

		// Validation

		/**
		 * Runs the full validation pass on Collection, inheritance checks included, and returns every finding, Info ones
		 * included. With bRaiseOnError, raises instead when any finding is an Error, listing the errors.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FSubsonicValidationFinding> ValidateEventCollection(USubsonicEventCollection* Collection, bool bRaiseOnError = false);

		// Parameters

		/**
		 * Adds a parameter to the collection for EventName None, else to that local event, and returns its name as stored,
		 * spaces and some punctuation made underscores. Type is Bool, Int32, Float, Double or String; Object, SoftObject, Class
		 * or SoftClass with TypeObject a class the parameter schema accepts; or Struct with TypeObject SoundContainer, which a
		 * binding on a Play Source's or Play Sound's whole sounds takes. ContainerType makes it an Array of any of these but a
		 * struct, or a Set of objects. A public parameter can hide one of its name that
		 * bindings read, here or in loaded child collections; those bindings are removed, logged as warnings and returned in
		 * OutRemovedBindings.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		FName AddParameter(USubsonicEventCollection* Collection, FName EventName, FName Name, EPropertyBagPropertyType Type, TArray<FSubsonicRemovedBinding>& OutRemovedBindings, UObject* TypeObject = nullptr, bool bIsPublic = false, EPropertyBagContainerType ContainerType = EPropertyBagContainerType::None);

		/**
		 * Renames a parameter and moves every binding that reads it, in loaded child collections too, keeping its access.
		 * Returns the name as stored. Refuses a name another parameter that a moved binding could read already holds. A
		 * binding the renamed parameter can't drive, or now hides from the one that drove it, is removed, logged as a warning
		 * and returned in OutRemovedBindings.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		FName RenameParameter(USubsonicEventCollection* Collection, FName EventName, FName Name, FName NewName, TArray<FSubsonicRemovedBinding>& OutRemovedBindings);

		/**
		 * Changes a parameter's value type to Type, as AddParameter takes it: an
		 * Array or a Set stays one unless the new type can't be held in it, and the value is kept where the new type can hold
		 * it. Removes the bindings the new type can't drive, here and in loaded child collections, logs a warning for each and
		 * returns them.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FSubsonicRemovedBinding> SetParameterType(USubsonicEventCollection* Collection, FName EventName, FName Name, EPropertyBagPropertyType Type, UObject* TypeObject = nullptr);

		/**
		 * Makes a parameter a single value, an Array or a Set of its type, keeping the value where it converts. Refused for a
		 * container the type can't take. Removes the bindings it breaks, logs a warning for each and returns them.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FSubsonicRemovedBinding> SetParameterContainerType(USubsonicEventCollection* Collection, FName EventName, FName Name, EPropertyBagContainerType ContainerType);

		/**
		 * Sets a parameter's default value from text, in the format DescribeEventCollection exports, and copies it into what
		 * binds it. An Array or a Set takes Unreal export text, such as "(1.0,2.0)".
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetParameterValue(USubsonicEventCollection* Collection, FName EventName, FName Name, const FString& Value);

		/**
		 * Sets whether a parameter is public, so it can be set at runtime and ships, or private, a constant. Returns the
		 * bindings it removed, which another parameter of the name now hides.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FSubsonicRemovedBinding> SetParameterPublic(USubsonicEventCollection* Collection, FName EventName, FName Name, bool bIsPublic);

		/**
		 * Removes a parameter. Removes the bindings no parameter of its name can drive any longer, here and in loaded child
		 * collections, logs a warning for each and returns them. A binding a parameter of the same name in a parent collection
		 * can drive stays, and reads that one.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FSubsonicRemovedBinding> RemoveParameter(USubsonicEventCollection* Collection, FName EventName, FName Name);

		/**
		 * Copies an inherited collection parameter, with its type, value and access, into the collection so it can be edited
		 * here. Bindings the copy hides, here or in loaded child collections, are removed, logged as warnings and returned.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FSubsonicRemovedBinding> OverrideInheritedParameter(USubsonicEventCollection* Collection, FName Name);

		// Bindings

		/**
		 * Binds a property of an action of a local event to a parameter and copies the parameter's value into it. PropertyPath
		 * is written as for SetActionProperty, and may name a Play Source's or Play Sound's whole sounds or an entry's wave.
		 * ParameterName may name a parameter of the event, of the collection or of a parent collection, of a type that can
		 * drive the property. Returns the bindings on other paths the new one replaced: binding the sounds or a wave removes
		 * the bindings inside them.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FSubsonicRemovedBinding> BindActionProperty(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName PropertyPath, FName ParameterName);

		/** Removes the binding of a property of an action of a local event. The property keeps the value the binding gave it. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void UnbindActionProperty(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName PropertyPath);

		// Audio handles

		/**
		 * Sets the tags of the audio handle Name, what the editor calls an audio object. Tags that differ only in case are kept
		 * once, and the list is sorted. Only the collection that declares the handle can tag it.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetAudioHandleTags(USubsonicEventCollection* Collection, FName Name, const TArray<FName>& Tags);

		/**
		 * Sets the description of the audio handle Name, what the editor calls an audio object.
		 * Only the collection that declares the handle can describe it.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetAudioHandleDescription(USubsonicEventCollection* Collection, FName Name, const FText& Description);

		/**
		 * Returns the audio handle tags in use for Collection: those on its own and inherited audio handles, what
		 * the editor calls audio objects, and on those of collections that inherit from it, sorted.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FName> GetAudioHandleTagsInUse(USubsonicEventCollection* Collection);

		/**
		 * Renames the audio handle OldName of HandleType, what the editor calls an audio object. Every action of Collection
		 * that uses it follows, and it keeps its tags and description. Only the collection that declares
		 * it can rename it; a collection inheriting from it keeps the old name, which it then declares itself.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void RenameAudioHandle(USubsonicEventCollection* Collection, UScriptStruct* HandleType, FName OldName, const FString& NewName);

		// Sound and mixes

		/**
		 * Makes Sound, a Sound Wave whose class is exactly SoundWave, the one sound of a Play Source or a Play Sound in Single
		 * mode. An action playing a MetaSound switches to a new sound container first, as the card's Single entry does; a
		 * MetaSound goes through SetMetaSound. Null clears it. Refused while a binding supplies the sound, the whole container
		 * or the MetaSound.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetContainerSound(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, USoundWave* Sound);

		/**
		 * Makes MetaSound what a Play Source or a Play Sound plays, as the card's MetaSound entry does: an action playing a
		 * sound container switches to the MetaSound kind, which drops the container and the bindings inside it, and the source
		 * parameters MetaSound does not offer go. Play Sound plays a MetaSound Source; Play Source plays a MetaSound Source or
		 * Patch that declares the UE.Source interface and an output format, and a Patch plays nothing yet. Null clears it.
		 * Refused while a binding supplies what the action plays.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetMetaSound(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, UObject* MetaSound);

		/**
		 * Returns the selector rules SetContainerSoundMode takes, such as Random and Shuffle. Single mode isn't one;
		 * SetContainerSound sets it.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<UScriptStruct*> GetContainerSoundModes();

		/**
		 * Switches the sounds of a Play Source or a Play Sound to Mode, a selector rule of GetContainerSoundModes. Each entry
		 * keeps its playback values. An action playing a MetaSound switches to a new sound container first, as the card's
		 * Selector entry does. Refused while a binding supplies the whole container, from Single mode its sound, or the
		 * MetaSound.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetContainerSoundMode(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, UScriptStruct* Mode);

		/**
		 * Adds Sound Waves to the selector of a Play Source or a Play Sound. A Single mode action becomes a Random selector that
		 * keeps its wave, and an action playing a MetaSound a Random selector of the new waves alone. Waves it holds already are
		 * skipped. Refused while a binding supplies the whole container, Single mode's sound, or the MetaSound.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void AddContainerSounds(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, const TArray<USoundWave*>& Sounds);

		/**
		 * Removes the wave at SoundIndex from the selector of a Play Source or a Play Sound.
		 * The wave's bindings go with it, and bindings on later waves move with them. Refused while a binding supplies the
		 * whole container, and for an action playing a MetaSound, which holds no waves.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void RemoveContainerSound(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, int32 SoundIndex);

		/**
		 * Returns the instanced mix an Activate Mix action of a local event owns, to edit its stages through its properties, so
		 * the collection must be writable. Edit it inside a transaction and through set_editor_property, which calls Modify on
		 * it, so the edit can be undone.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		USoundControlBusMix* GetInstancedMix(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex);

		/**
		 * Switches an Activate Mix or a Deactivate Mix between an asset mix and an instanced mix. An Activate's new instanced
		 * mix starts as a copy of the asset it replaces, and switching back drops its stages. A Deactivate keeps the instanced
		 * mix name it has, or takes the collection's only one. An action left without a name stays unnamed; name it with
		 * SetActionAudioHandle.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetMixInstanced(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, bool bInstanced);

		/** Replaces the Duration, Retrigger and stages of an Activate Mix's instanced mix with Asset's. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void CopyInstancedMixFromAsset(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, USoundControlBusMix* Asset);

		/**
		 * Saves a copy of an Activate Mix's instanced mix as a new Control Bus Mix asset at PackagePath/AssetName and returns
		 * it. The action keeps its instanced mix. Refused for an existing asset or a folder the
		 * user can't write.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		USoundControlBusMix* SaveInstancedMixAsAsset(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, const FString& PackagePath, const FString& AssetName);

		// Source parameters

		/**
		 * Returns the parameters a source parameter store can set: the inputs of the sound it plays,
		 * such as a MetaSound's, and the built-ins, less those it sets already and those its action hides. StorePath names the
		 * store on the action of a local or inherited event, as SetActionProperty paths do, such as "Context.SourceParameters".
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FSubsonicSourceParameterCandidate> GetSourceParameterCandidates(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName StorePath);

		/** Returns the names of the parameters a source parameter store sets, unsanitized. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TArray<FName> GetSourceParameterNames(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName StorePath);

		/**
		 * Sets ParameterName, one of GetSourceParameterCandidates, on a source parameter store at its default value.
		 * SetActionProperty sets its value at "<StorePath>.Parameters.<bag name>", the name sanitized as a property name.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetSourceParameter(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName StorePath, FName ParameterName);

		/**
		 * Adds a custom parameter to a source parameter store outside a sound context, such as Set Parameters'. Type is Bool,
		 * Int32, Float or String, or Object with TypeObject a class the store supports; ContainerType is None or Array. Refused
		 * for a context store, and for a built-in name, a hidden one or one the store sets already.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void AddCustomSourceParameter(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName StorePath, FName ParameterName, EPropertyBagPropertyType Type, UObject* TypeObject = nullptr, EPropertyBagContainerType ContainerType = EPropertyBagContainerType::None);

		/** Removes a parameter a source parameter store sets. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void RemoveSourceParameter(USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName StorePath, FName ParameterName);

		// Audition

		/**
		 * Starts the audition of the Event Collection Editor open on Collection, firing each public event, local or inherited,
		 * whose auto-audition is on. A running audition keeps running. Raises when no
		 * editor is open for it, and when the editor's preview scene has no audio device. The other Audition functions act on
		 * the audition of the collection last passed here.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void StartAudition(USubsonicEventCollection* Collection);

		/**
		 * Stops the audition StartAudition started, if it runs, and forgets it:
		 * the other Audition functions then raise until StartAudition is called again.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void StopAudition();

		/** Returns whether the audition StartAudition started runs in its editor. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		bool IsAuditioning();

		/**
		 * Fires EventName in the audition, starting it without its auto-audition events when the editor stopped it; after
		 * StopAudition, call StartAudition first. Raises when the auditioned collection has no public event of that name, and
		 * when its editor was closed.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void FireAuditionEvent(FName EventName);

		/**
		 * Overrides a public collection parameter, the collection's own or inherited, for the events the running audition fires
		 * after. The parameter must be a single float or double; Value is a float either way. Raises when no audition runs, when
		 * no level holds Name as a public parameter, for another type or an array, and for a non-finite Value.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetAuditionFloatParameter(FName Name, float Value);

		/** As SetAuditionFloatParameter, for a single int32 or int64 parameter; Value is an int32 either way. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetAuditionIntParameter(FName Name, int32 Value);

		/** As SetAuditionFloatParameter, for a single bool parameter. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetAuditionBoolParameter(FName Name, bool bValue);

		/**
		 * As SetAuditionFloatParameter, for a single parameter of any type, from text in the format SetParameterValue imports,
		 * such as an object's path or a sound container's export text.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetAuditionParameter(FName Name, const FString& ValueText);

		/** Drops the audition's override of Name, so the collection's value applies again to the events fired after. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void ClearAuditionParameter(FName Name);

		/** Drops every override the audition holds. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void ClearAuditionParameters();

		/**
		 * Returns each parameter the running audition overrides, with its value as text in the format SetAuditionParameter
		 * imports. Raises when no audition runs.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		TMap<FName, FString> GetAuditionParameters();

		/**
		 * Sets whether a public event, local or inherited, fires when an audition of Collection starts. Transient editor state:
		 * a save doesn't clear it, but it isn't written to the asset, so a reload loses it.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetEventAutoAudition(USubsonicEventCollection* Collection, FName EventName, bool bAutoAudition);

		/** Returns whether an event fires when an audition of Collection starts. Always false for a private event. */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		bool GetEventAutoAudition(USubsonicEventCollection* Collection, FName EventName);

		// Content Browser preview

		/**
		 * Sets the event the Content Browser's play button plays: a public event, local or inherited, or None to hide the
		 * button. Saved with the collection; USubsonicEditorSubsystem's
		 * PlayEventCollectionPreview plays it.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetBrowserPreviewEvent(USubsonicEventCollection* Collection, FName EventName);

		/**
		 * Sets whether the Content Browser preview stops by itself after Seconds; without it the preview plays until stopped.
		 * Seconds must be zero or more; zero never stops it.
		 */
		UFUNCTION(meta = (PythonCallable), Category = "Audio|Subsonic")
		void SetBrowserPreviewTimeout(USubsonicEventCollection* Collection, bool bEnableTimeout, float Seconds = 0.0f);

	private:
		// The collection StartAudition last started, whose open editor the other audition functions drive.
		TWeakObjectPtr<USubsonicEventCollection> AuditionedCollection;
	};
} // namespace UE::Subsonic
