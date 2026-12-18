# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, declaration}: one member declaration; the new row stays collapsed.
import unreal

unreal.VerseCodeModelTools.add_fields(context["classPath"], context["declaration"])
