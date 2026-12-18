# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name, newName}: references elsewhere are not updated.
import unreal

unreal.VerseCodeModelTools.rename_field(context["classPath"], context["name"], context["newName"])
