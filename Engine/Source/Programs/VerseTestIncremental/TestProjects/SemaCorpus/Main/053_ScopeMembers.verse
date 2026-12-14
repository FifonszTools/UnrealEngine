# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Members of a snippet, of the body of a `module{..}` and of a class that are no definitions and are valid code:
# `using` in a snippet and in the body of a `module{..}`, `block` in the body of a class. No glitch is reported of any.
SmData:int = 0
sm_module := module:
    SmInner<public>:int = 0

# In a snippet
using{sm_module}
SmUsesInner:int = SmInner

# In the body of a `module{..}`
sm_body := module:
    using{sm_module}
    SmBodyUsesInner:int = SmInner
sm_braces := module{using{sm_module}, SmBracesUsesInner:int = SmInner}

# In the body of a class
sm_class := class:
    SmMember:int = 0
    block:
        SmData
    SmMethod():int = SmMember
sm_class_braces := class{SmFirst:int = 0, block{}, SmSecond:int = 1}
sm_sub := class(sm_class):
    block{}
