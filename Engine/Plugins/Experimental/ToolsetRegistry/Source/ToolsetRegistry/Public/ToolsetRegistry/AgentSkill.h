// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#include "ToolsetRegistry/ToolsetDefinition.h"

#include "AgentSkill.generated.h"

#define UE_API TOOLSETREGISTRY_API

class UBlueprintFunctionLibrary;
class FPathPermissionList;

/// Detailed information about a specific AgentSkill.
USTRUCT(BlueprintType)
struct FAgentSkillDetails
{
	GENERATED_USTRUCT_BODY()

public:
	/// Detailed information about how to use the skill.
	UPROPERTY(BlueprintReadWrite, Category = "AgentSkill")
	FString Instructions;
};

UCLASS(Blueprintable, MinimalAPI)
class UAgentSkill : public UObject
{
	GENERATED_BODY()

public:
	/// A brief description of what the skill does or how it should be used.
	UPROPERTY(EditDefaultsOnly, Category="AgentSkill", meta=(MultiLine=true))
	FString Description;

	/// Returns detailed information about how to use this skill.
	UE_API FAgentSkillDetails GetDetails() const;

protected:
	/// Generates the final prompt text for the Agent Skill.
	UFUNCTION(BlueprintNativeEvent, Category="AgentSkill")
	FString GeneratePrompt(const FString& InitialInstructions) const;
	virtual FString GeneratePrompt_Implementation(const FString& InitialInstructions) const
	{
		return InitialInstructions;
	}

	/// Detailed instructions for how to use this skill and its associated tools.
	UPROPERTY(EditDefaultsOnly, Category = "AgentSkill", meta = (MultiLine = true))
	FString Instructions;

	friend class FAgentSkillSpec;
	friend class UAgentSkillToolset;
};

namespace UE::ToolsetRegistry
{
	/** Description and instructions from one completed read; publication owns these values. */
	struct FAgentSkillSnapshot
	{
		FString Id;
		FString Description;
		FString Instructions;
	};

	/**
	 * Game-thread atomic replacement of the single published set of file-backed skills; add new sources to that one publisher.
	 * Records need a skill:// ID and a description. An ID published more than once, including case variants, is excluded.
	 */
	UE_API void ReplaceAgentSkillSnapshot(TArray<FAgentSkillSnapshot> Records);
	/** Withdraws the published records whose ID starts with IdPrefix, without waiting for the next replacement. */
	UE_API void RemoveAgentSkillSnapshotRecords(FStringView IdPrefix);
	/** Withdraws the published set; the publisher calls this when disabled or stopped. */
	UE_API void RemoveAgentSkillSnapshot();
	/**
	 * Registers how the publisher completes its first publication synchronously. Listing or reading skills while nothing is
	 * published calls it, so the first answer is complete. Pass an empty function to unregister.
	 */
	UE_API void SetAgentSkillSnapshotPublisher(TFunction<void()> PublishNow);
	/** Completes the publication in flight through the registered publisher, whether or not a set is already published. */
	UE_API void PublishAgentSkillSnapshotNow();

	/**
	 * How CreateSkill and UpdateSkill write file-backed skills, registered by the module that owns the files.
	 * Both run on the game thread and return only once the published set reflects the change. A failure sets OutError and leaves the files as they were.
	 */
	struct FAgentSkillFileWriter
	{
		/** Creates the skill Name under Location, the part of a skill ID that precedes the name, and returns its ID; empty on failure. */
		TFunction<FString(const FString& Location, const FString& Name, const FString& Description, const FString& Instructions, FString& OutError)> Create;
		/** Replaces the parts of the skill that are set and keeps the others. */
		TFunction<bool(const FString& Id, const TOptional<FString>& Description, const TOptional<FString>& Instructions, FString& OutError)> Update;
	};

	/** Registers the writer of file-backed skills. Pass a default-constructed writer to unregister. */
	UE_API void SetAgentSkillFileWriter(FAgentSkillFileWriter Writer);

#if WITH_DEV_AUTOMATION_TESTS
	/** Lets a test publish its own records, restoring the published set and the registered publisher on destruction. */
	class FScopedAgentSkillSnapshotRestore
	{
	public:
		UE_API FScopedAgentSkillSnapshotRestore();
		UE_API ~FScopedAgentSkillSnapshotRestore();
		UE_NONCOPYABLE(FScopedAgentSkillSnapshotRestore);

