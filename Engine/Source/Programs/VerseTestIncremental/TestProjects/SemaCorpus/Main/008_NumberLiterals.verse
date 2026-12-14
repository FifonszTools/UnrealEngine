# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Number literals as the value of a module-level data definition. Every fact `semacompare Main` lists of this file is expected to be `same`.

# Int literals: zero, hex, past 32 bits, and the largest an int literal can be
ZeroInt<public>:int = 0
HexInt<public>:int = 0xFF
Past32BitsInt<public>:int = 4294967296
MaxInt<public>:int = 9223372036854775807

# Float literals
ExponentFloat<public>:float = 2.5e3

# A `-` on a literal is part of it: the negative side has one more int, and negative zero is a float of its own
NegativeInt<public>:int = -10
NegativeHexInt<public>:int = -0x10
NegativePast32BitsInt<public>:int = -4294967297
MinInt<public>:int = -9223372036854775808
NegativeFloat<public>:float = -1.5
NegativeZeroFloat<public>:float = -0.0

# Two `-` are none
TwiceNegativeInt<public>:int = -(-7)
TwiceNegativeIntNoParens<public>:int = - -8
ThriceNegativeInt<public>:int = - - -9
