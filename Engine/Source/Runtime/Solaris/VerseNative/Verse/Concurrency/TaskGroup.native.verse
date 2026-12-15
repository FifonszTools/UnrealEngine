# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using{ /Verse.org/Native }

#----------------------------------------------------------------------------------------
# Manages a set of coroutine tasks associated with it
bp_vm_only:
    @cpp_name("verse::task_group")
    task_group<internal><native> := class<final> {}
