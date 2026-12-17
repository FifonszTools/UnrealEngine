# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A member of a module that is called, of a name an extension method in scope has too
mq_module<public> := module:
    MqLast<public>(X:int):int = X
    MqLast<public>(X:float):float = X
    MqValue<public>:int = 1

(X:[]int).MqLast<public>():int = 0

MqCallsInt<public>():int = mq_module.MqLast(1)
MqCallsFloat<public>():float = mq_module.MqLast(1.5)
MqCallsExtension<public>():int = array{1}.MqLast()

# A member of a module with a qualifier that is the module
MqQualifiedCall<public>():int = mq_module.(mq_module:)MqLast(2)
MqQualifiedValue<public>():int = mq_module.(mq_module:)MqValue

# In a class and in a block
mq_class<public> := class:
    Method<public>():float =
        First := mq_module.MqLast(3)
        mq_module.(mq_module:)MqLast(1.0 * First)
