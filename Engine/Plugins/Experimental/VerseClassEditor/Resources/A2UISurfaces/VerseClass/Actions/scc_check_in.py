# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath}: opens the editor's View Changes window, where the .verse file's changelist is checked in.
import unreal

if not unreal.A2UIEditorLibrary.invoke_tab("SourceControlChangelists"):
    result = {"message": "The View Changes window is not available."}
