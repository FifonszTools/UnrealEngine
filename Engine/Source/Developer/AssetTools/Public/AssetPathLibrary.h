// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "ToolsetCore/ToolsetProvider.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/TopLevelAssetPath.h"

#include "AssetPathLibrary.generated.h"

#define UE_API ASSETTOOLS_API

/**
 * Script functions of the paths of assets (FTopLevelAssetPath) and objects (FSoftObjectPath). In Python, the functions
 * that take a path first are methods of unreal.TopLevelAssetPath and unreal.SoftObjectPath.
 *
 * Internal paths, such as /Game/Maps/Arena.Arena, are the ones to keep, compare and pass to other functions. A user
 * facing path is the one the editor shows to people in its messages: the Verse path of an asset that has one, in an
 * editor that shows Verse paths, otherwise the internal path. ResolveAssetPath turns a path a person gave, internal,
 * virtual or a Verse path, back into an internal one; no other function takes them.
 *
 * The path of a folder, such as /Game/Maps, is a string, as no path type holds one. ResolveFolderPath and
 * GetFolderUserFacingPath are for folders what ResolveAssetPath and GetAssetUserFacingPath are for assets.
 *
 * Also gives the name the editor shows to people for a plugin, which content is often named by. The functions are
 * also read-only tools of the toolset registry.
 */
UCLASS(MinimalAPI, Abstract, meta = (PythonType))
class UAssetPathLibrary : public UObject, public IToolsetProvider
{
	GENERATED_BODY()

public:
	/**
	 * Makes the path of an asset from a path a person gave: internal or virtual, of an asset (/Game/X/Name.Name) or of a
	 * package, which names its main asset (/Game/X/Name for /Game/X/Name.Name), or the Verse path of an asset. Only an
	 * asset named by its Verse path has to exist.
	 * @return The internal asset path, empty when Path is empty.
	 *         Raises an error when Path does not resolve to the path of an asset, such as for an object inside one.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"))
	static UE_API FTopLevelAssetPath ResolveAssetPath(const FString& Path);

	/** Returns the path of the asset an object path names: the object itself for an asset, else the asset the object is inside. */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read", ScriptMethod = "GetAssetPath"))
	static UE_API FTopLevelAssetPath GetAssetPath(const FSoftObjectPath& Path);

	/**
	 * Returns the path the editor shows to people for an asset or package (IAssetTools::GetUserFacingObjectPath): its
	 * Verse path when it has one and the editor shows Verse paths, otherwise the path as it is. ResolveAssetPath takes it
	 * back. A null path gives an empty string.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read", ScriptMethod = "GetUserFacingPath"))
	static UE_API FString GetAssetUserFacingPath(const FTopLevelAssetPath& Path);

	/**
	 * Returns the path the editor shows to people for an object (IAssetTools::GetUserFacingObjectPath): for an asset, as
	 * for its asset path; for an object inside an asset whose package has a Verse path the editor shows, its path within
	 * the package followed by that Verse path in parentheses, which is not a path to parse; otherwise the path as it is.
	 * A null path gives an empty string.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read", ScriptMethod = "GetUserFacingPath"))
	static UE_API FString GetObjectUserFacingPath(const FSoftObjectPath& Path);

	/**
	 * Returns the absolute path of the file an asset or package is saved in, such as D:/MyProject/Content/Maps/Arena.umap,
	 * the form revision control works on. An object saved in a package of its own, such as an actor of a level that saves
	 * one file per actor, is not in that file: take the file of its object path (unreal.SoftObjectPath.get_file_path()).
	 * @return Empty when the package is not saved on disk, such as a new or script package. Takes an internal path; resolve
	 *         a virtual one with ResolveAssetPath first.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read", ScriptMethod = "GetFilePath"))
	static UE_API FString GetAssetFilePath(const FTopLevelAssetPath& Path);

	/**
	 * Returns the absolute path of the file an object is saved in: the file of its own package for an object saved apart
	 * from its asset, such as an actor of a level that saves one file per actor, loaded or not, otherwise the file of its
	 * asset. An object that is not loaded is found through the asset registry: one it has not discovered yet gives the file
	 * of its asset.
	 * @return Empty when that package is not saved on disk, or for a class or a null path.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read", ScriptMethod = "GetFilePath"))
	static UE_API FString GetObjectFilePath(const FSoftObjectPath& Path);

	/**
	 * Makes the internal path of a folder from a path a person gave: internal, virtual or a Verse path, with or without
	 * a slash at its end. The folder does not have to exist, so that the path of a folder to create resolves too: only
	 * the root it is under does.
	 * @return The internal path, such as /Game/Maps, without a slash at its end. Empty when Path is empty.
	 *         Raises an error when Path is not the path of a folder, or when it is a virtual or Verse path that names
	 *         the folders of several plugins, which only the internal path of one of them tells apart. Folders the
	 *         user cannot see do not count among them: the path resolves when it names one folder the user can see.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"))
	static UE_API FString ResolveFolderPath(const FString& Path);

	/**
	 * Returns the path the editor shows to people for a folder (IAssetTools::GetUserFacingLongPackagePath): its Verse
	 * path when it has one and the editor shows Verse paths, otherwise the path as it is. ResolveFolderPath takes it back.
	 * @param FolderPath The internal path of the folder, such as /Game/Maps.
	 * @return The path to show. Empty when FolderPath is empty.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"))
	static UE_API FString GetFolderUserFacingPath(const FString& FolderPath);

	/**
	 * Returns the name the editor shows to people for a plugin (IAssetTools::GetUserFacingPluginName): its Verse path
	 * when it has one and the editor shows Verse paths, otherwise its friendly name. It is a name to show, not one to
	 * find the plugin by.
	 * @param PluginName The name of the plugin, as the plugin manager knows it.
	 * @return The name to show. PluginName as it is when it is not the name of a known plugin.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"))
	static UE_API FString GetUserFacingPluginName(const FString& PluginName);
};

#undef UE_API