		/** Withdraws the published set until the scope ends. */
		UE_API void Clear();

	private:
		TOptional<TArray<FAgentSkillSnapshot>> Records;
		TFunction<void()> Publisher;
	};
#endif
}

/// Provides tools for listing, reading, and creating/updating skills.
UCLASS(BlueprintType, Hidden, MinimalAPI)
class UAgentSkillToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	/**
	 * Gets a summary of all AgentSkills in the project.
	 * @return A dictionary where the key is the Skill path, or the skill:// ID of a Markdown skill, and the value is a description.
	 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"), Category="Agent Skill")
	static UE_API TMap<FString, FString> ListSkills();

	/**
	 * Returns detailed information about a specific set of AgentSkills.
	 * @param SkillPaths A list of paths to the AgentSkills to retrieve.
	 * @return A dictionary where the key is the Skill path and the value is detailed info.
	 */
	UFUNCTION(meta = (AIRuntimeCallable, AIAccessMode = "Read"), Category = "Agent Skill")
	static UE_API TMap<FString, FAgentSkillDetails> GetSkills(const TArray<FString>& SkillPaths);

	/**
	 * Creates a new AgentSkill.
	 * This should ONLY be called after getting explicit direction or permission from the user.
	 * Prefer a Markdown skill: pass skill://<PluginName> as FolderPath to write Skills/<AssetName>/SKILL.md in that enabled plugin, or skill://Game to write it in the project.
	 * A content folder path creates a Blueprint skill asset instead.
	 * @param FolderPath skill://<PluginName>, or skill://Game for the project, for a Markdown skill; or the content folder for a Blueprint skill i.e. /Game/Skills/.
	 * @param AssetName The name of the skill to create i.e. my-skill. A Markdown skill name allows only letters, digits, '-' and '_'.
	 * @param Description The brief description of the skill.
	 * @param Details Detailed information about how to use the skill.
	 * @return The skill:// ID of the created Markdown skill, or the path for the created Skill class. Empty if unsuccessful.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"), Category = "Agent Skill")
	static UE_API FString CreateSkill(
		const FString& FolderPath, const FString& AssetName, const FString& Description, const FAgentSkillDetails& Details);

	/**
	 * Updates an existing AgentSkill.
	 * This should ONLY be called after getting explicit direction or permission from the user.
	 * A Markdown skill's SKILL.md is rewritten in place, keeping its other front matter.
	 * @param SkillPath The skill:// ID of a Markdown skill as listed by ListSkills, or the full path to a Blueprint skill i.e. /Game/Skills/MySkill.MySkill_C.
	 * @param Description The brief description of the skill. If not set, the current one is kept.
	 * @param Details Detailed information about how to use the skill. If not set, the current details are kept.
	 * @return True if the skill was updated.
	 */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"), Category = "Agent Skill")
	static UE_API bool UpdateSkill(
		const FString& SkillPath, TOptional<FString> Description, TOptional<FAgentSkillDetails> Details);


	/** Returns the additional path permissions applied to ListSkills and GetSkills. */
	static UE_API const FPathPermissionList& GetSkillPathPermissionList();

	/**
	 * Mutable access to the additional path permissions applied to ListSkills and GetSkills.
	 * Entries are full skill class paths, package path prefixes or Markdown skill IDs. Modify on the game thread.
	 * Use an explicit owner and unregister it when the owning system shuts down.
	 */
	static UE_API FPathPermissionList& SetSkillPathPermissionList();

	/** Returns the additional path permissions applied to the Markdown skills CreateSkill and UpdateSkill write. */
	static UE_API const FPathPermissionList& GetSkillWritePathPermissionList();

	/**
	 * Mutable access to the additional path permissions applied to the Markdown skills CreateSkill and UpdateSkill write.
	 * Entries are Markdown skill IDs or prefixes of them. A written skill must also pass the permissions applied to reads.
	 * Modify on the game thread. Use an explicit owner and unregister it when the owning system shuts down.
	 */
	static UE_API FPathPermissionList& SetSkillWritePathPermissionList();

private:
	static FPathPermissionList SkillPathPermissions;
	static FPathPermissionList SkillWritePathPermissions;
};

#undef UE_API
