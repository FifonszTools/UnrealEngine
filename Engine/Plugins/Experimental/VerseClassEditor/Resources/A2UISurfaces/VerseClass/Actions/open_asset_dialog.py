# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {}: opens the editor's Open Asset dialog (Ctrl+P in the asset editors), which opens the picked asset in its editor.
import unreal

if not unreal.A2UIEditorLibrary.invoke_tab("GlobalAssetPicker"):
    result = {"message": "The Open Asset dialog is not available."}
